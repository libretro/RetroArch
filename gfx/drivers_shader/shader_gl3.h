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

#ifndef SHADER_GL_CORE_H
#define SHADER_GL_CORE_H

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <glsym/glsym.h>

#include "glslang_util.h"

#define GL3_ROLLING_SCANLINE_SIMULATION

RETRO_BEGIN_DECLS

typedef struct gl3_filter_chain gl3_filter_chain_t;
struct gfx_media_history;

struct gl3_filter_chain_texture
{
   GLuint image;
   unsigned dims;        /* VIDEO_SCALE_PACK */
   /* The texture's size, and where in it the frame starts, when the
    * frame is not all of it: VIDEO_SCALE_PACK, padded_dims 0 for all. */
   unsigned padded_dims;
   unsigned origin;
   GLenum format;
};

struct gl3_viewport
{
   /* The origin and the drawn area, one word each, in
    * VIDEO_POS_PACK's and VIDEO_SCALE_PACK's layouts. */
   unsigned pos;
   unsigned dims;
};

struct gl3_filter_chain_pass_info
{
   /* Maximum number of mip-levels to use. */
   unsigned max_levels;

   float scale_x;
   float scale_y;
   /* Ignored for the last pass, swapchain info
    * will be used instead. */
   GLenum rt_format;
   /* For the last pass, make sure VIEWPORT scale
    * with scale factors of 1 are used. */
   enum glslang_filter_chain_scale scale_type_x;
   enum glslang_filter_chain_scale scale_type_y;
   /* The filter to use for source in this pass. */
   enum glslang_filter_chain_filter source_filter;
   enum glslang_filter_chain_filter mip_filter;
   enum glslang_filter_chain_address address;
};

struct gl3_buffer_locations
{
   GLint flat_ubo_vertex;
   GLint flat_ubo_fragment;
   GLint flat_push_vertex;
   GLint flat_push_fragment;
   GLuint buffer_index_ubo_vertex;
   GLuint buffer_index_ubo_fragment;
   /* Only used by the GL_ARB_gl_spirv path, where the push constant block
    * is lowered into a second uniform buffer. GL_INVALID_INDEX otherwise. */
   GLuint buffer_index_push_vertex;
   GLuint buffer_index_push_fragment;
};

gl3_filter_chain_t *gl3_filter_chain_new(void);

void gl3_filter_chain_free(
      gl3_filter_chain_t *chain);
/* Freed at once, as GL keeps what queued commands use */
void gl3_filter_chain_free_retired(gl3_filter_chain_t *chain);

void gl3_filter_chain_set_shader(
      gl3_filter_chain_t *chain,
      unsigned pass,
      GLenum shader_type,
      const uint32_t *spirv,
      size_t spirv_words);

void gl3_filter_chain_set_pass_info(
      gl3_filter_chain_t *chain,
      unsigned pass,
      const struct gl3_filter_chain_pass_info *info);

bool gl3_filter_chain_init(gl3_filter_chain_t *chain);

void gl3_filter_chain_set_passthrough(
      gl3_filter_chain_t *chain, unsigned passthrough);

/* Whether a chain made with viewer_colour draws HDR pictures: where a pass
 * can't convert what it reads, it has only the others for */
bool gl3_filter_chain_converts_viewer(const gl3_filter_chain_t *chain);

void gl3_filter_chain_set_viewer_colour(
      gl3_filter_chain_t *chain, const float *rows);

void gl3_filter_chain_set_source_hdr(
      gl3_filter_chain_t *chain, unsigned source_hdr);

void gl3_filter_chain_set_input_texture(
      gl3_filter_chain_t *chain,
      const struct gl3_filter_chain_texture *texture);

/* Producer state is borrowed through end_frame. Reset its copies after
 * accepted uploads; NULL keeps the ordinary copy path. */
void gl3_filter_chain_set_input_texture_history(
      gl3_filter_chain_t *chain,
      const struct gl3_filter_chain_texture *texture,
      struct gfx_media_history *history);

/* Opt in only for managed, single-level viewer textures. Preserve before
 * mutation; retire transfers deletion when history still holds the name. */
void gl3_filter_chain_set_history_borrow(gl3_filter_chain_t *chain, bool enabled);
bool gl3_filter_chain_preserve_history(gl3_filter_chain_t *chain, unsigned image);
void gl3_filter_chain_source_sampler(gl3_filter_chain_t *chain, GLint filter[4]);
bool gl3_filter_chain_history_references(gl3_filter_chain_t *chain, unsigned image);
bool gl3_filter_chain_retire_history(gl3_filter_chain_t *chain, unsigned image);

/* Whether the chain reads a frame where it lies in a larger texture,
 * rather than copying it out. */
bool gl3_filter_chain_reads_in_place(gl3_filter_chain_t *chain);

void gl3_filter_chain_set_frame_count(
      gl3_filter_chain_t *chain,
      uint64_t count);

void gl3_filter_chain_set_swap_count(
      gl3_filter_chain_t *chain,
      uint64_t count);

void gl3_filter_chain_set_frame_count_period(
      gl3_filter_chain_t *chain,
      unsigned pass,
      unsigned period);

