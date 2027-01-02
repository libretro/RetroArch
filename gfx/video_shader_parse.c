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
 *  If not, see <http:www.gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string/rstrtod.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <libretro.h>
#include <compat/posix_string.h>
#include <compat/msvc.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <array/array_storage.h>
#include <file/file_watch.h>
#include <lrc_hash.h>
#include <string/stdstring.h>
#include <streams/file_stream.h>
#include <vfs/vfs.h>
#include <lists/dir_list.h>

#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#include "../menu/menu_shader.h"
#endif

#include "../configuration.h"
#include "../verbosity.h"
#include "../frontend/frontend_driver.h"
#include "../command.h"
#include "../file_path_special.h"
#include "../paths.h"
#include "../retroarch.h"

#if defined(HAVE_GFX_WIDGETS)
#include "gfx_widgets.h"
#endif

#include "video_shader_parse.h"

#ifdef HAVE_PYROWAVE
#include "../record/record_pyrowave_receiver.h"
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
#include "drivers_shader/glslang_util.h"
#include "drivers_shader/slang_process.h"
#define SHADER_LAST_PASS
#endif

/* Maximum depth of chain of referenced shader presets.
 * 16 seems to be a very large number of references at the moment. */
#define SHADER_MAX_REFERENCE_DEPTH 16
#define SHADER_NUM_WILDCARDS 15

enum wildcard_type
{
   RARCH_WILDCARD_CONTENT_DIR = 0,
   RARCH_WILDCARD_CORE,
   RARCH_WILDCARD_GAME,
   RARCH_WILDCARD_VIDEO_DRIVER,
   RARCH_WILDCARD_VIDEO_USER_ROTATION,
   RARCH_WILDCARD_VIDEO_ALLOW_CORE_ROTATION,
   RARCH_WILDCARD_CORE_REQUESTED_ROTATION,
   RARCH_WILDCARD_VIDEO_FINAL_ROTATION,
   RARCH_WILDCARD_SCREEN_ORIENTATION,
   RARCH_WILDCARD_VIEWPORT_ASPECT_ORIENTATION,
   RARCH_WILDCARD_CORE_ASPECT_ORIENTATION,
   RARCH_WILDCARD_VIDEO_DRIVER_SHADER_EXT,
   RARCH_WILDCARD_VIDEO_DRIVER_PRESET_EXT,
   /* Of the preset's own path, from here on */
   RARCH_WILDCARD_PRESET_DIR,
   RARCH_WILDCARD_PRESET
};

struct wildcard_token
{
   size_t token_len;
   enum wildcard_type token_id;
   char token_name[24];
};

/* TODO/FIXME - global state - perhaps move outside this file */
static file_watch_t *file_change_data       = NULL;

/**
 * fill_pathname_expanded_and_absolute:
 * @param s
 * String to write into.
 * @param in_refpath
 * Used to get the base path if in_path is relative.
 * @param in_path
 * Path to turn into an absolute path.
 *
 * Takes a path and returns an absolute path.
 * It will expand it if the path was using the root path format.
 * e.g. :\shaders
 * If the path was relative it will take this path and get the
 * absolute path using in_refpath as the path to extract a base path.
 *
 * s is filled with the absolute path
 **/
static void fill_pathname_expanded_and_absolute(char *s, size_t len,
      const char *in_refpath, const char *in_path)
{
   /* Expand paths which start with :\ to an absolute path */
   fill_pathname_expand_special(s, in_path, len);
   /* Resolve the reference path relative to the config */
   if (!path_is_absolute(s))
      fill_pathname_resolve_relative(s, in_refpath,
            in_path, len);
   pathname_conform_slashes_to_os(s);
}

static const char *find_token(const char *haystack, size_t haystack_len,
      const char *token, size_t token_len)
{
   const char *p   = haystack;
   const char *end = haystack + haystack_len;
   while (p < end && (p = (const char*)memchr(p, '$', end - p)) != NULL)
   {
      if ((size_t)(end - p) >= token_len && memcmp(p, token, token_len) == 0)
         return p;
      p++;
   }
   return NULL;
}

#define WILDCARD_ENTRY(id, str) { sizeof(str) - 1, (id), str }

/* What stands for wildcard @id, in a path that the preset at
 * @in_preset_path has */
static size_t video_shader_wildcard_text(int id,
      const char *in_preset_path, char *s, size_t len)
{
   size_t _len                     = 0;
   gfx_ctx_flags_t ctx_flags;
   settings_t *settings            = NULL;
   int core_requested_rotation     = 0;
   const char *rarch_path_basename = NULL;

   if (id < RARCH_WILDCARD_PRESET_DIR)
   {
      settings                     = config_get_ptr();
      core_requested_rotation      = retroarch_get_core_requested_rotation();
      rarch_path_basename          = path_get(RARCH_PATH_BASENAME);
   }

   ctx_flags.flags = 0;
   if (     id == RARCH_WILDCARD_VIDEO_DRIVER_SHADER_EXT
         || id == RARCH_WILDCARD_VIDEO_DRIVER_PRESET_EXT)
      video_context_driver_get_flags(&ctx_flags);

   switch (id)
   {
      case RARCH_WILDCARD_CONTENT_DIR:
         {
            char content_dir_name[DIR_MAX_LENGTH] = "";
            if (rarch_path_basename)
               fill_pathname_parent_dir_name(content_dir_name,
                     rarch_path_basename,
                     sizeof(content_dir_name));
            /* fill_pathname_parent_dir_name() yields a bare
             * directory name, so there is no directory part
             * left to strip here. */
            if (content_dir_name[0] != '\0')
               path_remove_extension(content_dir_name);

            if (content_dir_name[0] != '\0')
               _len = strlcpy(s, content_dir_name, len);
         }
         break;
      case RARCH_WILDCARD_CORE:
         if (runloop_state_get_ptr()->system.info.library_name)
            _len = strlcpy(s, runloop_state_get_ptr()->system.info.library_name, len);
         break;
      case RARCH_WILDCARD_GAME:
         {
            const char* path_basename = rarch_path_basename;
            if (path_basename)
               path_basename = path_basename_nocompression(path_basename);
            if (path_basename)
               _len = strlcpy(s, path_basename, len);
         }
         break;
      case RARCH_WILDCARD_VIDEO_DRIVER:
         _len = strlcpy(s, settings->arrays.video_driver, len);
         break;
      case RARCH_WILDCARD_CORE_REQUESTED_ROTATION:
         _len  = strlcpy_lit(s, "CORE-REQ-ROT-", len);
         _len += snprintf(
               s         + _len,
               len - _len,
               "%d",
               core_requested_rotation * 90);
         break;
      case RARCH_WILDCARD_VIDEO_ALLOW_CORE_ROTATION:
         _len = strlcpy_lit(s, "VID-ALLOW-CORE-ROT-O",
                  len);
         if (settings->bools.video_allow_rotate)
            _len += strlcpy_lit(s + _len, "N", len - _len);
         else
            _len += strlcpy_lit(s + _len, "FF", len - _len);
         break;
      case RARCH_WILDCARD_VIDEO_USER_ROTATION:
         _len  = strlcpy_lit(s, "VID-USER-ROT-", len);
         _len += snprintf(
               s         + _len,
               len - _len,
               "%d",
               settings->uints.video_rotation * 90);
         break;
      case RARCH_WILDCARD_VIDEO_FINAL_ROTATION:
         _len  = strlcpy_lit(s, "VID-FINAL-ROT-", len);
         _len += snprintf(
               s         + _len,
               len - _len,
               "%d",
               retroarch_get_rotation() * 90);
         break;
      case RARCH_WILDCARD_SCREEN_ORIENTATION:
         _len  = strlcpy_lit(s, "SCREEN-ORIENT-", len);
         _len += snprintf(
               s         + _len,
               len - _len,
               "%d",
               settings->uints.screen_orientation * 90);
         break;
      case RARCH_WILDCARD_CORE_ASPECT_ORIENTATION:
         _len = strlcpy(s,
               (video_driver_get_core_aspect() < 1 || core_requested_rotation == 1 || core_requested_rotation == 3)
               ? "CORE-ASPECT-ORIENT-VERT" : "CORE-ASPECT-ORIENT-HORZ",
               len);
         break;
      case RARCH_WILDCARD_VIEWPORT_ASPECT_ORIENTATION:
         {
            unsigned out_dims;
            unsigned viewport_width  = 0;
            unsigned viewport_height = 0;
            out_dims = video_driver_get_output_dims();
            viewport_width = VIDEO_SCALE_W(out_dims);
            viewport_height = VIDEO_SCALE_H(out_dims);
            _len = strlcpy(s,
                  (viewport_height > 0 && (float)viewport_width / viewport_height < 1)
                  ? "VIEW-ASPECT-ORIENT-VERT"
                  : "VIEW-ASPECT-ORIENT-HORZ",
                  len);
         }
         break;
      case RARCH_WILDCARD_PRESET_DIR:
         {
            char preset_dir_name[DIR_MAX_LENGTH];
            fill_pathname_parent_dir_name(preset_dir_name,
                  in_preset_path, sizeof(preset_dir_name));
            if (preset_dir_name[0] != '\0')
               path_remove_extension(preset_dir_name);
            if (preset_dir_name[0] != '\0')
               _len = strlcpy(s,
                     preset_dir_name, len);
         }
         break;
      case RARCH_WILDCARD_PRESET:
         {
            char preset_name[NAME_MAX_LENGTH];
            strlcpy(preset_name,
                  path_basename_nocompression(in_preset_path),
                  sizeof(preset_name));
            if (preset_name[0] != '\0')
               path_remove_extension(preset_name);
            if (preset_name[0] != '\0')
               _len = strlcpy(s,
                     preset_name, len);
         }
         break;
      case RARCH_WILDCARD_VIDEO_DRIVER_SHADER_EXT:
         /* Uses pre-fetched ctx_flags (#2) */
         if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SHADERS_CG))
            _len = strlcpy_lit(s, "cg", len);
         else if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL))
            _len = strlcpy_lit(s, "glsl", len);
         else if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG))
            _len = strlcpy_lit(s, "slang", len);
         break;
      case RARCH_WILDCARD_VIDEO_DRIVER_PRESET_EXT:
         /* Uses pre-fetched ctx_flags (#2) */
         if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SHADERS_CG))
            _len = strlcpy_lit(s, "cgp", len);
         else if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL))
            _len = strlcpy_lit(s, "glslp", len);
         else if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG))
            _len = strlcpy_lit(s, "slangp", len);
         break;
      default:
         break;
   }
   return _len;
}

/* The wildcards' values that are not of the preset's path, for a parse on
 * a thread that may not ask for them */
struct video_shader_wildcards
{
   char text[RARCH_WILDCARD_PRESET_DIR][256];
};

/* Heavy lifter — only called when at least one '$' is present.
 * All large buffers and global lookups live here so the early-exit
 * wrapper never touches them. */
