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

#ifndef __RARCH_GLSL_H
#define __RARCH_GLSL_H

#include <boolean.h>

#include "../video_defines.h"

void gl_glsl_set_context_type(bool core_profile, unsigned major, unsigned minor);
/* Latched before loading a preset: only for an HDR context can its load
 * bring what HDR pictures are drawn with. */
void gl_glsl_set_viewer_hdr(bool enabled);

/* Whether a movie of @source_dims shown at @dims is drawn faster from its
 * planes than converted to RGB first: each read of it costs more then, so
 * not where the preset has many or it is enlarged. */
bool gl_glsl_media_planar_pays(void *data, unsigned source_dims, unsigned dims);

/* Select the preset's programs that read a movie's planes; NULL restores
 * its own and the texture bindings borrowed for the viewer draw. False
 * where there are none: they are compiled here, one a call at most, until
 * all are there, or by the load of a preset that follows one movies were
 * drawn with. */
struct gl_planar_sample;
/* @ask: the texture units it uses are put back after as they were found.
 * Else they are left empty, unit 0 active, and GL is asked nothing. */
bool gl_glsl_set_media_planar(void *data, const struct gl_planar_sample *sample,
      bool ask);

/* An instance beside the one that draws, made in steps: of the preset at
 * @path, or a screen's own preset @lent, which the main thread parsed and
 * this only reads. With @parsed, @path has been: the instance keeps that,
 * and it is freed where there is none. The begin asks nothing of GL. Steps 0 to
 * gl_glsl_load_steps() - 1 go in order, in any context that shares its
 * objects with the one the instance will draw in; one that returns false
 * ends the load. @files: video_shader_files_text(), or NULL. Freed at any
 * point through gl_glsl_backend's deinit. */
struct video_shader;
void *gl_glsl_load_begin(const char *path, const struct video_shader *lent,
      struct video_shader *parsed);
unsigned gl_glsl_load_steps(const void *data);
bool gl_glsl_load_step(void *data, unsigned step, void *files);

/* How a driver makes the textures that a preset's passes read */
struct gl_glsl_texel
{
   unsigned internal;
   unsigned format;
   unsigned type;
};
typedef struct gl_glsl_targets
{
   struct gl_glsl_texel frame; /* the core's */
   struct gl_glsl_texel unorm; /* a pass's of no other format */
   bool frame_swapped;         /* its red and blue are, when sampled */
   bool frame_storage;         /* it is made with glTexStorage2D() */
   bool frame_pow2;            /* its sides are powers of two */
   bool fp;                    /* passes can be floating point */
   bool srgb;                  /* ... or sRGB */
   bool edge;                  /* passes' wrap to the edge, whatever the
                                * preset says */
   bool smooth;                /* the filter where the preset has none */
   bool dither;                /* frames are drawn with it on */
   bool own_surface;           /* the context has one of its own, with
                                * the window's config */
} gl_glsl_targets_t;

/* After the last step, in the context that ran it and not the one that
 * draws frames: 0 to gl_glsl_first_draws() - 1 each draw once with a
 * pass, shading nothing. A driver that ends a program's compile in its
 * first draw does so here, not in the preset's first frame. */
unsigned gl_glsl_first_draws(const void *data);
void gl_glsl_first_draw(void *data, unsigned draw,
      const gl_glsl_targets_t *targets);

/* After set_media_source: OriginalAspect for that source, as a screen
 * declared it, in place of its size's; 0 for its size's. */
void gl_glsl_set_media_aspect(void *data, float aspect);

/* Per-draw Rotation / OriginalAspectRotated override (0..3 CCW), or -1
 * to clear and return to the global snapshot. */
void gl_glsl_set_rotation_override(void *data, int rot);

#ifdef HAVE_SHADERPIPELINE
#include "../gfx_display.h"

/* A menu effect's GLSL program, made by the GL drivers apart from the
 * shader backend, which comes and goes with the presets; with the
 * locations of what it reads, -1 for what it does not */
typedef struct gl_glsl_effect
{
   unsigned prog;
   int vertex_coord;
   int tex_coord;
   int color;
   int time;
   int ribbon;
   int output_size;
} gl_glsl_effect_t;

/* From the dialect the context takes; false when the effect has none
 * or it does not build */
bool gl_glsl_effect_compile(gl_glsl_effect_t *fx,
      const gfx_display_effect_desc_t *desc, const float *mvp);
#endif

/* Draws a gfx_display mesh from @vbo (and @ibo, when not 0: @count is
 * then indices, else vertices) with the texture bound to unit 0, under
 * @mvp and @tint, through a program of its own; the program the
 * caller had stays bound afterwards. False when that program could not
 * be made, and nothing was drawn. */
bool gl_glsl_draw_music_mesh(void *data, unsigned vbo, unsigned count,
      const float *mvp, const float *tint, const float *music);
bool gl_glsl_draw_mesh(void *shader_data, unsigned vbo, unsigned ibo,
      unsigned count, bool strip, const float *mvp, const float *tint);

/* Whether the first pass can read a frame's views where they lie in its
 * texture, sampled with GL @filter and @wrap, as from a copy of each:
 * made the first time it is asked for that filter and wrap. */
bool gl_glsl_in_place(void *shader_data, unsigned filter, unsigned wrap);

/* With gl_glsl_in_place() true, the first pass reads the view at
 * @view_pos (VIDEO_POS_PACK) of @view_dims, from the top left of a frame
 * @frame_h rows high in a texture of @tex_dims (VIDEO_SCALE_PACK), its
 * rows bottom up when @flipped, until gl_glsl_in_place_end() */
void gl_glsl_in_place_begin(void *shader_data, bool flipped,
      unsigned view_pos, unsigned view_dims, unsigned frame_h,
      unsigned tex_dims);
void gl_glsl_in_place_end(void *shader_data);

#endif