void gl3_filter_chain_set_frame_direction(
      gl3_filter_chain_t *chain,
      int32_t direction);

void gl3_filter_chain_set_frame_time_delta(
      gl3_filter_chain_t *chain,
      uint32_t time_delta);

void gl3_filter_chain_set_hdr_parameters(
      gl3_filter_chain_t *chain, unsigned mode,
      float paper_white_nits, unsigned expand_gamut, float peak_nits);

void gl3_filter_chain_set_original_fps(
      gl3_filter_chain_t *chain,
      float fps);

void gl3_filter_chain_set_rotation(
      gl3_filter_chain_t *chain,
      uint32_t rotation);

void gl3_filter_chain_set_core_aspect(
      gl3_filter_chain_t *chain,
      float coreaspect);

void gl3_filter_chain_set_core_aspect_rot(
      gl3_filter_chain_t *chain,
      float coreaspectrot);

void gl3_filter_chain_set_shader_subframes(
      gl3_filter_chain_t *chain,
      uint32_t tot_subframes);

void gl3_filter_chain_set_current_shader_subframe(
      gl3_filter_chain_t *chain,
      uint32_t cur_subframe);

#ifdef GL3_ROLLING_SCANLINE_SIMULATION
void gl3_filter_chain_set_simulate_scanline(
      gl3_filter_chain_t *chain,
      bool simulate_scanline);
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */

/* Cuts the final pass to @scissor, inside its viewport, until NULL is
 * set: a view placed larger than the part of its target it may fill. */
void gl3_filter_chain_set_scissor(
      gl3_filter_chain_t *chain,
      const struct gl3_viewport *scissor);

void gl3_filter_chain_set_pass_name(
      gl3_filter_chain_t *chain,
      unsigned pass,
      const char *name);

void gl3_filter_chain_build_offscreen_passes(
      gl3_filter_chain_t *chain,
      const struct gl3_viewport *vp);

void gl3_filter_chain_build_viewport_pass(
      gl3_filter_chain_t *chain,
      const struct gl3_viewport *vp,
      const float *mvp);

/* The final pass again, into another viewport in the same frame, for a
 * view shown in both eyes: the feedback buffers swap once per frame. */
void gl3_filter_chain_build_viewport_pass_again(
      gl3_filter_chain_t *chain,
      const struct gl3_viewport *vp,
      const float *mvp);

gl3_filter_chain_t *gl3_filter_chain_create_default(
      enum glslang_filter_chain_filter filter);

gl3_filter_chain_t *gl3_filter_chain_create_shrink(void);

/* @frame_rect: frames may come inside a larger texture (padded_dims);
 * the passes are built to read them there where the preset allows,
 * rather than have each copied out. @replay: the chain may draw its last
 * frame's final pass again in a later frame (build_viewport_pass_replay),
 * and its history keeps one more texture for that. @viewer_colour:
 * compile sample-colour conversion into the private viewer passes.
 * @beside: a chain of the same preset, on this thread, whose preset is
 * copied rather than parsed again and whose LUT images the new one holds
 * too rather than load its own; NULL for none. @files: as
 * video_shader_load_preset_beside() has it. */
gl3_filter_chain_t *gl3_filter_chain_create_from_preset(
      const char *path,
      enum glslang_filter_chain_filter filter,
      bool frame_rect, bool replay, bool viewer_colour,
      gl3_filter_chain_t *beside, void **files);

/**
 * Deferred (per-frame) filter chain creation API.
 * Splits gl3_filter_chain_create_from_preset into three phases:
 *   1. create_deferred  - parse preset, load LUTs, allocate pass slots
 *   2. compile_pass     - compile one shader pass (call once per frame)
 *   3. finalize         - init history/feedback, mark chain ready
 **/
struct video_shader *gl3_filter_chain_get_preset(
      gl3_filter_chain_t *chain);

/* ---- Deferred (per-frame) filter chain construction ---- */

/**
 * gl3_filter_chain_create_deferred:
 *
 * Allocate a chain of a parsed preset, which it owns from here on whatever
 * is returned, but do NOT compile any shader passes or load LUTs. Returns
 * NULL on failure, or for a NULL preset.
 * @last_pass: what is known of its last pass, or NULL to read it.
 * The returned chain is NOT yet usable for rendering.
 **/
/* The scheduled count may include a copy step pruned after reflection. */
gl3_filter_chain_t *gl3_filter_chain_create_deferred(
      struct video_shader *shader,
      const struct glslang_last_pass *last_pass,
      enum glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour);

/* As gl3_filter_chain_create_deferred, of a copy of @from's preset: no
 * file is read. @last_pass is as for @from; NULL while @from has compiled
 * no pass takes its own. */
gl3_filter_chain_t *gl3_filter_chain_create_deferred_beside(
      const gl3_filter_chain_t *from,
      const struct glslang_last_pass *last_pass,
      enum glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour);

/* As gl3_filter_chain_create_deferred, from @lent, which the chain only
 * reads and never frees: a pass's parameter not in its list fails the
 * build. */