static void video_shader_replace_wildcards_impl(
      char *s, size_t len, char *in_preset_path,
      const struct video_shader_wildcards *values)
{
   static const struct wildcard_token wildcard_tokens[SHADER_NUM_WILDCARDS] = {
      WILDCARD_ENTRY(RARCH_WILDCARD_CONTENT_DIR,                 "$CONTENT-DIR$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_CORE,                        "$CORE$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_GAME,                        "$GAME$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIDEO_DRIVER,                "$VID-DRV$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIDEO_DRIVER_PRESET_EXT,     "$VID-DRV-PRESET-EXT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIDEO_DRIVER_SHADER_EXT,     "$VID-DRV-SHADER-EXT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_CORE_REQUESTED_ROTATION,     "$CORE-REQ-ROT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIDEO_ALLOW_CORE_ROTATION,   "$VID-ALLOW-CORE-ROT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIDEO_USER_ROTATION,         "$VID-USER-ROT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIDEO_FINAL_ROTATION,        "$VID-FINAL-ROT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_SCREEN_ORIENTATION,          "$SCREEN-ORIENT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_VIEWPORT_ASPECT_ORIENTATION, "$VIEW-ASPECT-ORIENT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_CORE_ASPECT_ORIENTATION,     "$CORE-ASPECT-ORIENT$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_PRESET_DIR,                  "$PRESET-DIR$"),
      WILDCARD_ENTRY(RARCH_WILDCARD_PRESET,                      "$PRESET$"),
   };
   int i = 0;
   char *tmp_buf                         = NULL;
   bool any_replaced                     = false;
   char *src                             = NULL;
   char *dst                             = NULL;

   tmp_buf = (char*)malloc(2 * PATH_MAX_LENGTH);
   if (!tmp_buf)
      return;
   src = tmp_buf;
   dst = tmp_buf + PATH_MAX_LENGTH;

   strlcpy(src, s, PATH_MAX_LENGTH);

   /* Step through the wildcards while we can still find the
    * delimiter in the source path
    */
   for (i = 0; (i < SHADER_NUM_WILDCARDS) && (memchr(src, '$', strlen(src))); i++)
   {
      size_t src_len   = strlen(src);
      size_t token_len = wildcard_tokens[i].token_len;
      const char *found = find_token(src, src_len,
         wildcard_tokens[i].token_name, token_len);
      if (!found)
         continue;

      {
         size_t _len = 0;
         char replace_text[256];
         replace_text[0] = '\0';

         if (values && wildcard_tokens[i].token_id < RARCH_WILDCARD_PRESET_DIR)
            _len = strlcpy(replace_text,
                  values->text[wildcard_tokens[i].token_id],
                  sizeof(replace_text));
         else
            _len = video_shader_wildcard_text(wildcard_tokens[i].token_id,
                  in_preset_path, replace_text, sizeof(replace_text));

         if (_len > 0)
         {
            char *tmp_ptr;
            size_t prefix = (size_t)(found - src);

            /* _len comes from strlcpy / snprintf return values.
             * strlcpy returns strlen(source) regardless of the
             * destination capacity, and snprintf returns the
             * "would-have-written" length, so on long sources
             * (content_dir_name, library_name, path_basename,
             * preset_dir_name, all of which can be up to
             * DIR_MAX_LENGTH = 4096) _len exceeds
             * sizeof(replace_text) = 256.  The memcpy below
             * would then read past the end of replace_text into
             * adjacent stack memory; the strlcpy further down
             * would underflow (size_t)(PATH_MAX_LENGTH - prefix
             * - _len) and write tens of GiB.  Clamp here at the
             * use site so every preceding branch is covered. */
            if (_len >= sizeof(replace_text))
               _len = sizeof(replace_text) - 1;

            /* Also bound prefix + _len against the dst buffer
             * size so the strlcpy below doesn't underflow its
             * size argument and walk off the end of dst. */
            if (prefix >= PATH_MAX_LENGTH || _len >= PATH_MAX_LENGTH - prefix)
               break;

            memcpy(dst, src, prefix);
            memcpy(dst + prefix, replace_text, _len);
            strlcpy(dst + prefix + _len, found + token_len,
                  PATH_MAX_LENGTH - prefix - _len);

            tmp_ptr      = src;
            src          = dst;
            dst          = tmp_ptr;

            any_replaced = true;
         }
      }
   }

   /* Skip the expensive path_is_valid stat() if nothing was replaced (#6) */
   if (!any_replaced)
   {
      free(tmp_buf);
      return;
   }

   if (path_is_valid(src))
      strlcpy(s, src, len);
   else
   {
      /* If a file does not exist at the location of the replaced path
       * then output the original path instead */
      RARCH_DBG("[Shaders] Filepath after wildcard replacement can't be found:\n");
      RARCH_DBG("             \"%s\" \n", src);
      RARCH_DBG("          Falling back to original Filepath\n");
      RARCH_DBG("             \"%s\" \n", s);
   }

   free(tmp_buf);
}

/* Thin public entry point — minimal stack footprint for the
 * common case where the path contains no '$' wildcards. */

/**
 * video_shader_replace_wildcards_impl:
 *
 * @param inout_absolute_path
 * Absolute path to replace wildcards in
 *
 * @param in_preset_path
 * Path of the preset that this path is being used in
 *
 * All the wildcards are replaced by the live values which come from retroarch
 * or the preset context
 *
 * Possible wildcards/tokens to be replaced:
 *
 *   $CONTENT-DIR$ -> Content Directory of the game rom
 *
 *   $CORE$       -> Core name
 *
 *   $GAME$       -> Game ROM's name
 *
 *   $VID-DRV$   -> Video Driver: Currently active driver, possible replacement values:
 *       glcore
 *       gl
 *       vulkan
 *       d3d11
 *       d3d9_hlsl
 *       "N/A"
 *
 *   $VID-DRV-SHADER-EXT$   -> Video Driver Shader File Extension: The extension of shaders type supported by the current video driver:
 *       cg
 *       glsl
 *       slang
 *
 *   $VID-DRV-PRESET-EXT$   -> Video Driver Preset File Extension: The extension of shaders type supported by the current video driver:
 *       cgp
 *       glslp
 *       slangp
 *
 *   $CORE-REQ-ROT$   -> Core Requested Rotation: Rotation the core is requesting, possible replacement values:
 *       CORE-REQ-ROT-0
 *       CORE-REQ-ROT-90
 *       CORE-REQ-ROT-180
 *       CORE-REQ-ROT-270
 *
 *   $VID-ALLOW-CORE-ROT$   -> Video Allow Core Rotation: Reflect's Retroarch's setting allowing the core requested rotation to affect the final rotation:
 *       VID-ALLOW-CORE-ROT-OFF
 *       VID-ALLOW-CORE-ROT-ON
 *
 *   $VID-USER-ROT$   -> Video User Rotation: Rotation the core is requesting, possible replacement values, does not affect the UI:
 *       VID-USER-ROT-0
 *       VID-USER-ROT-90
 *       VID-USER-ROT-180
 *       VID-USER-ROT-270
 *
 *   $VID-FINAL-ROT$   -> Video Final Rotation: Rotation which is the sum of the user rotation and the core rotation if it has been allowed, does not affect the UI:
 *       VID-FINAL-ROT-0
 *       VID-FINAL-ROT-90
 *       VID-FINAL-ROT-180
 *       VID-FINAL-ROT-270
 *
 *   $SCREEN-ORIENT$   -> Screen Orientation: User adjusted screen orientation, will change windows from landscape to portrait, including the Retroarch UI:
 *       SCREEN-ORIENT-0
 *       SCREEN-ORIENT-90
 *       SCREEN-ORIENT-180
 *       SCREEN-ORIENT-270
 *
 *   $VIEW-ASPECT-ORIENT$   -> Viewport Aspect Orientation: Orientation of the aspect ratio of the retroarch viewport
 *       VIEW-ASPECT-ORIENT-HORZ
 *       VIEW-ASPECT-ORIENT-VERT
 *
 *   $CORE-ASPECT-ORIENT$   -> Core Aspect Orientation: Orientation of the aspect ratio requested by the core
 *       CORE-ASPECT-ORIENT-HORZ
 *       CORE-ASPECT-ORIENT-VERT
 *
 *   $PRESET_DIR$  -> Preset directory's name
 *
 *   $PRESET$     -> Preset's name
 *
 * If no wildcards are found within the path, or the path
 * after replacing the wildcards does not exist on disk,
 * the path returned will be uneffected.
 **/
static void video_shader_replace_wildcards(
      char *s, size_t len, char *in_preset_path,
      const struct video_shader_wildcards *values)
{
   if (strchr(s, '$'))
      video_shader_replace_wildcards_impl(s, len, in_preset_path, values);
}

/**
 * video_shader_wrap_mode_to_str:
 * @param type
 * Wrap type.
 *
 * Translates wrap mode to human-readable string identifier.
 *
 * @return human-readable string identifier of wrap mode.
 **/
static const char *video_shader_wrap_mode_to_str(enum gfx_wrap_type type)
{
   switch (type)
   {
      case RARCH_WRAP_BORDER:
         return "clamp_to_border";
      case RARCH_WRAP_EDGE:
         return "clamp_to_edge";
      case RARCH_WRAP_REPEAT:
         return "repeat";
      case RARCH_WRAP_MIRRORED_REPEAT:
         return "mirrored_repeat";
      default:
         break;
   }

   return "???";
}

/**
 * video_shader_wrap_str_to_mode:
 * @param type
 * Wrap type in human-readable string format.
 *
 * Translates wrap mode from human-readable string to enum mode value.
 *
 * @return enum mode value of wrap type.
 **/
static enum gfx_wrap_type video_shader_wrap_str_to_mode(const char *wrap_mode)
{
   if (!strcmp(wrap_mode,      "clamp_to_border"))
      return RARCH_WRAP_BORDER;
   else if (!strcmp(wrap_mode, "clamp_to_edge"))
      return RARCH_WRAP_EDGE;
   else if (!strcmp(wrap_mode, "repeat"))
      return RARCH_WRAP_REPEAT;
   else if (!strcmp(wrap_mode, "mirrored_repeat"))
      return RARCH_WRAP_MIRRORED_REPEAT;
   RARCH_WARN("[Shaders] Invalid wrapping type \"%s\". Valid ones are: \"clamp_to_border\" "
         "(default), \"clamp_to_edge\", \"repeat\" and \"mirrored_repeat\". Falling back to default.\n",
         wrap_mode);
   return RARCH_WRAP_DEFAULT;
}

bool video_shader_check_hdr_output(
      const struct video_shader *shader, unsigned output_mode)
{
   if (video_shader_hdr_output_compatible(shader, output_mode))
      return true;
   RARCH_ERR("[Shaders] Explicit HDR encoding requires a matching output.\n");
   return false;
}

static bool video_shader_parse_hdr_mode(config_file_t *conf,
      struct video_shader *shader)
{
   struct config_entry_list *entry = config_get_entry(conf, "hdr_mode");
   const char *value = entry ? entry->value : NULL;
   unsigned i;
   for (i = 0; i < shader->num_parameters; i++)
      if (!strcmp(shader->parameters[i].id, "hdr_mode"))
         return false;
   if (!value || !shader->passes || !video_shader_source_ident_is_slang(
            shader->pass[shader->passes - 1].source.path))
      return false;
   if (!strcmp(value, "auto"))
      shader->hdr_mode = 0;
   else if (value[0] >= '0' && value[0] <= '2' && !value[1])
      shader->hdr_mode = (unsigned)(value[0] - '0') + 1;
   else
      return false;
   return true;
}

/**
 * video_shader_parse_pass:
 * @param conf
 * Preset file to read from.
 * @param pass
 * Shader passes handle.
 * @param i
 * Index of shader pass.
 *
 * Parses shader pass from preset file.
 *
 * @return true if successful, otherwise false.
 **/
static bool video_shader_parse_pass(config_file_t *conf,
      struct video_shader_pass *pass, unsigned i,
      const struct video_shader_wildcards *values)
{
   size_t _len;
   char shader_var[64];
   char scale_type[64];
   char scale_type_x[64];
   char scale_type_y[64];
   char formatted_num[12];
   struct gfx_fbo_scale *scale          = NULL;
   bool tmp_bool                        = false;
   struct config_entry_list *entry      = NULL;

   scale_type[0]      = scale_type_x[0] =
   scale_type_y[0]                      = '\0';
   formatted_num[0]   = shader_var[0]   = '\0';

   snprintf(formatted_num, sizeof(formatted_num), "%u", i);

   /* Source */
   _len  = strlcpy_lit(shader_var, "shader", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);

   if (!(entry = config_get_entry(conf, shader_var)) || !entry->value)
   {
      RARCH_ERR("[Shaders] Couldn't parse shader source \"%s\".\n", shader_var);
      return false;
   }

   /* Get the absolute path and replace wildcards in the path */
   fill_pathname_expanded_and_absolute(pass->source.path,
         PATH_MAX_LENGTH, conf->path, entry->value);
   /* TODO/FIXME - dehardcode PATH_MAX_LENGTH */
   video_shader_replace_wildcards(pass->source.path,
         PATH_MAX_LENGTH, conf->path, values);

   /* Smooth */
   _len  = strlcpy_lit(shader_var, "filter_linear", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num,   sizeof(shader_var) - _len);

   if (config_get_bool(conf, shader_var, &tmp_bool))
      pass->filter = tmp_bool ? RARCH_FILTER_LINEAR : RARCH_FILTER_NEAREST;
   else
      pass->filter = RARCH_FILTER_UNSPEC;

   /* Only the first pass reads the core's frame, so it is the one
    * told the simulated size unless the preset says otherwise. */
   pass->use_simulated_res = (i == 0);
   _len  = strlcpy_lit(shader_var, "use_simulated_res", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if (config_get_bool(conf, shader_var, &tmp_bool))
      pass->use_simulated_res = tmp_bool;

   /* Wrapping mode */
   _len  = strlcpy_lit(shader_var, "wrap_mode", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if ((entry = config_get_entry(conf, shader_var))
         && (entry->value && *entry->value))
      pass->wrap = video_shader_wrap_str_to_mode(entry->value);

   /* Frame count mod */
   _len  = strlcpy_lit(shader_var, "frame_count_mod", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if ((entry = config_get_entry(conf, shader_var))
         && (entry->value && *entry->value))
      pass->frame_count_mod = (unsigned)strtoul(entry->value, NULL, 0);

   /* FBO types and mipmapping */
   _len  = strlcpy_lit(shader_var, "srgb_framebuffer", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if (config_get_bool(conf, shader_var, &tmp_bool))
   {
      if (tmp_bool)
         pass->fbo.flags |=  FBO_SCALE_FLAG_SRGB_FBO;
      else
         pass->fbo.flags &= ~FBO_SCALE_FLAG_SRGB_FBO;
   }

   _len  = strlcpy_lit(shader_var, "float_framebuffer", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if (config_get_bool(conf, shader_var, &tmp_bool))
   {
      if (tmp_bool)
         pass->fbo.flags |=  FBO_SCALE_FLAG_FP_FBO;
      else
         pass->fbo.flags &= ~FBO_SCALE_FLAG_FP_FBO;
   }

   _len  = strlcpy_lit(shader_var, "rgb10_framebuffer", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if (config_get_bool(conf, shader_var, &tmp_bool))
   {
      if (tmp_bool)
      {
         /* Only the slang chain resolves this flag to a render target
          * format; the .cg / .glsl backends would silently give 8-bit. */
         if (!string_is_equal_case_insensitive(
                  path_get_extension(pass->source.path), "slang"))
            RARCH_WARN("[Shaders] Pass %u sets \"%s\" but is not a .slang"
                  " shader; the option has no effect here.\n",
                  i, shader_var);
         pass->fbo.flags |=  FBO_SCALE_FLAG_RGB10_FBO;
      }
      else
         pass->fbo.flags &= ~FBO_SCALE_FLAG_RGB10_FBO;
   }

   _len  = strlcpy_lit(shader_var, "mipmap_input", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if (config_get_bool(conf, shader_var, &tmp_bool))
      pass->mipmap = tmp_bool;

   _len  = strlcpy_lit(shader_var, "alias", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   if (!config_get_array(conf, shader_var, pass->alias, sizeof(pass->alias)))
      *pass->alias = '\0';

   /* Scale */
   scale = &pass->fbo;
   _len  = strlcpy_lit(shader_var, "scale_type", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   config_get_array(conf, shader_var, scale_type, sizeof(scale_type));

   _len  = strlcpy_lit(shader_var, "scale_type_x", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   config_get_array(conf, shader_var, scale_type_x, sizeof(scale_type_x));

   _len  = strlcpy_lit(shader_var, "scale_type_y", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
   config_get_array(conf, shader_var, scale_type_y, sizeof(scale_type_y));

   if (*scale_type)
   {
      strlcpy(scale_type_x, scale_type, sizeof(scale_type_x));
      strlcpy(scale_type_y, scale_type, sizeof(scale_type_y));
   }
   else if (!*scale_type_x && !*scale_type_y)
      return true;

   scale->flags  |= FBO_SCALE_FLAG_VALID;
   scale->type_x  = RARCH_SCALE_INPUT;
   scale->type_y  = RARCH_SCALE_INPUT;
   scale->scale_x = 1.0;
   scale->scale_y = 1.0;

   if (*scale_type_x)
   {
      if (memcmp(scale_type_x, "source", 7) == 0)
         scale->type_x = RARCH_SCALE_INPUT;
      else if (memcmp(scale_type_x, "viewport", 9) == 0)
         scale->type_x = RARCH_SCALE_VIEWPORT;
      else if (memcmp(scale_type_x, "absolute", 9) == 0)
         scale->type_x = RARCH_SCALE_ABSOLUTE;
      else if (memcmp(scale_type_x, "original", 9) == 0)
         scale->type_x = RARCH_SCALE_ORIGINAL;
      else
      {
         RARCH_ERR("[Shaders] Invalid attribute: \"%s\".\n", scale_type_x);
         return false;
      }
   }

   if (*scale_type_y)
   {
      if (!strcmp(scale_type_y, "source"))
         scale->type_y = RARCH_SCALE_INPUT;
      else if (!strcmp(scale_type_y, "viewport"))
         scale->type_y = RARCH_SCALE_VIEWPORT;
      else if (!strcmp(scale_type_y, "absolute"))
         scale->type_y = RARCH_SCALE_ABSOLUTE;
      else if (!strcmp(scale_type_y, "original"))
         scale->type_y = RARCH_SCALE_ORIGINAL;
      else
      {
         RARCH_ERR("[Shaders] Invalid attribute: \"%s\".\n", scale_type_y);
         return false;
      }
   }

   _len = strlcpy_lit(shader_var, "scale", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);

   if (scale->type_x == RARCH_SCALE_ABSOLUTE)
   {
      int iattr          = 0;
      float fattr        = 0.0f;
      if (config_get_int(conf, shader_var, &iattr))
         scale->abs_x    = iattr;
      else if (config_get_float(conf, shader_var, &fattr))
         scale->abs_x    = (unsigned)roundf(fattr);
      else
      {
         _len = strlcpy_lit(shader_var, "scale_x", sizeof(shader_var));
         strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
         if (config_get_int(conf, shader_var, &iattr))
            scale->abs_x = iattr;
         else if (config_get_float(conf, shader_var, &fattr))
            scale->abs_x = (unsigned)roundf(fattr);
      }
   }
   else
   {
      float fattr          = 0.0f;
      if (config_get_float(conf, shader_var, &fattr))
         scale->scale_x    = fattr;
      else
      {
         _len = strlcpy_lit(shader_var, "scale_x", sizeof(shader_var));
         strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
         if (config_get_float(conf, shader_var, &fattr))
            scale->scale_x = fattr;
      }
   }

   _len = strlcpy_lit(shader_var, "scale", sizeof(shader_var));
   strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);

   if (scale->type_y == RARCH_SCALE_ABSOLUTE)
   {
      int iattr          = 0;
      float fattr        = 0.0f;
      if (config_get_int(conf, shader_var, &iattr))
         scale->abs_y    = iattr;
      else if (config_get_float(conf, shader_var, &fattr))
         scale->abs_y    = (unsigned)roundf(fattr);
      else
      {
         _len = strlcpy_lit(shader_var, "scale_y", sizeof(shader_var));
         strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
         if (config_get_int(conf, shader_var, &iattr))
            scale->abs_y = iattr;
         else if (config_get_float(conf, shader_var, &fattr))
            scale->abs_y = (unsigned)roundf(fattr);
      }
   }
   else
   {
      float fattr          = 0.0f;
      if (config_get_float(conf, shader_var, &fattr))
         scale->scale_y    = fattr;
      else
      {
         _len = strlcpy_lit(shader_var, "scale_y", sizeof(shader_var));
         strlcpy(shader_var + _len, formatted_num, sizeof(shader_var) - _len);
         if (config_get_float(conf, shader_var, &fattr))
            scale->scale_y = fattr;
      }
   }

   return true;
}

/**
 * video_shader_parse_textures:
 * @param conf
 * Preset file to read from.
 * @param shader
 * Shader pass handle.
 *
 * Parses shader textures.
 *
 * @return true if successful, otherwise false.
 **/
static bool video_shader_parse_textures(config_file_t *conf,
      struct video_shader *shader,
      const struct video_shader_wildcards *values)
{
   const char *id                        = NULL;
   const char *next                      = NULL;
   const struct config_entry_list *names = config_get_entry(conf, "textures");

   if (!names)
      return true;

   for (id = names->value; id && *id && shader->luts < GFX_MAX_TEXTURES; id = next)
   {
      size_t id_len;
      char id_buf[64];
      char idx[64 + sizeof("_wrap_mode")];
      bool mipmap                     = false;
      bool smooth                     = false;
      struct config_entry_list *entry = NULL;

      /* Find the next semicolon delimiter */
      next = strchr(id, ';');
      if (next)
      {
         id_len = (size_t)(next - id);
         next++;                       /* skip past ';' */
      }
      else
         id_len = strlen(id);

      /* Skip empty tokens */
      if (id_len == 0)
         continue;

      /* Copy token into a null-terminated buffer */
      if (id_len >= sizeof(id_buf))
         id_len = sizeof(id_buf) - 1;
      memcpy(id_buf, id, id_len);
      id_buf[id_len] = '\0';

      if (  !(entry = config_get_entry(conf, id_buf))
          || (!entry->value || !*entry->value))
      {
         RARCH_ERR("[Shaders] Cannot find path to texture \"%s\".\n",
               id_buf);
         return false;
      }

      fill_pathname_expanded_and_absolute(shader->lut[shader->luts].path,
            PATH_MAX_LENGTH, conf->path, entry->value);
      video_shader_replace_wildcards(shader->lut[shader->luts].path,
            PATH_MAX_LENGTH, conf->path, values);

      strlcpy(shader->lut[shader->luts].id, id_buf,
            sizeof(shader->lut[shader->luts].id));

      strlcpy(idx, id_buf, sizeof(idx));

      strlcpy_lit(idx + id_len, "_linear", sizeof(idx) - id_len);
      if (config_get_bool(conf, idx, &smooth))
         shader->lut[shader->luts].filter = smooth
            ? RARCH_FILTER_LINEAR
            : RARCH_FILTER_NEAREST;
      else
         shader->lut[shader->luts].filter = RARCH_FILTER_UNSPEC;

      strlcpy_lit(idx + id_len, "_mipmap", sizeof(idx) - id_len);
      if (config_get_bool(conf, idx, &mipmap))
         shader->lut[shader->luts].mipmap = mipmap;
      else
         shader->lut[shader->luts].mipmap = false;

      strlcpy_lit(idx + id_len, "_wrap_mode", sizeof(idx) - id_len);
      entry = NULL;
      if (  (entry = config_get_entry(conf, idx))
          && (entry->value && *entry->value))
         shader->lut[shader->luts].wrap = video_shader_wrap_str_to_mode(entry->value);
      entry = NULL;

      shader->luts++;
   }

   return true;
}

/**
 * video_shader_resolve_parameters:
 * @conf              : Preset file to read from.
 * @shader            : Shader passes handle.
 *
 * Resolves all shader parameters belonging to shaders
 * from the #pragma parameter lines in the shader for each pass.
 *
 **/
bool video_shader_source_resolve(const char *parent, const char *name,
      char *s, size_t len)
{
   if (!name || !*name || !s || !len)
      return false;

   s[0] = '\0';

   /* No parent: the reference is already a name of its own. */
   if (!parent || !*parent)
   {
      strlcpy(s, name, len);
      return true;
   }

   fill_pathname_resolve_relative(s, parent, name, len);
   return s[0] != '\0';
}

const char *video_shader_source_ident_name(const char *ident)
{
   if (!ident || !*ident)
      return NULL;
   return path_basename_nocompression(ident);
}

bool video_shader_source_ident_is_slang(const char *ident)
{
   if (!ident || !*ident)
      return false;
   return string_is_equal(path_get_extension(ident), "slang");
}

char *video_shader_cache_root(void)
{
   const settings_t *settings = config_get_ptr();
   return settings && *settings->paths.directory_cache
      ? strdup(settings->paths.directory_cache) : NULL;
}

/* Where entry @key of cache @kind lives. A key is letters and digits,
 * so it is only ever a file name in that directory. @root: the cache
 * directory, or NULL for the settings' one. @dir receives the directory,
 * for a writer to create. */
static bool video_shader_cache_path(enum video_shader_cache_kind kind,
      const char *root, const char *key, char *dir, size_t dir_len, char *s, size_t len)
{
   char        name[96];
   const char *k;
   const char *suffix;

   if (!key || !*key)
      return false;
   for (k = key; *k; k++)
      if (!(   (*k >= '0' && *k <= '9')
            || (*k >= 'a' && *k <= 'z')
            || (*k >= 'A' && *k <= 'Z')))
         return false;

   switch (kind)
   {
      case VIDEO_SHADER_CACHE_SPIRV:
      case VIDEO_SHADER_CACHE_VULKAN_PIPELINE:
      case VIDEO_SHADER_CACHE_DXBC:
         {
            if (!root)
            {
               settings_t *settings = config_get_ptr();
               if (!settings)
                  return false;
               root = settings->paths.directory_cache;
            }
            if (!*root)
               return false;
            if (kind == VIDEO_SHADER_CACHE_SPIRV)
            {
               fill_pathname_join_special(dir, root, "spirv", dir_len);
               suffix = ".spirv";
            }
            else if (kind == VIDEO_SHADER_CACHE_DXBC)
            {
               fill_pathname_join_special(dir, root, "dxbc", dir_len);
               suffix = ".dxbc";
            }
            else
            {
               fill_pathname_join_special(dir, root, "vkpipeline", dir_len);
               suffix = ".bin";
            }
         }
         break;
      case VIDEO_SHADER_CACHE_ORBIS_BINARY:
         strlcpy(dir, "/data/retroarch/temp", dir_len);
         suffix = ".sb";
         break;
      default:
         return false;
   }

   if ((size_t)snprintf(name, sizeof(name), "%s%s", key, suffix)
         >= sizeof(name))
      return false;
   fill_pathname_join_special(s, dir, name, len);
   return true;
}

bool video_shader_cache_map(enum video_shader_cache_kind kind,
      const char *key, video_shader_cache_view_t *view)
{
   return video_shader_cache_map_in(kind, NULL, key, view);
}

bool video_shader_cache_map_in(enum video_shader_cache_kind kind,
      const char *root, const char *key, video_shader_cache_view_t *view)
{
   char    dir[DIR_MAX_LENGTH];
   char    path[PATH_MAX_LENGTH];
   void   *data = NULL;
   int64_t len  = 0;

   if (!view)
      return false;
   view->data   = NULL;
   view->len    = 0;
   view->mapped = NULL;
   view->heap   = NULL;

   if (!video_shader_cache_path(kind, root, key, dir, sizeof(dir),
            path, sizeof(path)))
      return false;

#if defined(VFS_HAVE_FILE_MAPPING) && defined(HAVE_MMAP)
   /* Mapped where there is mmap(): the entry is parsed where it lies,
    * with no copy of the file made first. Entries are only ever
    * replaced by a rename, never rewritten, so a mapping is not cut
    * short under the reader. */
   {
      RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
      if (f)
      {
         int64_t        map_len = 0;
         int64_t        size    = filestream_get_size(f);
         const uint8_t *map     = filestream_get_mapped_ptr(f, &map_len);
         if (map && size > 0 && map_len == size)
         {
            view->mapped = f;
            view->data   = map;
            view->len    = size;
            return true;
         }
         filestream_close(f);
      }
   }
#endif

   if (!path_is_valid(path))
      return false;
   if (!filestream_read_file(path, &data, &len) || len <= 0)
   {
      if (data)
         free(data);
      return false;
   }
   view->heap = data;
   view->data = (const uint8_t*)data;
   view->len  = len;
   return true;
}

void video_shader_cache_unmap(video_shader_cache_view_t *view)
{
   if (!view)
      return;
   if (view->mapped)
      filestream_close((RFILE*)view->mapped);
   if (view->heap)
      free(view->heap);
   view->data   = NULL;
   view->len    = 0;
   view->mapped = NULL;
   view->heap   = NULL;
}

bool video_shader_cache_write(enum video_shader_cache_kind kind,
      const char *key, const void *data, size_t len)
{
   return video_shader_cache_write_in(kind, NULL, key, data, len);
}

bool video_shader_cache_write_in(enum video_shader_cache_kind kind,
      const char *root, const char *key, const void *data, size_t len)
{
   char dir[DIR_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];

   if (!data || !len || len > (size_t)-1 / 2)
      return false;
   if (!video_shader_cache_path(kind, root, key, dir, sizeof(dir),
            path, sizeof(path)))
      return false;
   /* Nor where a drive that has the cache directory was mounted */
   if (     !path_is_directory(dir)
         && (  path_dir_is_away(root || !config_get_ptr()
                  ? root : config_get_ptr()->paths.directory_cache)
            || !path_mkdir(dir)))
      return false;
   return filestream_write_file_atomic(path, data, (int64_t)len);
}

bool video_shader_source_read(const char *ident, char **buf, int64_t *len)
{
   int64_t n  = 0;
   void   *data = NULL;

   if (!ident || !*ident || !buf)
      return false;

   *buf = NULL;
   if (len)
      *len = 0;

   /* filestream_read_file() NUL terminates what it hands back, which
    * is what a compiler wants of a source. */
   if (!filestream_read_file(ident, &data, &n) || n <= 0)
   {
      if (data)
         free(data);
      return false;
   }

   *buf = (char*)data;
   if (len)
      *len = n;
   return true;
}

/**
 * video_shader_param_sources_changed:
 * @shader            : Shader passes handle.
 *
 * Stamps @shader with the identity of every pass source its parameters
 * are about to be resolved from - path, size and modification time, in
 * pass order - and reports whether that is something other than what
 * the stamp held.
 *
 * The stamp is taken ahead of the read, so a source rewritten while the
 * walk is in progress is stamped as it stood beforehand and is read
 * again on the next call.
 *
 * @return true if the parameters have to be resolved from the sources.
 **/
static bool video_shader_param_sources_changed(struct video_shader *shader)
{
   size_t i;
   unsigned n   = 0;
   bool changed = false;

   for (i = 0; i < shader->passes; i++)
   {
      const char *path = shader->pass[i].source.path;
      int64_t mtime    = 0;
      int64_t size     = 0;
      uint32_t hash    = 0;

      if (!path || !*path)
         continue;

      /* A pass count past the stamp leaves nothing to compare the
       * remainder against, so the whole set is resolved. */
      if (n >= ARRAY_SIZE(shader->param_src_hash))
      {
         changed = true;
         break;
      }

      hash = djb2_calculate(path);
      size = path_get_size(path);

      /* With no modification time there is nothing that distinguishes
       * an edit in place, so such a source is read every time. */
      if (!path_get_mtime(path, &mtime))
         changed = true;

      if (     shader->param_src_hash[n]  != hash
            || shader->param_src_size[n]  != size
            || shader->param_src_mtime[n] != mtime)
         changed = true;

      shader->param_src_hash[n]  = hash;
      shader->param_src_size[n]  = size;
      shader->param_src_mtime[n] = mtime;
      n++;
   }

   if (shader->param_src_count != n)
      changed = true;

   shader->param_src_count = n;

   return changed;
}

/* Reads through @files, unless NULL, which keeps what it reads */
static void video_shader_read_parameters(struct video_shader *shader,
      void *files)
{
   size_t i;

   /* A pass contributes what its source declares, so a walk over the
    * same sources yields the same set again and only the reset to
    * initial values is still owed. This is what holds nudging the pass
    * count in the menu - which appends or drops a pass carrying no
    * source of its own - to a stat per pass. */
   if (!video_shader_param_sources_changed(shader))
   {
      for (i = 0; i < shader->num_parameters; i++)
         video_shader_param_set(&shader->parameters[i],
               shader->parameters[i].initial);
      return;
   }

   shader->num_parameters = 0;
   shader->slang_final_hdr = false;

#ifdef DEBUG
   /* Find all parameters in our shaders. */
   RARCH_DBG("[Shaders] Finding parameters in shader passes (#pragma parameter)...\n");
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   {
      /* One include cache for the whole walk.  Every pass is expanded
       * here to harvest its '#pragma parameter' lines, and the passes
       * of a preset share helper .inc files, so without this each pass
       * re-reads the same helpers from disk. */
      void *include_cache = files
         ? files : glslang_include_cache_new();

      for (i = 0; i < shader->passes; i++)
      {
         const char *path          = shader->pass[i].source.path;
         if (!path || !*path || !path_is_valid(path))
            continue;
         /* Now uses the same slang parsing for parameters since
          * it should be the same implementation, but supporting
          * #include directives */
         slang_preprocess_parse_parameters_cached(path, shader,
               (unsigned)i, include_cache);
      }

      if (!files)
         glslang_include_cache_free(include_cache);
   }
#else
   (void)files;
   {
      struct video_shader_parameter *param = &shader->parameters[0];
      for (i = 0; i < shader->passes &&
            shader->num_parameters < ARRAY_SIZE(shader->parameters); i++)
      {
         const char *path             = shader->pass[i].source.path;
         char *buf                 = NULL;

         if (!path || !*path)
            continue;

         /* Through the same door the drivers use, so a source is
          * fetched one way whoever wants it */
         if (video_shader_source_read(path, &buf, NULL))
         {
            char *next = buf;

            /* Even though the pass is set in the loop too,
             * not all passes have parameters */
            param->pass = (int)i;

            while ((shader->num_parameters < ARRAY_SIZE(shader->parameters))
                  && *next)
            {
               int n_parsed;
               const char *line = next;
               const char *p    = NULL;
               const char *end  = NULL;
               char *endptr     = NULL;
               next += strcspn(next, "\n");
               if (*next)
                  *next++ = '\0';

               /* Check if this is a '#pragma parameter' line */
               if (strncmp("#pragma parameter", line,
                        STRLEN_CONST("#pragma parameter")))
                  continue;

               /* Parse line
                * Expected format:
                *   #pragma parameter ID "Description" initial min max [step]
                */
               p = line + STRLEN_CONST("#pragma parameter");

               /* Skip whitespace before ID */
               while (*p == ' ' || *p == '\t')
                  p++;
               if (*p == '\0')
                  continue;

               /* Extract ID (up to 63 chars, no spaces) */
               end = p;
               while (*end && *end != ' ' && *end != '\t')
                  end++;
               if (end == p)
                  continue;
               {
                  size_t id_len = (size_t)(end - p);
                  if (id_len > 63)
                     id_len = 63;
                  memcpy(param->id, p, id_len);
                  param->id[id_len] = '\0';
               }
               p = end;

               /* Skip whitespace before opening quote */
               while (*p == ' ' || *p == '\t')
                  p++;
               if (*p != '"')
                  continue;
               p++; /* skip opening quote */

               /* Extract description (up to 63 chars, until closing quote) */
               end = strchr(p, '"');
               if (!end)
                  continue;
               {
                  size_t desc_len = (size_t)(end - p);
                  if (desc_len > 63)
                     desc_len = 63;
                  memcpy(param->desc, p, desc_len);
                  param->desc[desc_len] = '\0';
               }
               p = end + 1; /* skip closing quote */

               /* Parse initial value */
               param->initial = (float)rstrtod(p, &endptr);
               if (endptr == p)
                  continue;
               p = endptr;
               n_parsed = 1;

               /* Parse minimum */
               param->minimum = (float)rstrtod(p, &endptr);
               if (endptr == p)
                  continue;
               p = endptr;
               n_parsed = 2;

               /* Parse maximum */
               param->maximum = (float)rstrtod(p, &endptr);
               if (endptr == p)
                  continue;
               p = endptr;
               n_parsed = 3;

               /* Parse optional step */
               param->step = (float)rstrtod(p, &endptr);
               if (endptr != p)
                  n_parsed = 4;

               if (n_parsed < 3)
                  continue;

               if (n_parsed < 4)
                  param->step  = 0.1f * (param->maximum - param->minimum);

               param->pass     = (int)i;

#ifdef DEBUG
               RARCH_DBG("[Shaders] Found #pragma parameter %s (%s) %f %f %f %f in pass %d.\n",
                     param->desc,    param->id,      param->initial,
                     param->minimum, param->maximum, param->step, param->pass);
#endif
               video_shader_param_set(param, param->initial);

               shader->num_parameters++;
               param++;
            }

            free(buf);
         }
      }
   }
#endif
}

/* For a chain that is being edited: a parameter that is still there
 * keeps the value it was given. */
void video_shader_resolve_parameters(struct video_shader *shader)
{
   struct param_value
   {
      float value;
      char id[sizeof(shader->parameters[0].id)];
   } *kept           = NULL;
   unsigned i, j;
   unsigned set      = 0;
   unsigned num_kept = 0;

   for (i = 0; i < shader->num_parameters; i++)
      if (video_shader_param_get(&shader->parameters[i])
            != shader->parameters[i].initial)
         set++;

   if (set && (kept = (struct param_value*)malloc(set * sizeof(*kept))))
      for (i = 0; i < shader->num_parameters && num_kept < set; i++)
      {
         float value = video_shader_param_get(&shader->parameters[i]);
         if (value == shader->parameters[i].initial)
            continue;
         kept[num_kept].value = value;
         strlcpy(kept[num_kept].id, shader->parameters[i].id,
               sizeof(kept[num_kept].id));
         num_kept++;
      }

   video_shader_read_parameters(shader, NULL);

   for (i = 0; i < num_kept; i++)
      for (j = 0; j < shader->num_parameters; j++)
      {
         struct video_shader_parameter *param = &shader->parameters[j];
         if (!string_is_equal(param->id, kept[i].id))
            continue;
         if (     kept[i].value >= param->minimum
               && kept[i].value <= param->maximum)
            video_shader_param_set(param, kept[i].value);
         break;
      }
   free(kept);
}

void *video_shader_files_ref(void *files)
{
#ifdef SHADER_LAST_PASS
   return glslang_include_cache_ref(files);
#else
   (void)files;
   return NULL;
#endif
}

void video_shader_files_free(void *files)
{
#ifdef SHADER_LAST_PASS
   glslang_include_cache_free(files);
#else
   (void)files;
#endif
}

const char *video_shader_files_text(void *files, const char *path,
      size_t *len)
{
#ifdef SHADER_LAST_PASS
   char resolved[PATH_MAX_LENGTH];
   const char *text;
   if (!files)
      return NULL;
   if ((text = glslang_include_cache_text(files, path, len)))
      return text;
   /* An include is kept as video_shader_source_resolve() names it */
   strlcpy(resolved, path, sizeof(resolved));
   path_resolve_realpath(resolved, sizeof(resolved), false);
   return glslang_include_cache_text(files, resolved, len);
#else
   (void)files;
   (void)path;
   (void)len;
   return NULL;
#endif
}

/**
 * video_shader_load_current_parameter_values:
 * @param conf
 * Preset file to read from.
 * @param shader
 * Shader passes handle.
 *
 * For each parameter in the shader, if a value is set in the config file
 * load this value to the parameter's current value.
 *
 * @return true (1) if successful, otherwise false (0).
 **/
bool video_shader_load_current_parameter_values(
      config_file_t *conf, struct video_shader *shader)
{
   size_t i;

   if (!conf)
      return false;

   /* For all parameters in the shader see if there is any config value set */
   for (i = 0; i < shader->num_parameters; i++)
   {
      const struct config_entry_list *entry = config_get_entry(conf, shader->parameters[i].id);

      /* Only try to load the parameter value if an entry exists in the config */
      if (entry)
      {
         struct video_shader_parameter *parameter = &shader->parameters[i];
         float value                              = 0.0f;

         /* Log each parameter read */
         if (config_get_float(conf, parameter->id, &value))
         {
            video_shader_param_set(parameter, value);
            RARCH_DBG("[Shaders] Load parameter value: \"%s\" = %f.\n", parameter->id, value);
         }
         else
            RARCH_WARN("[Shaders] Load parameter value: \"%s\" is set in preset but couldn't load its value.\n",
                        parameter->id);
      }
   }

   return true;
}

static const char *video_shader_scale_type_to_str(enum gfx_scale_type type)
{
   switch (type)
   {
      case RARCH_SCALE_INPUT:
         return "source";
      case RARCH_SCALE_VIEWPORT:
         return "viewport";
      case RARCH_SCALE_ABSOLUTE:
         return "absolute";
      case RARCH_SCALE_ORIGINAL:
         return "original";
      default:
         break;
   }

   return "?";
}

static void video_shader_write_scale_dim(config_file_t *conf,
      const char *dim,
      const char *formatted_num,
      enum gfx_scale_type type,
      float scale,
      unsigned absolute)
{
   char key[64];
   char dim_str[64];
   size_t _len = strlcpy(dim_str, dim, sizeof(dim_str));
   strlcpy(dim_str + _len, formatted_num, sizeof(dim_str) - _len);

   _len        = strlcpy_lit(key, "scale_type_", sizeof(key));
   strlcpy(key + _len, dim_str, sizeof(key) - _len);
   config_set_string(conf, key, video_shader_scale_type_to_str(type));

   _len        = strlcpy_lit(key, "scale_", sizeof(key));
   strlcpy(key + _len, dim_str,  sizeof(key) - _len);
   if (type == RARCH_SCALE_ABSOLUTE)
      config_set_int(conf, key, absolute);
   else
      config_set_float(conf, key, scale);
}

static void video_shader_write_fbo(config_file_t *conf,
      const char *formatted_num,
      const struct gfx_fbo_scale *fbo)
{
   char key[64];
   size_t _len = strlcpy_lit(key, "float_framebuffer", sizeof(key));
   strlcpy(key + _len, formatted_num, sizeof(key) - _len);
   config_set_string(conf, key, (fbo->flags & FBO_SCALE_FLAG_FP_FBO) ? "true" : "false");
   _len = strlcpy_lit(key, "srgb_framebuffer", sizeof(key));
   strlcpy(key + _len, formatted_num, sizeof(key) - _len);
   config_set_string(conf, key, (fbo->flags & FBO_SCALE_FLAG_SRGB_FBO) ? "true" : "false");
   /* Only emitted when set, so presets that do not use it stay
    * byte-identical to what older builds wrote. */
   if (fbo->flags & FBO_SCALE_FLAG_RGB10_FBO)
   {
      _len = strlcpy_lit(key, "rgb10_framebuffer", sizeof(key));
      strlcpy(key + _len, formatted_num, sizeof(key) - _len);
      config_set_string(conf, key, "true");
   }

   if (fbo->flags & FBO_SCALE_FLAG_VALID)
   {
      video_shader_write_scale_dim(conf, "x", formatted_num, fbo->type_x, fbo->scale_x, fbo->abs_x);
      video_shader_write_scale_dim(conf, "y", formatted_num, fbo->type_y, fbo->scale_y, fbo->abs_y);
   }
}

/**
 * video_shader_write_root_preset:
 * @conf              : Preset file to write to.
 * @shader            : Shader passes handle.
 * @preset_path       : Optional path to where the preset will be written.
 *
 * Writes preset and all associated state (passes, textures, imports,
 * etc) into @conf.
 * If @preset_path is not NULL, shader paths are saved relative to it.
 **/
static bool video_shader_write_root_preset(const struct video_shader *shader,
      const char *path)
{
   size_t i;
   char key[64];
   bool ret             = true;
   char *tmp_rel        = NULL;
   char *tmp_base       = NULL;
   config_file_t *conf  = NULL;
   char *tmp            = (char*)malloc(3 * PATH_MAX_LENGTH);

   if (!tmp)
      return false;

   if (!(conf = config_file_new_alloc()))
   {
      free(tmp);
      return false;
   }

   tmp_rel        = tmp +     PATH_MAX_LENGTH;
   tmp_base       = tmp + 2 * PATH_MAX_LENGTH;

   RARCH_DBG("[Shaders] Saving full preset to: \"%s\".\n", path);

   config_set_int(conf, "shaders", shader->passes);
   if (shader->hdr_mode)
      config_set_int(conf, "hdr_mode", shader->hdr_mode - 1);
   if (shader->feedback_pass >= 0)
      config_set_int(conf, "feedback_pass", shader->feedback_pass);

   strlcpy(tmp_base, path, PATH_MAX_LENGTH);

   /* Ensure we use a clean base like the shader passes and texture paths do */
   path_resolve_realpath(tmp_base, PATH_MAX_LENGTH, false);
   path_basedir(tmp_base);

   for (i = 0; i < shader->passes; i++)
   {
      size_t _len;
      char formatted_num[12];
      const struct video_shader_pass *pass = &shader->pass[i];

      formatted_num[0]                     = '\0';

      snprintf(formatted_num, sizeof(formatted_num), "%u", (unsigned)i);

      _len = strlcpy_lit(key, "shader", sizeof(key));
      strlcpy(key + _len, formatted_num, sizeof(key) - _len);

      strlcpy(tmp, pass->source.path, PATH_MAX_LENGTH);
      path_relative_to(tmp_rel, tmp, tmp_base, PATH_MAX_LENGTH);

      pathname_make_slashes_portable(tmp_rel);

      config_set_path(conf, key, tmp_rel);

      _len = strlcpy_lit(key, "alias", sizeof(key));
      strlcpy(key + _len, formatted_num, sizeof(key) - _len);
      config_set_string(conf, key, pass->alias);

      _len = strlcpy_lit(key, "wrap_mode",   sizeof(key));
      strlcpy(key + _len, formatted_num, sizeof(key) - _len);
      config_set_string(conf, key, video_shader_wrap_mode_to_str(pass->wrap));

      _len = strlcpy_lit(key, "mipmap_input", sizeof(key));
      strlcpy(key + _len, formatted_num, sizeof(key) - _len);
      config_set_string(conf, key, pass->mipmap ? "true" : "false");

      if (pass->use_simulated_res != (i == 0))
      {
         _len = strlcpy_lit(key, "use_simulated_res", sizeof(key));
         strlcpy(key + _len, formatted_num, sizeof(key) - _len);
         config_set_string(conf, key,
               pass->use_simulated_res ? "true" : "false");
      }

      if (pass->filter != RARCH_FILTER_UNSPEC)
      {
         _len = strlcpy_lit(key, "filter_linear", sizeof(key));
         strlcpy(key + _len, formatted_num, sizeof(key) - _len);
         config_set_string(conf, key,
               (pass->filter == RARCH_FILTER_LINEAR)
               ? "true"
               : "false");
      }

      if (pass->frame_count_mod)
      {
         _len = strlcpy_lit(key, "frame_count_mod", sizeof(key));
         strlcpy(key + _len, formatted_num, sizeof(key) - _len);
         config_set_int(conf, key, pass->frame_count_mod);
      }

      video_shader_write_fbo(conf, formatted_num, &pass->fbo);
   }

   /* Write shader parameters which are different than the default shader values */
   if (shader->num_parameters)
      for (i = 0; i < shader->num_parameters; i++)
         if (video_shader_param_get(&shader->parameters[i])
               != shader->parameters[i].initial)
            config_set_float(conf, shader->parameters[i].id,
                  video_shader_param_get(&shader->parameters[i]));

   if (shader->luts)
   {
      /* Names of the textures, each with its separator */
      size_t _len    = 0;
      char *textures = (char*)malloc(shader->luts * sizeof(shader->lut[0].id) + 1);

      if (!textures)
      {
         config_file_free(conf);
         free(tmp);
         return false;
      }

      for (i = 0; i < shader->luts; i++)
      {
         if (i)
            textures[_len++] = ';';
         _len += strlcpy(textures + _len, shader->lut[i].id,
               sizeof(shader->lut[i].id));
      }

      config_set_string(conf, "textures", textures);
      free(textures);

      /* Step through the textures in the shader */
      for (i = 0; i < shader->luts; i++)
      {
         size_t _len;
         char k[128];
         fill_pathname_abbreviated_or_relative(tmp_rel,
               tmp_base, shader->lut[i].path, PATH_MAX_LENGTH);
         pathname_make_slashes_portable(tmp_rel);
         config_set_string(conf, shader->lut[i].id, tmp_rel);

         _len = strlcpy(k, shader->lut[i].id, sizeof(k));

         /* Mipmap On or Off */
         strlcpy_lit(k + _len, "_mipmap", sizeof(k) - _len);
         config_set_string(conf, k, shader->lut[i].mipmap
               ? "true"
               : "false");

         /* Linear filter ON or OFF */
         if (shader->lut[i].filter != RARCH_FILTER_UNSPEC)
         {
            strlcpy_lit(k + _len, "_linear", sizeof(k) - _len);
            config_set_string(conf, k,
                  (shader->lut[i].filter == RARCH_FILTER_LINEAR)
                  ? "true"
                  : "false");
         }

         /* Wrap Mode */
         strlcpy_lit(k + _len, "_wrap_mode", sizeof(k) - _len);
         config_set_string(conf, k,
               video_shader_wrap_mode_to_str(shader->lut[i].wrap));
      }
   }

   /* Write the File! */
   ret = config_file_write_synced(conf, path, false);

   config_file_free(conf);
   free(tmp);

   return ret;
}

static config_file_t *video_shader_get_root_preset_config(const char *path,
      const struct video_shader_wildcards *values)
{
   char *nested_reference_path = (char*)malloc(PATH_MAX_LENGTH);
   int reference_depth           = 1;
   config_file_t *conf           = config_file_new_from_path_to_string(path);
   if (!nested_reference_path || !conf)
   {
      config_file_free(conf);
      free(nested_reference_path);
      return NULL;
   }
   while (conf->references)
   {
      /* If we have reached the max depth of nested references,
       * stop attempting to read the next reference,
       * because we are likely in a self referential loop.
       *
       * SHADER_MAX_REFERENCE_DEPTH references deep seems
       * like more than enough depth for expected usage */
      if (reference_depth > SHADER_MAX_REFERENCE_DEPTH)
      {
         RARCH_ERR("[Shaders] Get root preset - Exceeded maximum reference depth (%u) without finding a full preset. "
               "This chain of referenced presets is likely cyclical.\n", SHADER_MAX_REFERENCE_DEPTH);
         config_file_free(conf);
         free(nested_reference_path);
         return NULL;
      }
      /* Get the absolute path and replace wildcards in the path */
      fill_pathname_expanded_and_absolute(nested_reference_path,
            PATH_MAX_LENGTH, conf->path, config_file_next_reference(conf, NULL));
      video_shader_replace_wildcards(nested_reference_path,
            PATH_MAX_LENGTH, conf->path, values);
      /* Create a new config from the referenced path */
      config_file_free(conf);
      /* If we can't read the reference preset */
      if (!(conf = config_file_new_from_path_to_string(nested_reference_path)))
      {
         RARCH_WARN("[Shaders] Could not read shader preset in #reference line: \"%s\".\n", nested_reference_path);
         free(nested_reference_path);
         return NULL;
      }
      reference_depth += 1;
   }
   free(nested_reference_path);
   return conf;
}

/**
 * video_shader_check_reference_chain:
 * @param path_to_save
 * Path of the preset we want to validate is safe to save as
 * a simple preset.
 * @param reference_path
 * Path of the reference which we would want to write into
 * the new preset.
 *
 * Checks to see if we can save a valid simple preset
 * (preset with a #reference in it) to this path.
 *
 * This takes into account reference links which can't be
 * loaded and if saving this file would create a creating
 * circular reference chain, because some link in
 * the chain references the file path we want to save to.
 *
 * Checks each preset in the chain of presets with #reference
 * Starts with reference_path. If it has no reference, then
 * our check is valid.
 * If it has a #reference, then check that the reference path
 * is not the same as path_to_save.

 * If it is not the same path, then go the the next nested reference
 *
 * Continues this until it finds a preset without #reference in it,
 * or it hits the maximum recursion depth (at that point
 * it is probably in a self referential cycle)
 *
 * @return true (1) if it was able to load all presets and
 * found a full preset, otherwise false (0).
 **/
static bool video_shader_check_reference_chain_for_save(
      const char *path_to_save, const char *ref_path)
{
   char *buf;
   char *path_to_save_conformed;
   char *nested_ref_path;
   int ref_depth          = 1;
   bool ret               = true;
   config_file_t *conf    = config_file_new_from_path_to_string(ref_path);

   if (!conf)
   {
      RARCH_ERR("[Shaders] Could not read the #reference preset: \"%s\".\n", ref_path);
      return false;
   }

   buf = (char*)malloc(2 * PATH_MAX_LENGTH);
   if (!buf)
   {
      config_file_free(conf);
      return false;
   }
   path_to_save_conformed = buf;
   nested_ref_path        = buf + PATH_MAX_LENGTH;

   strlcpy(path_to_save_conformed, path_to_save, PATH_MAX_LENGTH);
   pathname_conform_slashes_to_os(path_to_save_conformed);

   while (conf->references)
   {
      /* If we have reached the max depth of nested references,
       * we are likely in a self-referential loop. */
      if (ref_depth > SHADER_MAX_REFERENCE_DEPTH)
      {
         RARCH_ERR("[Shaders] Check reference chain for save - "
                   "Exceeded maximum reference depth(%u) without "
                   "finding a full preset. This chain of referenced "
                   "presets is likely cyclical.\n",
                   SHADER_MAX_REFERENCE_DEPTH);
         ret = false;
         break;
      }

      /* Get the absolute path and replace wildcards in the path */
      fill_pathname_expanded_and_absolute(nested_ref_path,
            PATH_MAX_LENGTH, conf->path, config_file_next_reference(conf, NULL));
      video_shader_replace_wildcards(nested_ref_path,
            PATH_MAX_LENGTH, conf->path, NULL);

      /* If one of the reference paths is the same as the file we want
       * to save, this reference chain would be cyclical. */
      if (string_is_equal(nested_ref_path, path_to_save_conformed))
      {
         RARCH_WARN("[Shaders] Saving preset:\n"
                    "        \"%s\"\n"
                    "        With a #reference of:\n"
                    "        \"%s\"\n"
                    "        Would create a cyclical reference in preset:\n"
                    "        \"%s\"\n"
                    "        Which already references preset:\n"
                    "        \"%s\"\n",
                    path_to_save_conformed, ref_path,
                    conf->path, nested_ref_path);
         ret = false;
         break;
      }

      /* Walk to the next link in the reference chain */
      config_file_free(conf);
      conf = config_file_new_from_path_to_string(nested_ref_path);

      if (!conf)
      {
         RARCH_WARN("[Shaders] Could not read shader preset "
               "in #reference line: \"%s\".\n", nested_ref_path);
         free(buf);
         return false;
      }

      ref_depth++;
   }

   config_file_free(conf);
   free(buf);
   return ret;
}

/**
 * video_shader_write_referenced_preset:
 * @param path
 * File to write to
 * @param shader
 * Shader preset to write
 *
 * Writes a referenced preset to disk
 * A referenced preset is a preset which includes the #reference directive
 * as it's first line to specify a root preset and can also
 * include parameter and texture values to override the values
 * of the root preset
 *
 * @return false if a referenced preset cannot be saved
 **/
static bool video_shader_write_referenced_preset(
      const struct video_shader *shader,
      const char *path_to_save)
{
   size_t i, config_dir_len;
   char *buf;
   char *config_dir;
   char *path_to_ref;
   char *path_to_save_conformed;
   config_file_t *conf                    = NULL;
   config_file_t *ref_conf                = NULL;
   struct video_shader *ref_shader        = (struct video_shader*)
      calloc(1, sizeof(*ref_shader));
   bool ret                               = false;

   if (!ref_shader)
      return false;

   buf = (char*)malloc(3 * PATH_MAX_LENGTH + DIR_MAX_LENGTH);
   if (!buf)
   {
      free(ref_shader);
      return false;
   }
   path_to_ref            = buf;
   path_to_save_conformed = buf +     PATH_MAX_LENGTH;
   config_dir             = buf + 2 * PATH_MAX_LENGTH;
   /* abs_tmp_ref_path / path_for_save reuse slot at offset
    * 2*PATH_MAX_LENGTH + DIR_MAX_LENGTH */

   strlcpy(path_to_save_conformed, path_to_save, PATH_MAX_LENGTH);
   pathname_conform_slashes_to_os(path_to_save_conformed);

   config_dir[0]                          = '\0';
   path_to_ref[0]                         = '\0';

   fill_pathname_application_special(config_dir, DIR_MAX_LENGTH,
         APPLICATION_SPECIAL_DIRECTORY_CONFIG);
   config_dir_len = strlen(config_dir);

   if (!*shader->loaded_preset_path)
   {
      RARCH_WARN("[Shaders] Saving full preset because the loaded shader "
            "does not have "
            "a path to a previously loaded preset file on disk.\n");
      goto end;
   }

   if (!strncmp(path_basename_nocompression(shader->loaded_preset_path),
            "retroarch",
            STRLEN_CONST("retroarch")))
   {
      RARCH_WARN("[Shaders] Saving full preset because "
            "a reference to the "
            "ever-changing retroarch preset can't be saved.\n");
      goto end;
   }

   strlcpy(path_to_ref, shader->loaded_preset_path, PATH_MAX_LENGTH);
   pathname_conform_slashes_to_os(path_to_ref);

   if (!(ref_conf = config_file_new_from_path_to_string(path_to_ref)))
   {
      RARCH_WARN("[Shaders] Saving full preset because the initially "
            "loaded preset can't be loaded. "
            "It was likely renamed or deleted.\n");
      goto end;
   }

   if (ref_conf->references)
   {
      char *abs_tmp_ref_path = buf + 2 * PATH_MAX_LENGTH + DIR_MAX_LENGTH;
      abs_tmp_ref_path[0] = '\0';
      fill_pathname_expanded_and_absolute(abs_tmp_ref_path, PATH_MAX_LENGTH,
            ref_conf->path, config_file_next_reference(ref_conf, NULL));
      video_shader_replace_wildcards(abs_tmp_ref_path,
            PATH_MAX_LENGTH, ref_conf->path, NULL);
      pathname_conform_slashes_to_os(abs_tmp_ref_path);

      if (string_is_equal(abs_tmp_ref_path, path_to_save_conformed))
      {
         strlcpy(path_to_ref, abs_tmp_ref_path, PATH_MAX_LENGTH);
         config_file_free(ref_conf);
         ref_conf = config_file_new_from_path_to_string(path_to_ref);
      }
   }

   if (      string_is_equal(path_to_ref, path_to_save_conformed)
         || (  config_dir_len
            && !strncmp(config_dir, path_to_ref, config_dir_len)))
   {
      if (ref_conf->references)
      {
         fill_pathname_expanded_and_absolute(path_to_ref, PATH_MAX_LENGTH,
               ref_conf->path, config_file_next_reference(ref_conf, NULL));
         video_shader_replace_wildcards(path_to_ref,
               PATH_MAX_LENGTH, ref_conf->path, NULL);

         if (string_is_equal(path_to_ref, path_to_save_conformed))
         {
            config_file_free(ref_conf);
            ref_conf = config_file_new_from_path_to_string(path_to_ref);

            if (ref_conf && ref_conf->references)
            {
               fill_pathname_expanded_and_absolute(path_to_ref, PATH_MAX_LENGTH,
                     ref_conf->path, config_file_next_reference(ref_conf, NULL));
               video_shader_replace_wildcards(path_to_ref,
                     PATH_MAX_LENGTH, ref_conf->path, NULL);
            }
            else
            {
               RARCH_WARN("[Shaders] Saving full preset because "
                     "a preset which "
                     "would reference itself can't be saved.\n");
               goto end;
            }
         }
      }
      else
      {
         RARCH_WARN("[Shaders] Saving full preset because "
               "a preset which "
               "would reference itself can't be saved.\n");
         goto end;
      }
   }

   if (!video_shader_check_reference_chain_for_save(
            path_to_save_conformed, path_to_ref))
   {
      RARCH_WARN("[Shaders] Saving full preset because saving a "
            "simple preset would result "
            "in a cyclical reference, or a preset in the reference "
            "chain could not be read.\n");
      goto end;
   }

   RARCH_DBG("[Shaders] Reading preset to compare with "
         "current values: \"%s\".\n", path_to_save_conformed);

   if (!video_shader_load_preset_into_shader(path_to_ref, ref_shader))
   {
      RARCH_WARN("[Shaders] Saving full preset because "
            "the preset could not be loaded from #reference line: \"%s\".\n",
            path_to_ref);
      goto end;
   }

   if (!(conf = config_file_new_alloc()))
      goto end;

   conf->path = strdup(path_to_save_conformed);

   config_file_add_reference(conf, path_to_ref);
   if (shader->hdr_mode != ref_shader->hdr_mode)
   {
      if (shader->hdr_mode)
         config_set_int(conf, "hdr_mode", shader->hdr_mode - 1);
      else
         config_set_string(conf, "hdr_mode", "auto");
   }


   conf->flags |= CONF_FILE_FLG_MODIFIED;

   if (shader->passes != ref_shader->passes)
   {
      RARCH_WARN("[Shaders] Passes (number of passes) "
                  "- Current value doesn't match referenced value "
                  "- Full preset will be saved instead of simple preset.\n");
      goto end;
   }
   else
   {
      bool continue_saving_ref                     = true;

      for (i = 0; (i < shader->passes && continue_saving_ref);
            i++)
      {
         const struct video_shader_pass *pass      = &shader->pass[i];
         const struct video_shader_pass *root_pass = &ref_shader->pass[i];
         const struct gfx_fbo_scale *fbo           = &pass->fbo;
         const struct gfx_fbo_scale *root_fbo      = &root_pass->fbo;

         if (!string_is_equal(pass->source.path, root_pass->source.path))
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u path", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && pass->filter != root_pass->filter)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u filter", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && pass->wrap != root_pass->wrap)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u wrap", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && pass->frame_count_mod != root_pass->frame_count_mod)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u frame_count", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && pass->mipmap != root_pass->mipmap)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u mipmap", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref
               && pass->use_simulated_res != root_pass->use_simulated_res)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u use_simulated_res", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && !string_is_equal(pass->alias, root_pass->alias))
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u alias", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && fbo->type_x != root_fbo->type_x)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u type_x", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && fbo->type_y != root_fbo->type_y)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u type_y", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && fbo->scale_x != root_fbo->scale_x)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u scale_x", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && fbo->scale_y != root_fbo->scale_y)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u scale_y", i);
#endif
            continue_saving_ref = false;
         }

         if (      continue_saving_ref
               && (fbo->flags & FBO_SCALE_FLAG_FP_FBO) != (root_fbo->flags & FBO_SCALE_FLAG_FP_FBO))
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u fp_fbo", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref
               && (fbo->flags & FBO_SCALE_FLAG_SRGB_FBO) != (root_fbo->flags &
                  FBO_SCALE_FLAG_SRGB_FBO))
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u srgb_fbo", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref
               && (fbo->flags & FBO_SCALE_FLAG_RGB10_FBO) != (root_fbo->flags &
                  FBO_SCALE_FLAG_RGB10_FBO))
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u rgb10_fbo", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref
               && ((fbo->flags & FBO_SCALE_FLAG_VALID) != (root_fbo->flags & FBO_SCALE_FLAG_VALID)))
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u valid", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && fbo->abs_x != root_fbo->abs_x)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u abs_x", i);
#endif
            continue_saving_ref = false;
         }

         if (continue_saving_ref && fbo->abs_y != root_fbo->abs_y)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Pass %u abs_y", i);
#endif
            continue_saving_ref = false;
         }

         if (!continue_saving_ref)
         {
#ifdef DEBUG
            RARCH_WARN("[Shaders] Current value doesn't match referenced value "
                  "- Full preset will be saved instead of simple preset.\n");
#endif
            goto end;
         }
      }
   }

   /* The lists below are compared entry by entry */
   if (     shader->num_parameters != ref_shader->num_parameters
         || shader->luts           != ref_shader->luts)
      goto end;

   if (shader->num_parameters)
   {
      for (i = 0; i < shader->num_parameters; i++)
      {
         if (     video_shader_param_get(&shader->parameters[i])
               != video_shader_param_get(&ref_shader->parameters[i]))
            config_set_float(conf, shader->parameters[i].id,
                  video_shader_param_get(&shader->parameters[i]));
      }
   }

   if (shader->luts)
   {
      for (i = 0; i < shader->luts; i++)
      {
         if (!string_is_equal(ref_shader->lut[i].path,
                  shader->lut[i].path))
         {
            /* Reuse slot 3 of buf for path_for_save */
            char *path_for_save = buf + 2 * PATH_MAX_LENGTH + DIR_MAX_LENGTH;

            fill_pathname_abbreviated_or_relative(path_for_save,
                  conf->path, shader->lut[i].path, PATH_MAX_LENGTH);
            pathname_make_slashes_portable(path_for_save);
            config_set_string(conf, shader->lut[i].id, path_for_save);
#ifdef DEBUG
            RARCH_DBG("[Shaders] Texture override \"%s\" = \"%s\".\n",
                  shader->lut[i].id, path_for_save);
#endif
         }
      }
   }

   RARCH_DBG("[Shaders] Saving simple preset to: \"%s\"\n",
         path_to_save_conformed);
   ret = config_file_write_synced(conf, path_to_save_conformed, false);

end:

   config_file_free(conf);
   config_file_free(ref_conf);
   free(ref_shader);
   free(buf);

   return ret;
}

/* NUL-terminated paths in reference application order. */
struct video_shader_watch_chain
{
   char *data;
   size_t used;
   size_t capacity;
   size_t count;
};

static void video_shader_watch_append(struct video_shader_watch_chain *chain,
      const char *path)
{
   size_t len = strlen(path) + 1;
   if (len > (size_t)-1 - chain->used)
      return;
   if (len > chain->capacity - chain->used)
   {
      size_t capacity = chain->used + len;
      char *data;
      if (chain->capacity <= (size_t)-1 / 2 && capacity < chain->capacity * 2)
         capacity = chain->capacity * 2;
      if (!(data = (char*)realloc(chain->data, capacity)))
         return;
      chain->capacity = capacity;
      chain->data = data;
   }
   memcpy(chain->data + chain->used, path, len);
   chain->used += len;
   chain->count++;
}

struct video_shader_watch_paths
{
   const char *preset;
   const char *original;
   const char *chain;
   size_t remaining;
   const struct video_shader_pass *pass;
};

static const char *video_shader_watch_next(void *ctx)
{
   struct video_shader_watch_paths *paths = (struct video_shader_watch_paths*)ctx;
   const char *path = paths->preset;
   if (path)
   {
      paths->preset = NULL;
      return path;
   }
   if ((path = paths->original))
   {
      paths->original = NULL;
      return path;
   }
   if (paths->remaining)
   {
      path = paths->chain;
      paths->chain += strlen(path) + 1;
      paths->remaining--;
      return path;
   }
   return (paths->pass++)->source.path;
}