gl3_filter_chain_t *gl3_filter_chain_create_deferred_lent(
      const struct video_shader *lent,
      const struct glslang_last_pass *last_pass,
      enum glslang_filter_chain_filter filter,
      bool frame_rect,
      unsigned *out_num_passes, bool viewer_colour);

/**
 * gl3_filter_chain_compile_pass:
 *
 * SPIRV-cross-compile and GL-compile/link one shader pass.
 * Call once per frame with incrementing pass_index.
 * Returns true on success, false on error.
 **/
bool gl3_filter_chain_compile_pass(
      gl3_filter_chain_t *chain,
      unsigned pass_index,
      enum glslang_filter_chain_filter filter,
      void *include_cache);

/* For passes compiled away: the format of the core's frames, whether red
 * and blue are swapped as they are sampled, and whether the context has a
 * surface of its own with the window's config. */
void gl3_filter_chain_set_away_formats(gl3_filter_chain_t *chain,
      GLenum frame, bool swapped, bool own_surface);

/* The same on a thread that does not draw, with a context current that
 * shares the window's objects. The LUTs that the pass reads are loaded
 * with it. The finalize is still the drawing thread's, once these
 * passes' GL commands have finished. @beside: a chain of the same preset
 * whose passes were all built so before, on this thread, and which that
 * finalize is still to see: a pass that comes out with the stages of one
 * of its takes that one's program, and a LUT it loaded is held by both.
 * NULL for none. */
bool gl3_filter_chain_compile_pass_away(
      gl3_filter_chain_t *chain,
      unsigned pass_index,
      enum glslang_filter_chain_filter filter,
      void *include_cache,
      gl3_filter_chain_t *beside);

struct slang_text_target;

/* What the two ask the compiler to print of a pass, for a compile ahead
 * of them (shader_load_deferred_t.text). With a context current. */
void gl3_filter_chain_text_target(struct slang_text_target *text);

/* The LUTs of @from, a chain of the same preset, taken by @chain ahead of
 * its passes, on the thread that draws with @from. */
void gl3_filter_chain_share_luts(gl3_filter_chain_t *chain,
      gl3_filter_chain_t *from);

/* There too, once every pass is compiled: a draw with pass @pass_index
 * that shades nothing, so that the driver ends its compile here and not
 * in the preset's first frame. */
void gl3_filter_chain_first_draw_away(gl3_filter_chain_t *chain,
      unsigned pass_index);

/**
 * gl3_filter_chain_finalize:
 *
 * Finalize the chain after all passes are compiled:
 * init aliases, build GPU resources, set up history/feedback.
 * @beside as gl3_filter_chain_compile_pass_away has it, for the LUTs
 * not loaded by then, or NULL.
 * Returns true on success.
 **/
bool gl3_filter_chain_finalize(gl3_filter_chain_t *chain,
      gl3_filter_chain_t *beside);

/* Whether a frame's final pass was drawn since the passes were built,
 * for build_viewport_pass_replay to draw again. */
bool gl3_filter_chain_replay_ready(const gl3_filter_chain_t *chain);
/* The last frame's final pass, in a later frame and at vp, from what it
 * read then, in place of the offscreen and viewport passes: no other
 * pass runs, the feedback buffers do not swap and the history stays.
 * For a frame shown again, resized or redrawn. */
void gl3_filter_chain_build_viewport_pass_replay(
      gl3_filter_chain_t *chain,
      const struct gl3_viewport *vp,
      const float *mvp);
void gl3_filter_chain_end_frame(gl3_filter_chain_t *chain);

GLuint gl3_cross_compile_program(
      const uint32_t *vertex,
      size_t vertex_size,
      const uint32_t *fragment,
      size_t fragment_size,
      struct gl3_buffer_locations *loc,
      bool flatten);

/**
 * gl3_spirv_binary_supported:
 *
 * Returns true when the driver can consume SPIR-V modules directly through
 * GL_ARB_gl_spirv, i.e. when cross compilation to GLSL can be skipped.
 * Implemented by the gl3 driver; the result is cached after the first call.
 **/
bool gl3_spirv_binary_supported(void);
/* Latches the direct-SPIR-V user toggle; called at init and
 * set_shader (blocking windows) so binary_supported never reads
 * live settings from the video thread. */
void gl3_spirv_refresh_direct_toggle(void);

/**
 * gl3_spirv_link_program:
 * @push_binding : uniform block binding to give the lowered push constant
 *                 block. Must differ from the binding the shader's own UBO
 *                 uses.
 *
 * Builds a program by handing both SPIR-V modules straight to the driver,
 * bypassing SPIRV-Cross and the driver's GLSL front end. Returns 0 if the
 * modules cannot be lowered to OpenGL SPIR-V, or if specialization or
 * linking fails, in which case the caller should fall back to
 * gl3_cross_compile_program().
 **/
GLuint gl3_spirv_link_program(
      const uint32_t *vertex,
      size_t vertex_words,
      const uint32_t *fragment,
      size_t fragment_words,
      unsigned push_binding);

RETRO_END_DECLS

#endif