/**
 * video_shader_watch_preset_files:
 * @param shader
 * Parsed shader whose root preset and pass sources should be watched.
 * @param original_path
 * The preset path the user loaded, when it differs from the root
 * (i.e. it went through a #reference chain); NULL otherwise.
 * @param chain
 * Every preset in the reference chains, in application order; NULL when there are none.
 *
 * (Re)creates the file watcher over everything whose edit should
 * trigger a live reload: the root preset, every pass source, the
 * originally loaded preset and each intermediate reference.
 **/
static void video_shader_watch_preset_files(struct video_shader *shader,
      const char *original_path, const struct video_shader_watch_chain *chain)
{
   struct video_shader_watch_paths paths;
   int event_mask = FILE_WATCH_EVENT_MODIFIED
         | FILE_WATCH_EVENT_WRITE_FILE_CLOSED | FILE_WATCH_EVENT_FILE_MOVED
         | FILE_WATCH_EVENT_FILE_DELETED;
   size_t count = 1 + (size_t)shader->passes;

   paths.preset   = shader->path;
   paths.original = original_path && !string_is_equal(original_path, shader->path)
         ? original_path : NULL;
   paths.chain    = chain ? chain->data : NULL;
   paths.remaining = chain ? chain->count : 0;
   paths.pass     = shader->pass;
   if (paths.original)
      count++;
   count += paths.remaining;

   file_watch_free(file_change_data);
   file_change_data = file_watch_new_iter(count, video_shader_watch_next,
         &paths, event_mask);
}

/**
 * video_shader_load_root_config_into_shader:
 * @param conf
 * Preset file to read from.
 * @param shader
 * Shader handle.
 *
 * Loads preset file and all associated state
 * (passes, textures, imports, etc).
 *
 * @return true (1) if successful, otherwise false (0).
 **/
static bool video_shader_load_root_config_into_shader(
      config_file_t *conf,
      struct video_shader *shader,
      const struct video_shader_wildcards *values, void *files)
{
   size_t i;
   unsigned num_passes = 0;

   /* This sets the shader to empty */
   memset(shader, 0, sizeof(*shader));

   if (!config_get_uint(conf, "shaders", &num_passes))
      return false;
   if (!num_passes)
      return false;

   if (!config_get_int(conf, "feedback_pass", &shader->feedback_pass))
      shader->feedback_pass = -1;

   shader->passes = MIN(num_passes, GFX_MAX_SHADERS);

   /* Set the path of the root preset for this shader */
   strlcpy(shader->path, conf->path, sizeof(shader->path));

   /* Set the path of the original preset which was loaded, for
    * a full preset config this is the same as the root config
    * For simple presets (using #reference) this different than
    * the root preset and it is the path to the
    * simple preset originally loaded, but that is set inside
    * video_shader_load_preset_into_shader*/
   strlcpy(shader->loaded_preset_path, conf->path,
         sizeof(shader->loaded_preset_path));

   for (i = 0; i < shader->passes; i++)
   {
      if (!video_shader_parse_pass(conf, &shader->pass[i], (unsigned)i,
               values))
         return false;
   }

   if (!video_shader_parse_textures(conf, shader, values))
      return false;

   /* Load the parameter values */
   video_shader_read_parameters(shader, files);

   /* Load the parameter values */
   video_shader_load_current_parameter_values(conf, shader);
   if (num_passes == shader->passes)
      video_shader_parse_hdr_mode(conf, shader);


#ifdef DEBUG
   RARCH_DBG("[Shaders] Number of passes: %u.\n", shader->passes);
   RARCH_DBG("[Shaders] Number of textures: %u.\n", shader->luts);

   /* Log Texture Names & Paths */
   for (i = 0; i < shader->luts; i++)
      RARCH_DBG("[Shaders] \"%s\" = \"%s\".\n", shader->lut[i].id,
            shader->lut[i].path);
#endif

   return true;
}

/**
 * video_shader_override_values:
 * @param override_conf
 * Config file who's values will be copied on top of conf
 * @param shader
 * Shader to be affected
 *
 * Takes values from override_config and overrides values of the shader
 *
 * @return 0 if nothing is overridden , 1 if something is overridden
 **/
static bool video_shader_override_values(config_file_t *override_conf,
      struct video_shader *shader,
      const struct video_shader_wildcards *values)
{
   size_t i;
   bool return_val                     = false;

   if (!shader || !override_conf)
      return false;

   if (video_shader_parse_hdr_mode(override_conf, shader))
      return_val = true;

   /* If the shader has parameters */
   if (shader->num_parameters)
   {
      /* Step through the parameters in the shader
       * and see if there is an entry for each in the override config */
      for (i = 0; i < shader->num_parameters; i++)
      {
         /* If the parameter is in the reference config */
         if (config_get_entry(override_conf, shader->parameters[i].id))
         {
            struct video_shader_parameter *parameter = &shader->parameters[i];
            float value                              = 0.0f;

            /* Set the shader's parameter value */
            if (config_get_float(override_conf, parameter->id, &value))
               video_shader_param_set(parameter, value);

#ifdef DEBUG
            RARCH_DBG("[Shaders] Parameter: \"%s\" = %f.\n",
                  parameter->id,
                  video_shader_param_get(parameter));
#endif

            return_val = true;
         }
      }
   }

   /* --------------------------------------------------------------
    * ----- Resolve Override texture paths to absolute paths--------
    * --------------------------------------------------------------*/

   /* If the shader has textures */
   if (shader->luts)
   {
      char *tex_buf           = (char*)malloc(2 * PATH_MAX_LENGTH);

      if (!tex_buf)
         return return_val;

      {
         char *tex_path          = tex_buf;
         char *override_tex_path = tex_buf + PATH_MAX_LENGTH;

      /* Step through the textures in the shader and see if there is an entry
       * for each in the override config */
      for (i = 0; i < shader->luts; i++)
      {
         /* If the texture is defined in the reference config */
         if (config_get_entry(override_conf, shader->lut[i].id))
         {
            /* Texture path from the config */
            config_get_path(override_conf, shader->lut[i].id, tex_path,
                  PATH_MAX_LENGTH);
            /* Get the absolute path and replace wildcards in the path */
            fill_pathname_expanded_and_absolute(override_tex_path,
                  PATH_MAX_LENGTH, override_conf->path, tex_path);
            video_shader_replace_wildcards(override_tex_path,
                  PATH_MAX_LENGTH, override_conf->path, values);
            strlcpy(shader->lut[i].path, override_tex_path,
                  sizeof(shader->lut[i].path));
#ifdef DEBUG
            RARCH_DBG("[Shaders] Texture: \"%s\" = %s.\n",
                        shader->lut[i].id,
                        shader->lut[i].path);
#endif
            return_val = true;
         }
      }

      }

      free(tex_buf);
   }

   return return_val;
}

/* Appends second's passes, LUTs and parameters to first, in place.
 * Parameters come from the two resolved lists: a value the second
 * preset sets wins, and a parameter owned by a pass past the limit
 * is left out with its pass. */
static void video_shader_append_shader(struct video_shader *first,
      const struct video_shader *second)
{
   unsigned i, j;
   unsigned base = first->passes;
   unsigned kept = 0;

   if (base < GFX_MAX_SHADERS)
      kept = MIN(second->passes, GFX_MAX_SHADERS - base);

   for (i = 0; i < kept; i++)
      first->pass[base + i] = second->pass[i];
   first->passes = base + kept;

   /* The second preset's first pass now reads the first preset's
    * output, not the core's frame. */
   if (kept)
   {
      first->pass[base].use_simulated_res = false;
      first->hdr_mode = (kept == second->passes) ? second->hdr_mode : 0;
   }

   for (i = 0; i < second->luts; i++)
   {
      bool found = false;
      if (first->luts >= GFX_MAX_TEXTURES)
         break;
      for (j = 0; j < first->luts; j++)
      {
         if (!strncmp(second->lut[i].id, first->lut[j].id,
                  sizeof(first->lut[j].id)))
         {
            found = true;
            break;
         }
      }
      if (!found)
         first->lut[first->luts++] = second->lut[i];
   }

   for (i = 0; i < second->num_parameters; i++)
   {
      const struct video_shader_parameter *src = &second->parameters[i];
      struct video_shader_parameter *dst       = NULL;

      if (src->pass < 0 || (unsigned)src->pass >= kept)
         continue;

      for (j = 0; j < first->num_parameters; j++)
      {
         if (string_is_equal(first->parameters[j].id, src->id))
         {
            dst = &first->parameters[j];
            break;
         }
      }

      if (!dst)
      {
         if (first->num_parameters >= GFX_MAX_PARAMETERS)
            continue;
         dst          = &first->parameters[first->num_parameters++];
         dst->pass    = src->pass + (int)base;
         dst->minimum = src->minimum;
         dst->initial = src->initial;
         dst->maximum = src->maximum;
         dst->step    = src->step;
         strlcpy(dst->id,   src->id,   sizeof(dst->id));
         strlcpy(dst->desc, src->desc, sizeof(dst->desc));
      }
      video_shader_param_set(dst, video_shader_param_get(src));
   }
}

/**
 * video_shader_write_preset:
 * @param path
 * File to write to
 * @param shader
 * Shader to write
 * @param reference
 * Whether a simple preset should be written
 * with the #reference to another preset in it.
 *
 * Writes a preset to disk. Can be written as a simple preset
 * (With the #reference directive in it) or a full preset.
 * @return true on success, otherwise false on failure
 **/
bool video_shader_write_preset(const char *path,
      const struct video_shader *shader,
      bool reference)
{
   if (!shader || !path || !*path)
      return false;

   /* If we should still save a referenced preset do it now */
   if (reference)
   {
      if (video_shader_write_referenced_preset(shader, path))
         return true;

      RARCH_WARN("[Shaders] Failed writing simple preset to \"%s\" "
            "- Full preset will be saved instead.\n", path);
   }

   /* If we aren't saving a referenced preset or weren't able to save one
    * then save a full preset */
   return video_shader_write_root_preset(shader, path);
}

/**
 * video_shader_load_preset_into_shader:
 * @param path
 * Path to preset file, could be a
 * Simple Preset (including a #reference) or Full Preset.
 * @param shader
 * Shader.
 *
 * Loads preset file to a shader including passes, textures
 * and parameters
 *
 * @return true on success, otherwise false on failure.
 **/
/* Copies a driver's fully loaded shader into a menu-owned struct
 * instead of re-parsing the preset chain from disk. The struct is
 * self-contained inline arrays with one exception:
 * pass[i].source.string.{vertex,fragment} are driver-owned heap
 * strings filled during driver compilation - the copy must not
 * alias them, and the menu never uses them, so they are cleared.
 * File-watch registration runs here exactly as the parse path runs
 * it, so the copy is a drop-in for the parse. */
void video_shader_copy_for_menu(struct video_shader *dst,
      const struct video_shader *src)
{
   video_shader_copy(dst, src);
   if (config_get_ptr()->bools.video_shader_watch_files)
      video_shader_watch_preset_files(dst, NULL, NULL);
}

void video_shader_copy(struct video_shader *dst,
      const struct video_shader *src)
{
   unsigned i;
   /* Parameters contain atomics. Copy the plain tail separately. */
   size_t offset = offsetof(struct video_shader, feedback_pass);
   for (i = 0; i < GFX_MAX_PARAMETERS; i++)
      video_shader_param_copy(&dst->parameters[i], &src->parameters[i]);
   memcpy((char*)dst + offset, (const char*)src + offset, sizeof(*dst) - offset);
   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      dst->pass[i].source.string.vertex   = NULL;
      dst->pass[i].source.string.fragment = NULL;
   }
}

static bool video_shader_load_preset_internal(const char *path,
      struct video_shader *shader, bool watch,
      const struct video_shader_wildcards *values,
      struct video_shader_watch_chain *chain, void *files);

bool video_shader_load_preset_beside(const char *path,
      struct video_shader *shader, const struct video_shader *beside,
      void **files)
{
#ifdef SHADER_LAST_PASS
   if (files && !*files)
      *files = glslang_include_cache_new();
#endif
   if (!beside || !string_is_equal(beside->loaded_preset_path, path))
      return video_shader_load_preset_internal(path, shader, true, NULL,
            NULL, files ? *files : NULL);
   video_shader_copy(shader, beside);
   return true;
}

/* Each open config owns its path, so every depth can reuse scratch. */
static void video_shader_apply_references(config_file_t *conf,
      struct video_shader *shader, struct video_shader_watch_chain *watch_paths,
      unsigned depth, char *scratch,
      const struct video_shader_wildcards *values)
{
   const char *ref = NULL;
   if (depth < SHADER_MAX_REFERENCE_DEPTH)
      while ((ref = config_file_next_reference(conf, ref)))
      {
         config_file_t *child;
         fill_pathname_expanded_and_absolute(scratch, PATH_MAX_LENGTH,
               conf->path, ref);
         video_shader_replace_wildcards(scratch, PATH_MAX_LENGTH, conf->path,
               values);
         if ((child = config_file_new_from_path_to_string(scratch)))
         {
            video_shader_apply_references(child, shader, watch_paths,
                  depth + 1, scratch, values);
            config_file_free(child);
         }
         else
            RARCH_WARN("[Shaders] No preset located at \"%s\".\n", scratch);
      }

   video_shader_override_values(conf, shader, values);
   if (watch_paths && !string_is_empty(conf->path))
      video_shader_watch_append(watch_paths, conf->path);
}

static void video_shader_simulated_resolution(struct video_shader *shader)
{
   const settings_t *settings = config_get_ptr();
   unsigned w = settings->uints.video_shader_simulated_input_resolution_width;
   unsigned h = settings->uints.video_shader_simulated_input_resolution_height;
   shader->sim_source_dims    = 0;
   if (settings->bools.video_shader_simulated_input_resolution && w && h)
      shader->sim_source_dims = VIDEO_SCALE_PACK(w, h);
}

/* With @chain, on any thread: the wildcards are @values, and what the
 * settings ask for is left to video_shader_read_adopt(), which @chain is
 * for and is the caller's to free. The passes' sources are read through
 * @files, unless NULL, and stay in it. */
static bool video_shader_load_preset_internal(const char *path,
      struct video_shader *shader, bool watch,
      const struct video_shader_wildcards *values,
      struct video_shader_watch_chain *chain, void *files)
{
   char *path_to_ref;
   bool ret                                     = true;
   config_file_t *conf                          = NULL;
   struct video_shader_watch_chain watch_chain = {0};
   const char *ref_path;
   config_file_t *root_conf                     = video_shader_get_root_preset_config(path,
         values);

   if (!root_conf)
   {
      RARCH_WARN("[Shaders] Could not read root preset: \"%s\".\n", path);
      return false;
   }

   path_to_ref = (char*)malloc(PATH_MAX_LENGTH);
   if (!path_to_ref)
   {
      config_file_free(root_conf);
      return false;
   }

   /* Check if the root preset is a valid shader chain
      If the config has a shaders entry then it is considered
      a shader chain config, vs a config which may only have
      parameter values and texture overrides
   */
   if (!config_get_entry(root_conf, "shaders"))
   {
      RARCH_WARN("[Shaders] Root preset is not a valid shader chain because it has no shaders entry: \"%s\".\n", path);
      ret = false;
      goto end;
   }

   /* If the root_conf path matches the original path then
    * there are no references so we just load it and go to the end */
   if (string_is_equal(root_conf->path, path))
   {
      /* Load the config from the shader chain from the first reference into the shader */
      video_shader_load_root_config_into_shader(root_conf, shader, values,
            files);
      if (watch && config_get_ptr()->bools.video_shader_watch_files)
         video_shader_watch_preset_files(shader, NULL, NULL);
      goto end;
   }

   /* Get the config from the initial preset file
    * We don't need to check it's validity because it must
    * have been valid to get the root preset */
   conf = config_file_new_from_path_to_string(path);

   if (!conf || !conf->references)
   {
      ret = false;
      goto end;
   }

#ifdef DEBUG
   RARCH_DBG("[Shaders] Crawl preset reference chain...\n");
#endif

   /**
    * Check references starting with the second to make sure
    * they do not have a shader chains in them
   **/
   ref_path = config_file_next_reference(conf, NULL);
   while ((ref_path = config_file_next_reference(conf, ref_path)))
   {
      config_file_t *tmp_conf = NULL;

      /* Get the absolute path and replace wildcards in the path */
      fill_pathname_expanded_and_absolute(path_to_ref, PATH_MAX_LENGTH,
            conf->path, ref_path);
      /* TODO/FIXME - dehardcode PATH_MAX_LENGTH */
      video_shader_replace_wildcards(path_to_ref, PATH_MAX_LENGTH, conf->path,
            values);

      if ((tmp_conf = video_shader_get_root_preset_config(path_to_ref, values)))
      {
         /* Check if the config is a valid shader chain config
            If the config has a shaders entry then it is considered
            a shader chain config, vs a config which may only have
            parameter values and texture overrides */
         if (config_get_entry(tmp_conf, "shaders"))
         {
            RARCH_WARN("[Shaders] Additional #reference entries pointing at shader chain presets are not supported: \"%s\".\n", path_to_ref);
            config_file_free(tmp_conf);
            ret = false;
            goto end;
         }
         config_file_free(tmp_conf);
      }
      else
      {
         RARCH_WARN("[Shaders] Could not load root preset for #reference entry: \"%s\".\n", path_to_ref);
         ret = false;
         goto end;
      }
   }

   /* Load the config from the shader chain from the first reference into the shader */
   video_shader_load_root_config_into_shader(root_conf, shader, values,
         files);

   /* Set Path for originally loaded preset because it is different than the root preset path */
   strlcpy(shader->loaded_preset_path, path, sizeof(shader->loaded_preset_path));

#ifdef DEBUG
   RARCH_DBG("[Shaders] Start applying simple preset overrides...\n");
#endif

   watch = watch && config_get_ptr()->bools.video_shader_watch_files;
   video_shader_apply_references(conf, shader,
         watch ? &watch_chain : chain, 0, path_to_ref, values);
   if (watch)
      video_shader_watch_preset_files(shader, path, &watch_chain);

#ifdef DEBUG
   RARCH_DBG("[Shaders] End apply overrides.\n");
#endif

end:
   /* one that names none has nothing for a driver to build */
   if (ret && !shader->passes)
   {
      RARCH_ERR("[Shaders] Preset has no shader passes: \"%s\".\n", path);
      ret = false;
   }
   free(watch_chain.data);
   config_file_free(conf);
   config_file_free(root_conf);
   free(path_to_ref);

   if (ret && !chain)
      video_shader_simulated_resolution(shader);
   return ret;
}

struct video_shader_read
{
   struct video_shader *shader;
   struct video_shader_watch_chain chain;
   struct video_shader_wildcards values;
   struct glslang_last_pass *last_pass;
   void *files;
   bool ok;
   char path[PATH_MAX_LENGTH];
};

void video_shader_read_free(video_shader_read_t *read)
{
   if (!read)
      return;
   free(read->chain.data);
   free(read->shader);
   free(read->last_pass);
   video_shader_files_free(read->files);
   free(read);
}

video_shader_read_t *video_shader_read_new(const char *path)
{
   unsigned i;
   bool is_preset            = false;
   video_shader_read_t *read = NULL;
   /* a lone shader has nothing to parse */
   video_shader_get_type_from_ext(path_get_extension(path), &is_preset);
   if (     !is_preset
         || !(read = (video_shader_read_t*)calloc(1, sizeof(*read))))
      return NULL;
   if (!(read->shader = (struct video_shader*)calloc(1,
               sizeof(*read->shader))))
   {
      free(read);
      return NULL;
   }
   strlcpy(read->path, path, sizeof(read->path));
   for (i = 0; i < ARRAY_SIZE(read->values.text); i++)
      video_shader_wildcard_text((int)i, path, read->values.text[i],
            sizeof(read->values.text[i]));
   return read;
}

void video_shader_read_run(video_shader_read_t *read)
{
#ifdef SHADER_LAST_PASS
   read->files = glslang_include_cache_new();
#endif
   read->ok    = video_shader_load_preset_internal(read->path, read->shader,
         false, &read->values, &read->chain, read->files);
#ifdef SHADER_LAST_PASS
   /* from the last pass's source, which is read for it */
   if (     read->ok && read->shader->passes
         && video_shader_source_ident_is_slang(read->shader->pass[
            read->shader->passes - 1].source.path)
         && (read->last_pass = (struct glslang_last_pass*)malloc(
               sizeof(*read->last_pass))))
      glslang_last_pass_init(read->shader, read->files, read->last_pass);
#endif
}

struct video_shader *video_shader_read_adopt(video_shader_read_t *read,
      bool watch,
      struct glslang_last_pass **last_pass, void **files)
{
   struct video_shader *shader = read->ok ? read->shader : NULL;
   *last_pass                  = read->ok ? read->last_pass : NULL;
   *files                      = read->ok ? read->files : NULL;
   if (shader)
   {
      read->shader    = NULL;
      read->last_pass = NULL;
      read->files     = NULL;
      video_shader_simulated_resolution(shader);
      if (watch && config_get_ptr()->bools.video_shader_watch_files)
         video_shader_watch_preset_files(shader, read->path, &read->chain);
   }
   video_shader_read_free(read);
   return shader;
}

struct video_shader *video_shader_deferred_preset(shader_load_deferred_t *d)
{
   struct video_shader *shader = d->parsed;
   d->parsed                   = NULL;
#ifdef SHADER_LAST_PASS
   if (!shader && !d->include_cache)
      d->include_cache         = glslang_include_cache_new();
#endif
   if (     !shader
         && (shader = (struct video_shader*)calloc(1, sizeof(*shader)))
         && !video_shader_load_preset_internal(d->preset_path, shader, true,
            NULL, NULL, d->include_cache))
   {
      free(shader);
      shader = NULL;
   }
   return shader;
}

bool video_shader_load_preset_into_shader(const char *path,
      struct video_shader *shader)
{
   return video_shader_load_preset_internal(path, shader, true, NULL, NULL,
         NULL);
}

bool video_shader_load_preset_unwatched(const char *path,
      struct video_shader *shader)
{
   return video_shader_load_preset_internal(path, shader, false, NULL, NULL,
         NULL);
}

const char *video_shader_type_to_str(enum rarch_shader_type type)
{
   switch (type)
   {
      case RARCH_SHADER_CG:
         return "Cg";
      case RARCH_SHADER_HLSL:
         return "HLSL";
      case RARCH_SHADER_GLSL:
         return "GLSL";
      case RARCH_SHADER_SLANG:
         return "Slang";
      case RARCH_SHADER_METAL:
         return "Metal";
      case RARCH_SHADER_NONE:
         return "none";
      default:
         break;
   }

   return "???";
}

enum display_flags video_shader_type_to_flag(enum rarch_shader_type type)
{
   switch (type)
   {
      case RARCH_SHADER_SLANG:
         return GFX_CTX_FLAGS_SHADERS_SLANG;
      case RARCH_SHADER_GLSL:
         return GFX_CTX_FLAGS_SHADERS_GLSL;
      case RARCH_SHADER_CG:
         return GFX_CTX_FLAGS_SHADERS_CG;
      case RARCH_SHADER_HLSL:
         return GFX_CTX_FLAGS_SHADERS_HLSL;
      case RARCH_SHADER_NONE:
      default:
         break;
   }
   return GFX_CTX_FLAGS_NONE;
}


const char *video_shader_get_preset_extension(enum rarch_shader_type type)
{
   switch (type)
   {
      case RARCH_SHADER_GLSL:
         return ".glslp";
      case RARCH_SHADER_SLANG:
         return ".slangp";
      case RARCH_SHADER_HLSL:
      case RARCH_SHADER_CG:
         return ".cgp";
      default:
         break;
   }

   return NULL;
}

enum rarch_shader_type video_shader_get_type_from_ext(
      const char *ext, bool *is_preset)
{
   if (!ext || !*ext)
      return RARCH_SHADER_NONE;

   if ((ext[0] != '\0') && (ext[0] == '.') && (ext[1] != '\0'))
      ext++;

   if (is_preset)
      *is_preset =
            string_is_equal_case_insensitive(ext, "cgp")
         || string_is_equal_case_insensitive(ext, "glslp")
         || string_is_equal_case_insensitive(ext, "slangp");

   if (     string_is_equal_case_insensitive(ext, "cgp")
         || string_is_equal_case_insensitive(ext, "cg")
      )
      return RARCH_SHADER_CG;
   if (     string_is_equal_case_insensitive(ext, "glslp")
         || string_is_equal_case_insensitive(ext, "glsl")
      )
      return RARCH_SHADER_GLSL;
   if (     string_is_equal_case_insensitive(ext, "slangp")
         || string_is_equal_case_insensitive(ext, "slang")
      )
      return RARCH_SHADER_SLANG;
   return RARCH_SHADER_NONE;
}

bool video_shader_check_for_changes(void)
{
   if (!file_change_data)
      return false;

   return file_watch_poll(file_change_data);
}

struct video_shader_path_index
{
   char *text;
   size_t count;
   char *paths[1];
};

struct video_shader_paths
{
   char *text;
   struct retro_array_size bytes;
   size_t count;
   /* Presets keep full paths across hotkey presses. Pack navigation
    * keeps only subdirectory basenames until the walk returns. */
   const char *dir;
   size_t dir_len;
   bool add_slash;
};

static bool video_shader_path_emit(void *ctx, const char *name, int type)
{
   struct video_shader_paths *list = (struct video_shader_paths*)ctx;
   char *path;
   size_t len, prefix;
   if (!list->dir && type != RARCH_DIRECTORY)
      return true;
   len = strlen(name);
   prefix = list->dir_len + list->add_slash;
   if (len >= PATH_MAX_LENGTH - prefix)
      return true;
   if (prefix + len + 1 > SIZE_MAX - list->bytes.count ||
         !RETRO_ARRAY_RESERVE(char, list->text, list->bytes,
            list->bytes.count + prefix + len + 1))
      return false;
   path = list->text + list->bytes.count;
   list->bytes.count += prefix + len + 1;
   if (list->dir_len)
      memcpy(path, list->dir, list->dir_len);
   if (list->add_slash)
      path[list->dir_len] = '/';
   memcpy(path + prefix, name, len + 1);
   list->count++;
   return true;
}

static int video_shader_path_compare(const void *a, const void *b)
{
   return dir_list_compare_paths(*(char *const*)a, *(char *const*)b, false);
}

static void video_shader_paths_free(struct video_shader_path_index *index)
{
   if (index)
   {
      free(index->text);
      free(index);
   }
}

static struct video_shader_path_index *video_shader_paths_read(
      const char *dir, const char *exts, bool hidden)
{
   struct video_shader_paths list = {0};
   struct video_shader_path_index *index;
   char *path;
   size_t i;
   dir_list_iter_t *iter;
   int result;
   if (!dir)
      return NULL;
   if (exts)
   {
      list.dir = dir;
      list.dir_len = strlen(dir);
      if (list.dir_len >= PATH_MAX_LENGTH)
         return NULL;
      list.add_slash = list.dir_len && dir[list.dir_len - 1] != '/'
            && dir[list.dir_len - 1] != '\\';
   }
   iter = dir_list_iter_new_sink(dir, exts, !exts, hidden, false,
         video_shader_path_emit, &list);
   if (!iter)
      return NULL;
   result = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   if (result < 0 || !list.count ||
         list.count - 1 > (SIZE_MAX - sizeof(*index)) / sizeof(*index->paths) ||
         !(index = (struct video_shader_path_index*)malloc(sizeof(*index) +
               (list.count - 1) * sizeof(*index->paths))))
   {
      free(list.text);
      return NULL;
   }
   index->text = path = list.text;
   index->count = list.count;
   for (i = 0; i < list.count; i++)
   {
      index->paths[i] = path;
      path += strlen(path) + 1;
   }
   if (list.count > 1)
      qsort(index->paths, list.count, sizeof(*index->paths),
            video_shader_path_compare);
   return index;
}

static const char *video_shader_preset_extensions(void)
{
   static const char *const extensions[] = {
      "", "cgp", "glslp", "cgp|glslp", "slangp", "cgp|slangp",
      "glslp|slangp", "cgp|glslp|slangp"
   };
   gfx_ctx_flags_t flags = {0};
   unsigned mask = 0;
   video_context_driver_get_flags(&flags);
   if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_CG))
      mask |= 1;
   if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL))
      mask |= 2;
   if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG))
      mask |= 4;
   return extensions[mask];
}

void video_shader_dir_free_shader(
      struct rarch_dir_shader_list *dir_list,
      bool shader_remember_last_dir)
{
   if (dir_list->shader_list)
   {
      video_shader_paths_free(dir_list->shader_list);
      dir_list->shader_list = NULL;
   }

   if (dir_list->directory)
   {
      free(dir_list->directory);
      dir_list->directory = NULL;
   }

   if (dir_list->failed_apply_loaded_path)
   {
      free(dir_list->failed_apply_loaded_path);
      dir_list->failed_apply_loaded_path = NULL;
   }

   dir_list->selection                = 0;
   dir_list->shader_loaded            = false;
   dir_list->remember_last_preset_dir = shader_remember_last_dir;
}

static bool video_shader_dir_init_shader_internal(
      bool shader_remember_last_dir,
      struct rarch_dir_shader_list *dir_list,
      const char *shader_dir,
      const char *shader_file_name,
      bool show_hidden_files)
{
   size_t i;
   struct video_shader_path_index *new_list = video_shader_paths_read(shader_dir,
         video_shader_preset_extensions(), show_hidden_files);
   bool search_file_name              = shader_remember_last_dir
         && shader_file_name && *shader_file_name;

   if (!new_list)
      return false;

   if (!(dir_list->directory = strdup(shader_dir)))
   {
      video_shader_paths_free(new_list);
      return false;
   }
   dir_list->shader_list              = new_list;
   dir_list->selection                = 0;
   dir_list->shader_loaded            = false;
   dir_list->failed_apply_loaded_path = NULL;
   dir_list->remember_last_preset_dir = shader_remember_last_dir;

   if (search_file_name)
   {
      for (i = 0; i < new_list->count; i++)
      {
         const char *file_name = NULL;
         const char *file_path = new_list->paths[i];

         if (!file_path || !*file_path)
            continue;

         /* If a shader file name has been provided,
          * search the list for a match and set 'selection'
          * index if found */
         file_name = path_basename(file_path);

         if (    (file_name && *file_name)
               && string_is_equal(file_name, shader_file_name))
         {
            RARCH_LOG("[Shaders] %s \"%s\".\n",
                  msg_hash_to_str(MSG_FOUND_SHADER),
                  file_path);

            dir_list->selection = i;
            break;
         }
      }
   }

   return true;
}

static void video_shader_dir_init_shader(
      void *menu_driver_data_,
      const char *directory_video_shader,
      const char *directory_menu_config,
      bool show_hidden_files,
      bool shader_remember_last_dir,
      bool video_shader_remember_last_dir,
      struct rarch_dir_shader_list *dir_list)
{
   const char *last_shader_preset_dir             = NULL;
   const char *last_shader_preset_file_name       = NULL;
   video_driver_state_t *video_st                 = video_state_get_ptr();
   enum rarch_shader_type last_shader_preset_type = RARCH_SHADER_NONE;
#if defined(HAVE_MENU)
   menu_handle_t *menu                            = (menu_handle_t*)menu_driver_data_;
   if (menu)
      last_shader_preset_type                     = menu->last_shader_selection.preset_type;
   menu_driver_get_last_shader_preset_path(
         &last_shader_preset_dir, &last_shader_preset_file_name);
#endif

   /* Always free existing shader list */
   video_shader_dir_free_shader(dir_list,
         video_shader_remember_last_dir);

   /* Try directory of last selected shader preset */
   if (    shader_remember_last_dir
       && (last_shader_preset_type != RARCH_SHADER_NONE)
       && (last_shader_preset_dir && *last_shader_preset_dir)
       && video_shader_dir_init_shader_internal(
          video_shader_remember_last_dir,
          dir_list,
          last_shader_preset_dir,
          last_shader_preset_file_name,
          show_hidden_files))
      return;

   /* Try directory of shader given as command line parameter */
   if (*video_st->cli_shader_path)
   {
      char cli_path[DIR_MAX_LENGTH];
      fill_pathname_basedir(cli_path, video_st->cli_shader_path, sizeof(cli_path));
      if (video_shader_dir_init_shader_internal(
               video_shader_remember_last_dir,
               dir_list,
               cli_path, NULL, show_hidden_files))
         return;
   }

   /* Try video shaders directory */
   if (  (directory_video_shader && *directory_video_shader)
       && video_shader_dir_init_shader_internal(
            video_shader_remember_last_dir,
            dir_list,
            directory_video_shader, NULL, show_hidden_files))
      return;

   /* Try config directory */
   if (  (directory_menu_config && *directory_menu_config)
       && video_shader_dir_init_shader_internal(
            video_shader_remember_last_dir,
            dir_list,
            directory_menu_config, NULL, show_hidden_files))
      return;

   /* Try 'top level' directory containing main
    * RetroArch config file */
   if (!path_is_empty(RARCH_PATH_CONFIG))
   {
      char *rarch_config_directory = strdup(path_get(RARCH_PATH_CONFIG));
      path_basedir(rarch_config_directory);

      if (rarch_config_directory && *rarch_config_directory)
         video_shader_dir_init_shader_internal(
               video_shader_remember_last_dir,
               dir_list,
               rarch_config_directory, NULL, show_hidden_files);

      free(rarch_config_directory);
   }
}

static size_t video_shader_load_auto_shader_preset(
      const char *video_shader_directory,
      const char *menu_config_directory,
      const char *core_name,
      char *s, size_t len);

static bool video_shader_dir_has_preset(const char *dir,
      bool show_hidden_files);

/* RetroArch's own retroarch.* preset, which the menu writes on apply */
static bool video_shader_is_retroarch_preset(const char *file_name)
{
   return !strncmp(file_name, "retroarch", STRLEN_CONST("retroarch"))
       && file_name[STRLEN_CONST("retroarch")] == '.';
}

/* Whether @path is the @root directory, or with @entry a file directly
 * inside it. Paths arrive in either slash style, so any two slashes
 * match, and a trailing slash on a directory is ignored. */
static bool video_shader_dir_in_root(const char *path, const char *root,
      bool entry)
{
   size_t i;
   size_t _len = strlen(root);

   if (_len > 0 && PATH_CHAR_IS_SLASH(root[_len - 1]))
      _len--;

   if (!path || _len == 0)
      return false;

   for (i = 0; i < _len; i++)
      if (   path[i] != root[i]
          && !(PATH_CHAR_IS_SLASH(path[i]) && PATH_CHAR_IS_SLASH(root[i])))
         return false;

   if (entry)
      return    PATH_CHAR_IS_SLASH(path[_len])
             && path_basename_nocompression(path) == path + _len + 1
             && path[_len + 1];

   return    !path[_len]
          || (PATH_CHAR_IS_SLASH(path[_len]) && !path[_len + 1]);
}

/* Replaces the preset path in @s with the one its #reference names */
static bool video_shader_dir_follow_reference(char *s, size_t len)
{
   config_file_t *conf = config_file_new_from_path_to_string(s);
   bool resolved       = false;

   if (conf)
   {
      if (conf->references)
      {
         fill_pathname_expanded_and_absolute(s, len,
               conf->path, config_file_next_reference(conf, NULL));
         video_shader_replace_wildcards(s, len, conf->path, NULL);
         resolved = true;
      }
      config_file_free(conf);
   }

   return resolved;
}

/* Replaces the preset path in @s with the one its #reference chain
 * ends at, where the shader being rendered is defined */
static bool video_shader_dir_follow_references(char *s, size_t len)
{
   config_file_t *conf = video_shader_get_root_preset_config(s, NULL);
   bool resolved       = false;

   if (conf)
   {
      if (!string_is_equal(conf->path, s))
      {
         strlcpy(s, conf->path, len);
         resolved = true;
      }
      config_file_free(conf);
   }

   return resolved;
}

/* The preset the next/prev hotkeys step from: the loaded preset,
 * or what the 'retroarch' or auto-preset wrapper around it references */
static bool video_shader_dir_get_anchor(settings_t *settings,
      bool cycle_root, char *s, size_t len)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const char *preset_path     = runloop_st->runtime_shader_preset_path;
   const char *core_name       = runloop_st->system.info.library_name;
   const char *shader_dir      = settings->paths.directory_video_shader;
   bool wrapper                = false;

   if (!*preset_path)
      return false;

   /* Cycling the root, the retroarch.* preset there is one of the
    * presets cycled, not a pointer back to another of them */
   wrapper =  video_shader_is_retroarch_preset(
            path_basename_nocompression(preset_path))
         && (   !cycle_root
             || !video_shader_dir_in_root(preset_path, shader_dir, true));

   /* @s doubles as the scratch the auto preset path is built in:
    * it is overwritten either way before this returns, and
    * @preset_path points at the runloop's own copy. */
   if (   wrapper
       || (   core_name
           && *core_name
           && video_shader_load_auto_shader_preset(
                shader_dir,
                settings->paths.directory_menu_config,
                core_name, s, len)
           && string_is_equal(s, preset_path)))
   {
      strlcpy(s, preset_path, len);

      /* Cycling the root stops at the preset the wrapper names: it
       * is one of the presets cycled, not a step on the way */
      if (cycle_root)
         return video_shader_dir_follow_reference(s, len);

      if (!video_shader_dir_follow_references(s, len))
      {
         /* Nothing to follow: the wrapper is a full preset. Its own
          * folder only anchors if it holds presets other than
          * retroarch.*, which the menu writes into the Video Shaders
          * directory (or, failing that, the menu config or config
          * directory) - a folder holding only that has nothing to
          * cycle */
         char wrapper_dir[DIR_MAX_LENGTH];
         fill_pathname_basedir(wrapper_dir, s, sizeof(wrapper_dir));
         return video_shader_dir_has_preset(wrapper_dir,
               settings->bools.show_hidden_files);
      }

      return true;
   }

   /* A preset loaded as itself anchors where it sits, whatever it
    * references: presets saved from the menu are simple presets, and
    * following them would cycle their sources instead of the folder
    * they were saved into. */
   strlcpy(s, preset_path, len);

   return true;
}

static bool video_shader_dir_select_file(
      struct rarch_dir_shader_list *dir_list,
      const char *file_name)
{
   size_t i;

   for (i = 0; i < dir_list->shader_list->count; i++)
   {
      const char *file_path = dir_list->shader_list->paths[i];

      if (   file_path
          && string_is_equal(path_basename_nocompression(file_path),
               file_name))
      {
         dir_list->selection = i;
         return true;
      }
   }

   dir_list->selection = 0;
   return false;
}

static bool video_shader_dir_in_pack(const char *dir)
{
   const char *s = dir;

   while (*s)
   {
      size_t _len = 0;

      while (s[_len] && !PATH_CHAR_IS_SLASH(s[_len]))
         _len++;

      if (   (_len == STRLEN_CONST("shaders_slang")
               && !strncmp(s, "shaders_slang", _len))
          || (_len == STRLEN_CONST("shaders_glsl")
               && !strncmp(s, "shaders_glsl", _len))
          || (_len == STRLEN_CONST("shaders_cg")
               && !strncmp(s, "shaders_cg", _len)))
         return true;

      s += _len;
      if (*s)
         s++;
   }

   return false;
}

/* Whether @dir holds at least one preset the context can load, other
 * than RetroArch's own, as a stop-at-first-hit walk of its entries:
 * no list, no sort, no copies. The sibling and descent walks ask this
 * before paying for a full listing of a folder, so the folders they
 * pass over cost a readdir. */
static bool video_shader_dir_has_preset(const char *dir,
      bool show_hidden_files)
{
   gfx_ctx_flags_t flags;
   struct RDIR *rdir = NULL;
   bool ret          = false;

   flags.flags       = 0;
   video_context_driver_get_flags(&flags);

   if (!(rdir = retro_opendir_include_hidden(dir, show_hidden_files)))
      return false;

   while (!ret && retro_readdir(rdir))
   {
      const char *name = retro_dirent_get_name(rdir);
      enum rarch_shader_type type;
      bool is_preset   = false;

      if (!name || !*name)
         continue;
      if (name[0] == '.' && !show_hidden_files)
         continue;
      if (video_shader_is_retroarch_preset(name))
         continue;

      type = video_shader_get_type_from_ext(
            path_get_extension(name), &is_preset);
      if (!is_preset || retro_dirent_is_dir(rdir, NULL))
         continue;

      ret  = BIT32_GET(flags.flags,
            video_shader_type_to_flag(type)) != 0;
   }

   retro_closedir(rdir);
   return ret;
}

static bool video_shader_dir_init_sibling(
      struct rarch_dir_shader_list *dir_list,
      const char *anchor_path,
      const char *shader_dir,
      bool show_hidden_files,
      bool next)
{
   size_t i;
   char parent_dir[DIR_MAX_LENGTH];
   char current_name[NAME_MAX_LENGTH];
   struct rarch_dir_shader_list sibling;
   struct video_shader_path_index *dirs;
   size_t prefix;
   size_t current           = 0;
   bool found               = false;
   bool ret                 = false;

   if (!fill_pathname_parent_dir_name(current_name, anchor_path,
            sizeof(current_name)))
      return false;

   fill_pathname_basedir(parent_dir, anchor_path, sizeof(parent_dir));
   if (!fill_pathname_parent_dir(parent_dir, parent_dir, sizeof(parent_dir)))
      return false;

   /* Stay inside the shader directory or an installed shader pack */
   pathname_conform_slashes_to_os(parent_dir);
   if (!video_shader_dir_in_pack(parent_dir))
   {
      char shader_root[DIR_MAX_LENGTH];

      if (!shader_dir || !*shader_dir)
         return false;
      strlcpy(shader_root, shader_dir, sizeof(shader_root));
      fill_pathname_slash(shader_root, sizeof(shader_root));
      pathname_conform_slashes_to_os(shader_root);
      if (!string_starts_with(parent_dir, shader_root))
         return false;
   }

   prefix = fill_pathname_slash(parent_dir, sizeof(parent_dir));
   if (!(dirs = video_shader_paths_read(parent_dir, NULL, show_hidden_files)))
      return false;

   for (i = 0; i < dirs->count; i++)
   {
      if (string_is_equal(dirs->paths[i], current_name))
      {
         current = i;
         found   = true;
         break;
      }
   }

   for (i = 1; found && i < dirs->count; i++)
   {
      size_t j = next
            ? (current + i) % dirs->count
            : (current + dirs->count - i) % dirs->count;

      if (strlcpy(parent_dir + prefix, dirs->paths[j], sizeof(parent_dir) - prefix)
            >= sizeof(parent_dir) - prefix)
         continue;
      fill_pathname_slash(parent_dir, sizeof(parent_dir));

      if (!video_shader_dir_has_preset(parent_dir, show_hidden_files))
         continue;

      if (video_shader_dir_init_shader_internal(
               dir_list->remember_last_preset_dir, &sibling,
               parent_dir, NULL, show_hidden_files))
      {
         video_shader_dir_free_shader(dir_list,
               dir_list->remember_last_preset_dir);
         *dir_list           = sibling;
         dir_list->selection = next ? 0 : dir_list->shader_list->count - 1;
         ret                 = true;
         break;
      }
   }

   video_shader_paths_free(dirs);
   return ret;
}

/* shaders/<pack>/<category>/ is as deep as a shader pack puts its
 * presets below the Video Shaders directory */
#define VIDEO_SHADER_DIR_DESCEND_MAX 3

/* With no preset loaded there is no anchor, and the Video Shaders
 * root itself holds no presets under the pack layout. Take the
 * first folder below it that does, in listing order, so the hotkey
 * has somewhere to start from. */
static bool video_shader_dir_init_descend(
      struct rarch_dir_shader_list *dir_list,
      char *dir, size_t capacity,
      bool remember_last_dir,
      bool show_hidden_files,
      unsigned depth)
{
   size_t i;
   struct video_shader_path_index *subdirs;
   size_t prefix;
   bool ret                    = false;

   prefix = fill_pathname_slash(dir, capacity);

   if (   video_shader_dir_has_preset(dir, show_hidden_files)
       && video_shader_dir_init_shader_internal(remember_last_dir,
            dir_list, dir, NULL, show_hidden_files))
      return true;

   if (depth == 0)
      return false;

   if (!(subdirs = video_shader_paths_read(dir, NULL, show_hidden_files)))
      return false;

   for (i = 0; i < subdirs->count; i++)
   {
      if (strlcpy(dir + prefix, subdirs->paths[i], capacity - prefix) >= capacity - prefix)
         continue;
      if (video_shader_dir_init_descend(dir_list,
               dir, capacity, remember_last_dir,
               show_hidden_files, depth - 1))
      {
         ret = true;
         break;
      }
   }

   video_shader_paths_free(subdirs);
   return ret;
}

/* Points the list at the folder the hotkey steps within, and @s at
 * the preset inside it the step starts from. With @root set, only a
 * preset directly inside @root anchors. Keeps the directory scratch
 * off the caller's frame, which also carries @s. */
static bool video_shader_dir_anchor(settings_t *settings,
      struct rarch_dir_shader_list *dir_list,
      bool video_shader_remember_last_dir,
      const char *root,
      char *s, size_t len)
{
   char anchor_dir[DIR_MAX_LENGTH];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   bool anchored               = false;

   /* Already stepping through this list: the loaded preset is the one
    * it last applied, or the one a failed apply left behind. Keep
    * stepping from the list rather than anchoring on it again, which
    * a selection that is itself a simple preset would follow out of
    * the folder and back to the entry it points at. */
   if (   dir_list->shader_list
       && (dir_list->remember_last_preset_dir
             == video_shader_remember_last_dir)
       && (   !root
           || video_shader_dir_in_root(dir_list->directory, root, false))
       && (dir_list->selection < dir_list->shader_list->count)
       && dir_list->shader_list->paths[dir_list->selection]
       && string_is_equal(
            dir_list->failed_apply_loaded_path
               ? dir_list->failed_apply_loaded_path
               : dir_list->shader_list->paths[dir_list->selection],
            runloop_st->runtime_shader_preset_path))
   {
      strlcpy(s, dir_list->shader_list->paths[dir_list->selection],
            len);
      return true;
   }

   if (!video_shader_dir_get_anchor(settings, root != NULL, s, len))
      return false;

   fill_pathname_basedir(anchor_dir, s, sizeof(anchor_dir));

   if (root && !video_shader_dir_in_root(anchor_dir, root, false))
      return false;

   if (   dir_list->shader_list
       && string_is_equal(dir_list->directory, anchor_dir))
   {
      /* Adopted under the setting in force, so the presses after this
       * one step through the list rather than anchoring again */
      dir_list->remember_last_preset_dir = video_shader_remember_last_dir;
      anchored                           = true;
   }
   else
   {
      video_shader_dir_free_shader(dir_list,
            video_shader_remember_last_dir);
      anchored = video_shader_dir_init_shader_internal(
            video_shader_remember_last_dir, dir_list,
            anchor_dir, NULL, settings->bools.show_hidden_files);
   }

   if (anchored)
      dir_list->shader_loaded = video_shader_dir_select_file(
            dir_list, path_basename_nocompression(s));

   return anchored;
}

void video_shader_dir_check_shader(
      void *menu_driver_data_,
      settings_t *settings,
      struct rarch_dir_shader_list *dir_list,
      bool pressed_next,
      bool pressed_prev)
{
   char anchor_path[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st                    = runloop_state_get_ptr();
   bool video_shader_remember_last_dir            = settings->bools.video_shader_remember_last_dir;
   const char *last_shader_preset_dir             = NULL;
   const char *last_shader_preset_file_name       = NULL;
   const char *set_shader_path                    = NULL;
   bool dir_list_initialised                      = false;
   bool anchored                                  = false;
   bool cycle_root                                = false;
   enum rarch_shader_type last_shader_preset_type = RARCH_SHADER_NONE;
#if defined(HAVE_MENU)
   void *menu_ptr                                 = menu_driver_data_;
   menu_handle_t *menu                            = (menu_handle_t*)menu_ptr;
   if (menu)
      last_shader_preset_type                     = menu->last_shader_selection.preset_type;
   menu_driver_get_last_shader_preset_path(
         &last_shader_preset_dir, &last_shader_preset_file_name);
#else
   void *menu_ptr                                 = NULL;
#endif

   /* With the setting off, cycle the presets in the Video Shaders
    * root, from the loaded preset when it is one of them */
   if (   !video_shader_remember_last_dir
       && *settings->paths.directory_video_shader
       && video_shader_dir_has_preset(
            settings->paths.directory_video_shader,
            settings->bools.show_hidden_files))
   {
      cycle_root = true;

      if (   !video_shader_dir_anchor(settings, dir_list,
               video_shader_remember_last_dir,
               settings->paths.directory_video_shader,
               anchor_path, sizeof(anchor_path))
          && (   !dir_list->shader_list
              || !video_shader_dir_in_root(dir_list->directory,
                    settings->paths.directory_video_shader, false)))
      {
         video_shader_dir_free_shader(dir_list,
               video_shader_remember_last_dir);
         video_shader_dir_init_shader_internal(
               video_shader_remember_last_dir, dir_list,
               settings->paths.directory_video_shader, NULL,
               settings->bools.show_hidden_files);
      }
   }
   else
      anchored = video_shader_dir_anchor(settings, dir_list,
            video_shader_remember_last_dir, NULL,
            anchor_path, sizeof(anchor_path));

   /* Check whether shader list needs to be (re)initialised */
   if (   !anchored
       && !cycle_root
       && (   !dir_list->shader_list
           || (dir_list->remember_last_preset_dir != video_shader_remember_last_dir)
           || (video_shader_remember_last_dir
           && (last_shader_preset_type != RARCH_SHADER_NONE)
           && !string_is_equal(dir_list->directory, last_shader_preset_dir))))
   {
      const char *directory_video_shader          = settings->paths.directory_video_shader;
      const char *directory_menu_config           = settings->paths.directory_menu_config;
      bool show_hidden_files                      = settings->bools.show_hidden_files;
      bool shader_remember_last_dir               = settings->bools.video_shader_remember_last_dir;
      bool video_shader_remember_last_dir         = settings->bools.video_shader_remember_last_dir;
      video_shader_dir_init_shader(menu_ptr,
            directory_video_shader,
            directory_menu_config,
            show_hidden_files,
            shader_remember_last_dir,
            video_shader_remember_last_dir,
            dir_list);
      dir_list_initialised = true;
   }

   /* Neither the anchor nor the configured roots turned up a
    * preset: go looking for one below the Video Shaders directory */
   if (!anchored && !dir_list->shader_list && *settings->paths.directory_video_shader
         && strlcpy(anchor_path, settings->paths.directory_video_shader,
               sizeof(anchor_path)) < sizeof(anchor_path))
      video_shader_dir_init_descend(dir_list, anchor_path, sizeof(anchor_path),
            video_shader_remember_last_dir,
            settings->bools.show_hidden_files,
            VIDEO_SHADER_DIR_DESCEND_MAX);

   if (!dir_list->shader_list)
      return;

   /* Check whether a 'last used' shader file
    * name is provided
    * > Note: We can end up calling
    *   string_is_equal(dir_list->directory, last_shader_preset_dir)
    *   twice. This is wasteful, but we cannot safely cache
    *   the first result since video_shader_dir_init_shader() is called
    *   in-between the two invocations... */
   if (   !anchored
       && video_shader_remember_last_dir
       && (last_shader_preset_type != RARCH_SHADER_NONE)
       && string_is_equal(dir_list->directory, last_shader_preset_dir)
       && (last_shader_preset_file_name && *last_shader_preset_file_name))
   {
      /* Ensure that we start with a dir_list selection
       * index matching the last used shader */
      if (!dir_list_initialised)
      {
         const char *current_file_path = NULL;
         const char *current_file_name = NULL;

         if (dir_list->selection < dir_list->shader_list->count)
            current_file_path = dir_list->shader_list->paths[dir_list->selection];

         if (current_file_path && *current_file_path)
            current_file_name = path_basename(current_file_path);

         if (   (current_file_name && *current_file_name)
             && !string_is_equal(current_file_name, last_shader_preset_file_name))
         {
            size_t i;
            for (i = 0; i < dir_list->shader_list->count; i++)
            {
               const char *file_path = dir_list->shader_list->paths[i];
               const char *file_name = NULL;

               if (!file_path || !*file_path)
                  continue;

               file_name = path_basename(file_path);

               if (!file_name || !*file_name)
                  continue;

               if (string_is_equal(file_name, last_shader_preset_file_name))
               {
                  dir_list->selection = i;
                  break;
               }
            }
         }
      }

#ifdef HAVE_MENU
      /* Check whether the shader referenced by the
       * current selection index is already loaded */
      if (!dir_list->shader_loaded)
      {
         struct video_shader *shader = menu_shader_get();

         if (shader && *shader->loaded_preset_path)
         {
            char last_shader_path[DIR_MAX_LENGTH];
            fill_pathname_join(last_shader_path,
                  last_shader_preset_dir, last_shader_preset_file_name,
                  sizeof(last_shader_path));

            if (string_is_equal(last_shader_path, shader->loaded_preset_path))
               dir_list->shader_loaded = true;
         }
      }
#endif
   }

   /* Select next shader in list */
   if (pressed_next)
   {
      /* Only increment selection if a shader
       * from this list has already been loaded
       * (otherwise first entry in the list may
       * be skipped) */
      if (dir_list->shader_loaded)
      {
         if (dir_list->selection < dir_list->shader_list->count - 1)
            dir_list->selection++;
         else if (  !anchored
                 || !video_shader_dir_init_sibling(dir_list, anchor_path,
                       settings->paths.directory_video_shader,
                       settings->bools.show_hidden_files, true))
            dir_list->selection = 0;
      }
   }
   /* Select previous shader in list */
   else if (pressed_prev)
   {
      /* Leaving the folder takes a loaded entry to step back from,
       * the same as next: with none loaded, prev wraps to this
       * folder's last entry where next applies its first */
      if (dir_list->selection > 0)
         dir_list->selection--;
      else if (  !anchored
              || !dir_list->shader_loaded
              || !video_shader_dir_init_sibling(dir_list, anchor_path,
                    settings->paths.directory_video_shader,
                    settings->bools.show_hidden_files, false))
         dir_list->selection = dir_list->shader_list->count - 1;
   }
   else
      return;

   set_shader_path = dir_list->shader_list->paths[dir_list->selection];
#if defined(HAVE_MENU)
   menu_driver_set_last_shader_preset_path(set_shader_path);
#endif
   if (dir_list->failed_apply_loaded_path)
   {
      free(dir_list->failed_apply_loaded_path);
      dir_list->failed_apply_loaded_path = NULL;
   }
   if (   !command_set_shader(NULL, set_shader_path)
       && *runloop_st->runtime_shader_preset_path)
      dir_list->failed_apply_loaded_path = strdup(
            runloop_st->runtime_shader_preset_path);
   dir_list->shader_loaded = true;
}

static bool video_shader_load_shader_preset_internal(
      char *s,
      size_t len,
      const char *shader_directory,
      const char *core_name,
      const char *special_name)
{
   int i;
   gfx_ctx_flags_t flags;
   static enum rarch_shader_type types[] =
   {
      /* Shader preset priority, highest to lowest
       * only important for video drivers with multiple shader backends */
      RARCH_SHADER_SLANG, RARCH_SHADER_GLSL, RARCH_SHADER_CG, RARCH_SHADER_HLSL
   };

   flags.flags     = 0;
   video_context_driver_get_flags(&flags);

   for (i = 0; i < (int)ARRAY_SIZE(types); i++)
   {
      if (!BIT32_GET(flags.flags, video_shader_type_to_flag(types[i])))
            continue;

      /* Concatenate strings into full paths */
      if (core_name && *core_name)
         fill_pathname_join_special_ext(s,
               shader_directory, core_name,
               special_name,
               video_shader_get_preset_extension(types[i]),
               len);
      else
      {
         size_t _len;
         if (!special_name || !*special_name)
            break;

         _len = fill_pathname_join(s, shader_directory, special_name, len);
         strlcpy(s + _len, video_shader_get_preset_extension(types[i]), len - _len);
      }

      if (path_is_valid(s))
         return true;
      if (path_is_unanswered(s))
         config_missed_add(CONFIG_MISSED_PRESETS, s);
   }

   return false;
}

/**
 * video_shader_load_auto_shader_preset:
 *
 * Tries to load a supported core-, game-, folder-specific or global
 * shader preset from its respective location:
 *
 * global:          $CONFIG_DIR/global.$PRESET_EXT
 * core-specific:   $CONFIG_DIR/$CORE_NAME/$CORE_NAME.$PRESET_EXT
 * folder-specific: $CONFIG_DIR/$CORE_NAME/$FOLDER_NAME.$PRESET_EXT
 * game-specific:   $CONFIG_DIR/$CORE_NAME/$GAME_NAME.$PRESET_EXT
 *
 * $CONFIG_DIR is expected to be Menu Config directory, or failing that, the
 * directory where retroarch.cfg is stored.
 *
 * For compatibility purposes with versions 1.8.7 and older, the presets
 * subdirectory on the Video Shader path is used as a fallback directory.
 *
 * Note: Uses video_context_driver_get_flags() which only works after
 *       context driver initialization.
 *
 * Returns: false if there was an error or no action was performed.
 */
static size_t video_shader_load_auto_shader_preset(
      const char *video_shader_directory,
      const char *menu_config_directory,
      const char *core_name,
      char *s, size_t len)
{
   size_t i;
   const char *rarch_path_basename    = path_get(RARCH_PATH_BASENAME);
   bool has_content                   = rarch_path_basename && *rarch_path_basename;

   const char *game_name              = NULL;
   const char *dirs[3]                = {0};

   /* Single allocation for directory buffers only.
    * shader_path is eliminated — we write directly into s. */
   char *buf = (char*)malloc(3 * DIR_MAX_LENGTH);
   char *content_dir_name;
   char *config_file_directory;
   char *old_presets_directory;

   if (!buf)
      return 0;

   content_dir_name       = buf;
   config_file_directory  = buf + DIR_MAX_LENGTH;
   old_presets_directory   = buf + 2 * DIR_MAX_LENGTH;

   config_missed_clear(CONFIG_MISSED_PRESETS);
   content_dir_name[0]                = '\0';
   config_file_directory[0]           = '\0';
   old_presets_directory[0]           = '\0';

   if (has_content)
   {
      fill_pathname_parent_dir_name(content_dir_name,
            rarch_path_basename, DIR_MAX_LENGTH);
      game_name = path_basename(rarch_path_basename);
   }

   if (!path_is_empty(RARCH_PATH_CONFIG))
      fill_pathname_basedir(config_file_directory,
            path_get(RARCH_PATH_CONFIG), DIR_MAX_LENGTH);

   if (video_shader_directory && *video_shader_directory)
      fill_pathname_join(old_presets_directory,
         video_shader_directory, "presets", DIR_MAX_LENGTH);

   dirs[0]                            = menu_config_directory;
   dirs[1]                            = config_file_directory;
   dirs[2]                            = old_presets_directory;

   for (i = 0; i < ARRAY_SIZE(dirs); i++)
   {
      if (!dirs[i] || !*dirs[i])
         continue;

      if (has_content)
      {
         /* Game-specific shader preset found? */
         if (video_shader_load_shader_preset_internal(
                  s, len,
                  dirs[i], core_name,
                  game_name))
            goto done;

         /* Folder-specific shader preset found? */
         if (video_shader_load_shader_preset_internal(
                  s, len,
                  dirs[i], core_name,
                  content_dir_name))
            goto done;
      }

      /* Core-specific shader preset found? */
      if (video_shader_load_shader_preset_internal(
               s, len,
               dirs[i], core_name,
               core_name))
         goto done;

      /* Global shader preset found? */
      if (video_shader_load_shader_preset_internal(
               s, len,
               dirs[i], NULL,
               "global"))
         goto done;
   }

   /* No preset found — ensure output is clean */
   s[0] = '\0';
   free(buf);
   return 0;

done:
   free(buf);
   return strlen(s);
}

bool video_shader_combine_preset_and_apply(
      enum rarch_shader_type type,
      struct video_shader *menu_shader,
      const char *preset_path,
      const char *temp_dir,
      bool prepend,
      bool message)
{
   bool ret = false;
   char *combined_preset_path;
   char combined_preset_name[NAME_MAX_LENGTH];
   const char *preset_ext                = video_shader_get_preset_extension(type);
   struct video_shader *shader_to_append;
   struct video_shader *combined;
   size_t _len;

   if (!preset_ext || !preset_path || !temp_dir || !menu_shader)
      return false;

   shader_to_append = (struct video_shader*) calloc(1, sizeof(*shader_to_append));
   if (!shader_to_append)
      return false;

   combined_preset_path = (char*)malloc(PATH_MAX_LENGTH);
   if (!combined_preset_path)
   {
      free(shader_to_append);
      return false;
   }

   _len = strlcpy_lit(combined_preset_name, "retroarch", sizeof(combined_preset_name));
   strlcpy(combined_preset_name + _len, preset_ext, sizeof(combined_preset_name) - _len);
   fill_pathname_join(combined_preset_path, temp_dir, combined_preset_name, PATH_MAX_LENGTH);

   video_shader_load_preset_into_shader(preset_path, shader_to_append);

   /* Combined into whichever comes first. The menu's struct is filled
    * again from the driver or from the written preset right after. */
   if (prepend)
   {
      video_shader_append_shader(shader_to_append, menu_shader);
      combined = shader_to_append;
   }
   else
   {
      video_shader_append_shader(menu_shader, shader_to_append);
      combined = menu_shader;
   }

   /* We save to the always changing retroarch.slangp, retroarch.glsp...
      then load it so that it is similar to Apply Preset */
   video_shader_write_preset(combined_preset_path, combined, false);

#ifdef HAVE_MENU
   ret = menu_shader_manager_set_preset(menu_shader, type, combined_preset_path, true);
#else
   ret = true;
#endif

   free(shader_to_append);
   free(combined_preset_path);

   return ret;
}

const char *video_shader_get_display_name(const char *preset_path,
      const char *shader_dir)
{
   size_t _len;

   if (!preset_path || !*preset_path)
      return NULL;

   if (shader_dir && (_len = strlen(shader_dir)) > 0)
   {
      if (PATH_CHAR_IS_SLASH(shader_dir[_len - 1]))
         _len--;
      if (   _len > 0
          && !strncmp(preset_path, shader_dir, _len)
          && PATH_CHAR_IS_SLASH(preset_path[_len])
          && preset_path[_len + 1])
         return preset_path + _len + 1;
   }

   return path_basename_nocompression(preset_path);
}

/* Sets the preset in the video driver there and then, and in the menu */
static bool video_shader_apply_now(
      enum rarch_shader_type type,
      const char *preset_path,
      const char *preset_file,
      bool message)
{
   char msg[NAME_MAX_LENGTH];
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
#ifdef HAVE_MENU
   struct video_shader *shader    = menu_shader_get();
#endif

   /* ---- Synchronous fallback path ---- */
   /* TODO/FIXME - This loads the shader into the video driver
    * But then we load the shader from disk twice more to put it in the menu
    * We need to reconfigure this at some point to only load it once */
   if (video_st->current_video->set_shader)
   {
      if ((video_st->current_video->set_shader(
                  video_st->data, type, preset_path)))
      {
         video_screen_shaders_main_changed(&video_st->screen_shaders);
         if (preset_path && *preset_path)
         {
            if (runloop_st->runtime_shader_preset_path != preset_path)
               strlcpy(runloop_st->runtime_shader_preset_path, preset_path,
                     sizeof(runloop_st->runtime_shader_preset_path));
#ifdef HAVE_MENU
            /* Reflect in the shader manager from the driver's own
             * loaded struct - it just parsed and compiled this very
             * preset, so re-walking the reference chain from disk
             * (a root-chain crawl plus a re-read of the original
             * file) buys nothing. Fall back to the parse when the
             * driver has no get_current_shader. */
            {
               video_shader_ctx_t live = {0};
               video_shader_driver_get_current_shader(&live);
               if (live.data
                     ? menu_shader_manager_set_preset_from_live(
                          shader, live.data)
                     : menu_shader_manager_set_preset(
                          shader, type, preset_path, false))
                  shader->flags &= ~SHDR_FLAG_MODIFIED;
            }
#endif
         }
         else
            runloop_st->runtime_shader_preset_path[0] = '\0';

         if (message)
         {
            /* Display message */
            const char *msg_shader = msg_hash_to_str(MSG_SHADER);
            size_t _len            = strlcpy(msg, msg_shader, sizeof(msg));
            msg[  _len]            = ':';
            msg[++_len]            = ' ';
            if (preset_file)
            {
               msg[++_len]         = '"';
               msg[++_len]         = '\0';
               _len               += strlcpy(msg + _len,
                     preset_file,    sizeof(msg) - _len);
               if (_len > sizeof(msg) - 2)
                  _len             = sizeof(msg) - 2;
               msg[  _len]         = '"';
               msg[++_len]         = '\0';
            }
            else
            {
               msg[++_len]         = '\0';
               _len += strlcpy(msg       + _len,
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE),
                     sizeof(msg) - _len);
            }

#ifdef HAVE_GFX_WIDGETS
            if (dispwidget_get_ptr()->active)
            {
               char prefix[64];

               if (preset_file)
               {
                  snprintf(prefix, sizeof(prefix), "%s: \"", msg_shader);
                  gfx_widget_set_generic_message_fixed(prefix, preset_file,
                        "\"", NULL, 2000);
               }
               else
                  gfx_widget_set_generic_message_fixed(msg, NULL, NULL,
                        NULL, 2000);
            }
            else
#endif
               runloop_msg_queue_push(msg, _len, 1, 120, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }

         RARCH_LOG("[Shaders] %s: \"%s\".\n",
               msg_hash_to_str(MSG_APPLYING_SHADER),
               preset_path ? preset_path : "null");

         return true;
      }
   }

#ifdef HAVE_MENU
   /* reflect in shader manager */
   menu_shader_manager_set_preset(shader, type, NULL, false);
#endif

   /* Display error message */
   {
      size_t _len = snprintf(msg, sizeof(msg), "%s \"%s\".",
            msg_hash_to_str(MSG_FAILED_TO_APPLY_SHADER_PRESET),
            preset_file ? preset_file : "null");

      if (_len >= sizeof(msg))
         _len = sizeof(msg) - 1;

      runloop_msg_queue_push(msg, _len, 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   return false;
}

void video_shader_deferred_parsed_free(shader_load_deferred_t *d)
{
   free(d->parsed);
   free(d->last_pass);
   d->parsed    = NULL;
   d->last_pass = NULL;
   d->begin     = SHADER_LOAD_BEGIN_NONE;
}

/* What goes ahead of the driver's steps, now that its begin took the
 * preset. False if it did not. */
static bool video_shader_load_begun(shader_load_deferred_t *d, bool begun)
{
   video_shader_deferred_parsed_free(d);
   if (!begun)
   {
      video_shader_files_free(d->include_cache);
      d->include_cache = NULL;
      d->state = SHADER_LOAD_IDLE;
      return false;
   }
   d->state = SHADER_LOAD_COMPILING;
   video_driver_shader_deferred_start(d);
   return true;
}

static bool video_shader_load_begin(shader_load_deferred_t *d)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   video_driver_shader_deferred_release(d);
   return video_shader_load_begun(d,
         video_st->current_video->shader_load_begin(video_st->data, d));
}

void video_shader_deferred_begin(shader_load_deferred_t *d)
{
   char path[PATH_MAX_LENGTH];
   bool begun;
#ifdef HAVE_MENU
   bool filled;
   if (d->fill != menu_shader_get())
      d->fill = NULL;
   filled     = d->fill != NULL;
#endif

   if (d->begin == SHADER_LOAD_BEGIN_POSTED)
      begun = video_shader_load_begun(d,
            d->state == SHADER_LOAD_COMPILING);
   else if (!video_driver_thread_wrapper_active())
      begun = video_shader_load_begin(d);
   else
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      /* The video thread's between two frames: not waited for */
      video_driver_shader_deferred_release(d);
      d->driver_data = NULL;
      d->begin       = SHADER_LOAD_BEGIN_POSTED;
      if (video_st->current_video->shader_load_begin(video_st->data, d))
         return;
      if (d->state == SHADER_LOAD_COMPILING)
      {
         /* no room to post it: asked again next tick */
         d->begin    = SHADER_LOAD_BEGIN_WANTED;
         return;
      }
      begun          = video_shader_load_begun(d, false);
   }
   if (begun)
   {
#ifdef HAVE_MENU
      if (filled && !d->fill)
      {
         menu_shader_manager_refresh();
         command_event(CMD_EVENT_SHADER_PRESET_LOADED, NULL);
      }
#endif
      d->fill = NULL;
      return;
   }
   d->fill = NULL;
   /* A failed preview must never fall back to applying the preset. */
   if (d->preview)
   {
      d->preview = false;
      return;
   }
   /* No view lacks one */
   if (d->views)
   {
      d->views = false;
      return;
   }
   /* What it does not build in steps it sets at once */
   strlcpy(path, d->preset_path, sizeof(path));
   task_notify_fire(&d->done, path,
         video_shader_apply_now((enum rarch_shader_type)d->type, path,
            video_shader_get_display_name(path,
               config_get_ptr()->paths.directory_video_shader), d->message)
         ? NULL : "Shader preset failed to load.");
}

/* A preset asked for and not up yet: its path where hotkey cycling and
 * the automatic presets look, and the user told */
static void video_shader_load_announce(const char *preset_path,
      const char *preset_file, bool message)
{
   char msg[NAME_MAX_LENGTH];
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (runloop_st->runtime_shader_preset_path != preset_path)
      strlcpy(runloop_st->runtime_shader_preset_path,
            preset_path,
            sizeof(runloop_st->runtime_shader_preset_path));

#ifdef HAVE_GFX_WIDGETS
   if (message && dispwidget_get_ptr()->active)
   {
      char slot[32];
      snprintf(msg, sizeof(msg), "%s: \"",
            msg_hash_to_str(MSG_SHADER));
      snprintf(slot, sizeof(slot), "%s 000/000",
            msg_hash_to_str(MSG_LOADING));
      gfx_widget_set_generic_message_fixed(msg, preset_file,
            "\"", slot, 2000);
   }
   else
#endif
   if (message)
   {
      size_t _len = strlcpy_lit(msg, "Loading shader...", sizeof(msg));
      runloop_msg_queue_push(msg, _len, 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT,
            MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

/* @d sets out for @path; its driver's begin comes after the read */
static void video_shader_load_init(shader_load_deferred_t *d,
      unsigned type, const char *path, bool message)
{
   d->type            = type;
   d->current_pass    = 0;
   d->step_any_thread = false;
   d->text            = NULL;
   d->preset          = NULL;
   d->finish_waits    = false;
   d->views           = false;
   d->preview         = false;
   d->message         = message;
   strlcpy(d->preset_path, path, sizeof(d->preset_path));
}

bool video_shader_preview_start(const char *path)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   shader_load_deferred_t *d = &video_st->shader_deferred;
   if (     d->state != SHADER_LOAD_IDLE || d->next
         || !config_get_ptr()->bools.video_shader_deferred_loading
         || !video_st->current_video->shader_load_begin
         || !video_st->current_video->shader_load_step
         || !(d->read = video_driver_shader_read_start(path)))
      return false;
   video_shader_load_init(d, video_shader_parse_type(path), path, false);
   d->fill    = NULL;
   d->preview = true;
   d->state   = SHADER_LOAD_COMPILING;
   return true;
}

void video_shader_load_views(shader_load_deferred_t *d)
{
   video_shader_load_init(d, RARCH_SHADER_SLANG, "", false);
   d->views = true;
   d->total_passes = 0;
#ifdef SHADER_LAST_PASS
   d->include_cache = glslang_include_cache_new();
#endif
   d->state = SHADER_LOAD_COMPILING;
   d->begin = SHADER_LOAD_BEGIN_WANTED;
}

void video_shader_load_follow(shader_load_deferred_t *d)
{
   struct shader_load_next *next = d->next;
   d->next = NULL;
   if (next->read)
   {
      video_shader_load_init(d, next->type, next->preset_path,
            next->message);
      d->read  = next->read;
      d->state = SHADER_LOAD_COMPILING;
      RARCH_LOG("[Shaders] Deferred load started: \"%s\".\n",
            d->preset_path);
   }
   else
   {
      bool ok = *next->preset_path
         ? video_shader_apply_shader(config_get_ptr(),
            (enum rarch_shader_type)next->type, next->preset_path,
            next->message)
         : video_shader_apply_now((enum rarch_shader_type)next->type, "",
            NULL, next->message);
      /* set at once: whoever waits for the load is told here */
      if (d->state == SHADER_LOAD_IDLE)
         task_notify_fire(&d->done, next->preset_path,
               ok ? NULL : "Shader preset failed to load.");
   }
   free(next);
}

/* Sets and loads the preset in the video driver */
/* Applies the preset to the menu */
bool video_shader_apply_shader(
      settings_t *settings,
      enum rarch_shader_type type,
      const char *preset_path,
      bool message)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   shader_load_deferred_t *d      = &video_st->shader_deferred;
   const char      *preset_file   = NULL;

   /* Fullscreen media can use the live video driver without a core. */
   if (!video_st->current_video || !video_st->data)
      return false;

   if (preset_path && *preset_path)
      preset_file = video_shader_get_display_name(preset_path,
            settings->paths.directory_video_shader);

   if (d->confirm_preview)
   {
      /* A preview still being built can finish through the normal
       * preset path. The driver has no temporary chain to retire yet. */
      if (d->preview)
      {
         d->preview = false;
         d->message = message;
         video_shader_load_announce(preset_path, preset_file, message);
         return true;
      }
      /* set_shader adopts the ready chain, and apply_now updates the
       * menu, runtime path and notifications just like a regular load. */
      return video_shader_apply_now(type, preset_path, preset_file, message);
   }

   /* Whatever is asked for now comes after what was still loading, no
    * shader at all too, or has ended since the last tick */
   if (     retro_atomic_load_acquire_int(&d->busy)
         || d->next
         || d->state != SHADER_LOAD_IDLE)
   {
      struct video_shader *fill = d->fill;
      if (video_driver_shader_deferred_replace((unsigned)type, preset_path,
               message))
      {
         if (preset_file)
            video_shader_load_announce(preset_path, preset_file, message);
         else
            runloop_state_get_ptr()->runtime_shader_preset_path[0] = '\0';
         return true;
      }
      video_driver_shader_deferred_cancel("Replaced by another shader load.");
      /* the menu's request is for what loads next */
      d->fill = fill;
   }

   /* ---- Deferred (per-frame) path ----
    * The passes are built one per frame on the thread the driver runs
    * on - the video thread under threaded video, through the wrapper -
    * while the chain on screen stays up.
    * Disabled on Android: untested on mobile GPU drivers.
    * Can be disabled at runtime via video_shader_deferred_loading. */
   if (  video_st->current_video
      && video_st->current_video->shader_load_begin
      && video_st->current_video->shader_load_step
      && settings->bools.video_shader_deferred_loading
      && preset_path && *preset_path)
   {
      video_shader_load_init(d, (unsigned)type, preset_path, message);

      /* Its files are read on a task, and the driver begins after */
      if ((d->read = video_driver_shader_read_start(d->preset_path)))
         d->state = SHADER_LOAD_COMPILING;
      if (d->read || video_shader_load_begin(d))
      {
         video_shader_load_announce(preset_path, preset_file, message);
         RARCH_LOG("[Shaders] Deferred load started: \"%s\".\n",
               preset_path);
         return true;
      }

      /* shader_load_begin failed — fall through to synchronous */
   }

   return video_shader_apply_now(type, preset_path, preset_file, message);
}

/* get the name of the current shader preset */
const char *video_shader_get_current_shader_preset(void)
{
   settings_t *settings           = config_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   const char *core_name          = runloop_st->system.info.library_name;
   bool video_shader_enable       = settings->bools.video_shader_enable;
   unsigned video_shader_delay    = settings->uints.video_shader_delay;
   bool auto_shaders_enable       = settings->bools.auto_shaders_enable;
   bool cli_shader_disable        = ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) &
      VIDEO_FLAG_CLI_SHADER_DISABLE) ? true : false;

   if (!video_shader_enable)
      return NULL;

   if (video_shader_delay && !runloop_st->shader_delay_timer.timer_end)
      return NULL;

   /* Explicit presets also serve built-in media without a content core. */
   if ((!core_name || !*core_name) && !*video_st->cli_shader_path
         && !*runloop_st->runtime_shader_preset_path)
      return NULL;

   if (*runloop_st->runtime_shader_preset_path)
      return runloop_st->runtime_shader_preset_path;

   /* load auto-shader once, --set-shader works like a global auto-shader */
   if (     ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_SHADER_PRESETS_NEED_RELOAD)
         && !cli_shader_disable)
   {
      gfx_ctx_flags_t flags;
      flags.flags     = 0;
      video_context_driver_get_flags(&flags);

      video_driver_modify_disp_flags(0, VIDEO_FLAG_SHADER_PRESETS_NEED_RELOAD);

      if (BIT32_GET(flags.flags,
               video_shader_type_to_flag(video_shader_parse_type(video_st->cli_shader_path))))
         strlcpy(runloop_st->runtime_shader_preset_path,
               video_st->cli_shader_path,
               sizeof(runloop_st->runtime_shader_preset_path));
      else
      {
         if (auto_shaders_enable && core_name && *core_name)
         {
            if (video_shader_load_auto_shader_preset(
                     settings->paths.directory_video_shader,
                     settings->paths.directory_menu_config,
                     runloop_st->system.info.library_name,
                     runloop_st->runtime_shader_preset_path,
                     sizeof(runloop_st->runtime_shader_preset_path)))
            {
               RARCH_LOG("[Shaders] Shader preset found at \"%s\".\n",
                     runloop_st->runtime_shader_preset_path);
            }
         }
      }
      return runloop_st->runtime_shader_preset_path;
   }

   return NULL;
}

void video_shader_toggle(settings_t *settings, bool write)
{
   bool enabled                    = settings->bools.video_shader_enable;
#ifdef HAVE_MENU
   struct video_shader *menu_shdr  = menu_shader_get();
   struct menu_state *menu_st      = menu_state_get_ptr();

   /* a video driver that runs no shader has none to toggle */
   if (!menu_shdr)
      return;

   menu_shdr->flags               &= ~SHDR_FLAG_MODIFIED;
   menu_shdr->flags               &= ~SHDR_FLAG_TEMPORARY;
#endif

   /* Cold start from hotkey requires enabling shaders initially */
   if (!write && !enabled)
   {
      write   = true;
      enabled = true;
      configuration_set_bool(settings, settings->bools.video_shader_enable, true);
   }
#ifdef HAVE_MENU
   else if (!write)
      enabled = (menu_shdr->flags & SHDR_FLAG_DISABLED);
#endif

#ifdef HAVE_MENU
   if (enabled)
      menu_shdr->flags            &= ~SHDR_FLAG_DISABLED;
   else
      menu_shdr->flags            |=  SHDR_FLAG_DISABLED;

   if (!write && video_driver_test_all_flags(GFX_CTX_FLAGS_FAST_TOGGLE_SHADERS))
      menu_shdr->flags            |=  SHDR_FLAG_TEMPORARY;

   if (menu_shader_manager_refresh())
      menu_st->flags              |=  MENU_ST_FLAG_PREVENT_POPULATE;
#endif

   command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
}
