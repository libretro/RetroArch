/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2016 - Hans-Kristian Arntzen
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

#ifndef SHADER_VULKAN_H
#define SHADER_VULKAN_H

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "glslang_util.h"

#include "../include/vulkan/vulkan.h"

#define VULKAN_ROLLING_SCANLINE_SIMULATION
#define VULKAN_HDR_SWAPCHAIN

RETRO_BEGIN_DECLS

typedef struct vulkan_filter_chain vulkan_filter_chain_t;
struct gfx_media_history;

struct vulkan_filter_chain_texture
{
   VkImage image;
   VkImageView view;
   VkImageLayout layout;
   unsigned dims;                /* VIDEO_SCALE_PACK */
   /* The image's size, and where in it the frame starts, when the frame
    * is not all of it: VIDEO_SCALE_PACK, padded_dims 0 for all. Only a
    * chain that reads frames in place takes a frame that is not. */
   unsigned padded_dims;
   unsigned origin;
   VkFormat format;
};

struct vulkan_filter_chain_pass_info
{
   /* Maximum number of mip-levels to use. */
   unsigned max_levels;

   float scale_x;
   float scale_y;

   /* Ignored for the last pass, swapchain info
    * will be used instead. */
   VkFormat rt_format;
   /* For the last pass, make sure VIEWPORT scale
    * with scale factors of 1 are used. */
   enum glslang_filter_chain_scale scale_type_x;
   enum glslang_filter_chain_scale scale_type_y;
   /* The filter to use for source in this pass. */
   enum glslang_filter_chain_filter source_filter;
   enum glslang_filter_chain_filter mip_filter;
   enum glslang_filter_chain_address address;
};

struct vulkan_filter_chain_swapchain_info
{
   VkViewport vp;
   VkFormat format;
   VkRenderPass render_pass;
   unsigned num_indices;
};

struct vulkan_filter_chain_create_info
{
   VkDevice device;
   VkPhysicalDevice gpu;
   const VkPhysicalDeviceMemoryProperties *memory_properties;
   VkPipelineCache pipeline_cache;
   VkQueue queue;
   /* Guards host access to `queue`. The same VkQueue is submitted to by
    * Vulkan HW-render cores out of retro_run(), through the
    * lock_queue/unlock_queue pair in retro_hw_render_interface_vulkan,
    * on a different thread from the one that owns the filter chain when
    * threaded video is on. Function pointers rather than an slock_t* so
    * this header stays clear of rthreads and of HAVE_THREADS. Both may
    * be NULL, in which case no locking is done. */
   void *queue_lock_handle;
   void (*lock_queue)(void *handle);
   void (*unlock_queue)(void *handle);
   /* Waits, with the queue lock free, until every submission the video
    * driver has made on `queue` has retired. The chain's resources are
    * only ever referenced by those submissions, so this is all a chain
    * rebuild or teardown needs to wait for. Called with
    * queue_lock_handle. Required: a chain is not created without it.
    * (The fallback it once had was vkDeviceWaitIdle under the lock,
    * which also drains a hardware core's work and cannot complete
    * while that core is itself parked on lock_queue.) */
   void (*wait_submissions)(void *handle);
   VkCommandPool command_pool;
   unsigned num_passes;

   VkFormat original_format;
   /* How a copy of a frame in original_format is read: as the frame's own
    * view is. All 0 is as it lies. */
   VkComponentMapping original_swizzle;
   unsigned max_input_dims;      /* VIDEO_SCALE_PACK */
   struct vulkan_filter_chain_swapchain_info swapchain;
   /* Frames may come inside a larger image (padded_dims, origin): the
    * passes are built to read them there where the preset allows. */
   bool frame_rect;
   bool viewer_colour;
   bool frame_planar;
   /* The chain may draw its last frame's final pass again in a later
    * frame (build_viewport_pass_replay): its history keeps one more
    * image for that. */
   bool replay;
#ifdef VULKAN_HDR_SWAPCHAIN
   bool hdr_enabled;
#endif /* VULKAN_HDR_SWAPCHAIN */ 
   /* A chain of the same preset on this thread, or NULL: its preset is
    * copied, not parsed again, and the LUTs it has on the GPU and the
    * pipelines of passes that come out the same are held by both. Read until the new chain is finalized. */
   struct vulkan_filter_chain *beside;
   /* As video_shader_load_preset_beside() has it, or NULL */
   void **files;
};

vulkan_filter_chain_t *vulkan_filter_chain_new(
      const struct vulkan_filter_chain_create_info *info);
void vulkan_filter_chain_free(vulkan_filter_chain_t *chain);
/* @chain freed without waiting on the submissions, once no frame that
 * drew with it is in flight. */
void vulkan_filter_chain_free_retired(vulkan_filter_chain_t *chain);

void vulkan_filter_chain_set_shader(vulkan_filter_chain_t *chain,
      unsigned pass,
      VkShaderStageFlags stage,
      const uint32_t *spirv,
      size_t spirv_words);

VkFormat vulkan_filter_chain_get_pass_rt_format(
      vulkan_filter_chain_t *chain,
      unsigned pass);

bool vulkan_filter_chain_update_swapchain_info(vulkan_filter_chain_t *chain,
      const struct vulkan_filter_chain_swapchain_info *info);

void vulkan_filter_chain_notify_sync_index(vulkan_filter_chain_t *chain,
      unsigned index);

bool vulkan_filter_chain_init(vulkan_filter_chain_t *chain);

void vulkan_filter_chain_set_passthrough(
      vulkan_filter_chain_t *chain, unsigned passthrough);

/* Whether a movie of @source_dims shown at @dims is drawn faster from its
 * planes than converted to RGB first, with @chain's preset: each read of it
 * costs more then, so not where the preset has many or it is enlarged. */
bool vulkan_filter_chain_planes_pay(vulkan_filter_chain_t *chain,
      unsigned source_dims, unsigned dims);

/* Whether a chain made with viewer_colour draws HDR pictures: where a pass
 * can't convert what it reads, it has only the others for */
bool vulkan_filter_chain_converts_viewer(const vulkan_filter_chain_t *chain);

void vulkan_filter_chain_set_viewer_colour(
      vulkan_filter_chain_t *chain, const float *rows);

void vulkan_filter_chain_set_source_hdr(
      vulkan_filter_chain_t *chain, unsigned source_hdr);

bool vulkan_filter_chain_uses_history(const vulkan_filter_chain_t *chain);

/* Mark the immutable inputs consumed by the commands about to be recorded. */
void vulkan_filter_chain_visit_history(const vulkan_filter_chain_t *chain,
      void (*read)(void *));

/* Immutable, level-zero history storage; its owner survives until the
 * input and every history alias release it. NULL disables borrowing. */
void vulkan_filter_chain_set_history_lease(vulkan_filter_chain_t *chain,
      const struct vulkan_filter_chain_texture *texture, void *owner,
      void (*retain)(void *), void (*release)(void *));

void vulkan_filter_chain_set_input_texture(vulkan_filter_chain_t *chain,
      const struct vulkan_filter_chain_texture *texture);

/* Producer state is borrowed through end_frame. Reset its copies after
 * accepted uploads; NULL keeps the ordinary copy path. */
void vulkan_filter_chain_set_input_texture_history(
      vulkan_filter_chain_t *chain,
      const struct vulkan_filter_chain_texture *texture,
      struct gfx_media_history *history);

/* Whether the chain reads a frame where it lies in a larger image. */
bool vulkan_filter_chain_reads_in_place(vulkan_filter_chain_t *chain);

void vulkan_filter_chain_set_frame_count(vulkan_filter_chain_t *chain,
      uint64_t count);

void vulkan_filter_chain_set_swap_count(vulkan_filter_chain_t *chain,
      uint64_t count);

void vulkan_filter_chain_set_frame_count_period(vulkan_filter_chain_t *chain,
      unsigned pass,
      unsigned period);

void vulkan_filter_chain_set_shader_subframes(vulkan_filter_chain_t *chain,
      uint32_t tot_subframes);

void vulkan_filter_chain_set_current_shader_subframe(vulkan_filter_chain_t *chain,
      uint32_t cur_subframe);

#ifdef VULKAN_ROLLING_SCANLINE_SIMULATION
void vulkan_filter_chain_set_simulate_scanline(vulkan_filter_chain_t *chain,
      bool simulate_scanline);
#endif /* VULKAN_ROLLING_SCANLINE_SIMULATION */

void vulkan_filter_chain_set_frame_direction(vulkan_filter_chain_t *chain,
      int32_t direction);

/* The final pass draws into a pass of @render_pass's format from now
 * on, until VK_NULL_HANDLE or the swapchain's is set: its pipeline for
 * that pass is made the first time, on the calling thread, and kept
 * until the chain's pipelines are made again. False, with the chain's
 * own pipeline set, when it can't be made. */
bool vulkan_filter_chain_set_final_target(vulkan_filter_chain_t *chain,
      VkRenderPass render_pass);

/* Select an already built target without creating a pipeline. */
bool vulkan_filter_chain_use_final_target(vulkan_filter_chain_t *chain,
      VkRenderPass render_pass);

/* The final pass's pipelines for other targets destroyed, before their
 * render passes are: nothing in flight may still use them */
void vulkan_filter_chain_forget_final_targets(vulkan_filter_chain_t *chain);

/* Cuts the final pass to @scissor, inside its viewport, until NULL is
 * set: a view placed larger than the part of its target it may fill. */
void vulkan_filter_chain_set_scissor(vulkan_filter_chain_t *chain,
      const VkRect2D *scissor);

void vulkan_filter_chain_set_frame_time_delta(vulkan_filter_chain_t *chain,
      uint32_t time_delta);

void vulkan_filter_chain_set_original_fps(vulkan_filter_chain_t *chain,
      float fps);

void vulkan_filter_chain_set_rotation(vulkan_filter_chain_t *chain,
      uint32_t rot);

void vulkan_filter_chain_set_core_aspect(vulkan_filter_chain_t *chain,
      float coreaspect);

void vulkan_filter_chain_set_core_aspect_rot(vulkan_filter_chain_t *chain,
      float coreaspectrot);

#ifdef VULKAN_HDR_SWAPCHAIN
void vulkan_filter_chain_set_hdr_mode(vulkan_filter_chain_t *chain,
      unsigned hdr_mode);

void vulkan_filter_chain_set_peak_nits(vulkan_filter_chain_t *chain,
      float peak_nits);

void vulkan_filter_chain_set_paper_white_nits(vulkan_filter_chain_t *chain,
      float paper_white_nits);


void vulkan_filter_chain_set_expand_gamut(vulkan_filter_chain_t *chain,
      unsigned expand_gamut);

void vulkan_filter_chain_set_scanlines(vulkan_filter_chain_t *chain,
      float scanlines);

void vulkan_filter_chain_set_subpixel_layout(vulkan_filter_chain_t *chain,
      unsigned subpixel_layout);

void vulkan_filter_chain_set_inverse_tonemap(vulkan_filter_chain_t *chain,
      float inverse_tonemap);

void vulkan_filter_chain_set_hdr10(vulkan_filter_chain_t *chain,
      float hdr10);
#endif /* VULKAN_HDR_SWAPCHAIN */

void vulkan_filter_chain_build_offscreen_passes(vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd, const VkViewport *vp);
void vulkan_filter_chain_build_viewport_pass(vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd, const VkViewport *vp, const float *mvp);
/* The final pass again, into another viewport in the same frame, for a
 * view shown in both eyes. It keeps the first draw's uniforms, and the
 * feedback buffers swap once per frame. */
void vulkan_filter_chain_build_viewport_pass_again(
      vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd, const VkViewport *vp, const float *mvp);
/* Whether a frame's final pass was drawn since the passes were built,
 * for build_viewport_pass_replay to draw again. */
bool vulkan_filter_chain_replay_ready(const vulkan_filter_chain_t *chain);
/* The last frame's final pass, in a later frame and at vp, from what it
 * read then, in place of the offscreen and viewport passes: no other
 * pass runs, the feedback buffers do not swap and the history stays.
 * For a frame shown again, resized or redrawn. */
void vulkan_filter_chain_build_viewport_pass_replay(
      vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd, const VkViewport *vp, const float *mvp);
/* The replay again, into another viewport in the same frame, as
 * build_viewport_pass_again is the frame's final pass again. */
void vulkan_filter_chain_build_viewport_pass_replay_again(
      vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd, const VkViewport *vp, const float *mvp);
void vulkan_filter_chain_end_frame(vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd);

vulkan_filter_chain_t *vulkan_filter_chain_create_default(
      const struct vulkan_filter_chain_create_info *info,
      enum glslang_filter_chain_filter filter);

/* The stock chain's form for drawing a source smaller than it is: the
 * source at its own size into a mipmapped framebuffer, then trilinear
 * into the viewport, whatever the filter setting. SDR only. */
vulkan_filter_chain_t *vulkan_filter_chain_create_shrink(
      const struct vulkan_filter_chain_create_info *info);

vulkan_filter_chain_t *vulkan_filter_chain_create_from_preset(
      const struct vulkan_filter_chain_create_info *info,
      const char *path, enum glslang_filter_chain_filter filter);

struct video_shader *vulkan_filter_chain_get_preset(
      vulkan_filter_chain_t *chain);

bool vulkan_filter_chain_emits_hdr10(vulkan_filter_chain_t *chain);
bool vulkan_filter_chain_emits_hdr16(vulkan_filter_chain_t *chain);

/* ---- Deferred (per-frame) filter chain construction ---- */

/* The scheduled count may include a copy step pruned after reflection.
 * The chain owns @shader from here on whatever is returned; NULL makes
 * none. @last_pass: what is known of its last pass, or NULL to read it. */
vulkan_filter_chain_t *vulkan_filter_chain_create_deferred(
      const struct vulkan_filter_chain_create_info *info,
      struct video_shader *shader,
      const struct glslang_last_pass *last_pass,
      enum glslang_filter_chain_filter filter,
      unsigned *out_num_passes);

/* As vulkan_filter_chain_create_deferred, of a copy of @from's preset: no
 * file is read. @info's beside, if set, is there until this is finalized. */
vulkan_filter_chain_t *vulkan_filter_chain_create_deferred_beside(
      const vulkan_filter_chain_t *from,
      const struct vulkan_filter_chain_create_info *info,
      const struct glslang_last_pass *last_pass,
      enum glslang_filter_chain_filter filter,
      unsigned *out_num_passes);

/* The prepared pass takes the pipeline of the same pass of @from, or with
 * @any of any pass, that has its stages and target, and is then built.
 * False if none has. Neither it nor those of @from that are looked at may
 * be in use on another thread. */
bool vulkan_filter_chain_share_pass(vulkan_filter_chain_t *chain,
      unsigned pass_index, const vulkan_filter_chain_t *from, bool any);

/* The chain, begun without one beside it, shares the LUTs of @from as it
 * is finalized. */
void vulkan_filter_chain_set_beside(vulkan_filter_chain_t *chain,
      vulkan_filter_chain_t *from);

/* As vulkan_filter_chain_create_deferred, from @lent, which the chain
 * only reads and never frees: a pass's parameter not in its list fails
 * the build. */
vulkan_filter_chain_t *vulkan_filter_chain_create_deferred_lent(
      const struct vulkan_filter_chain_create_info *info,
      const struct video_shader *lent,
      const struct glslang_last_pass *last_pass,
      enum glslang_filter_chain_filter filter,
      unsigned *out_num_passes);

/* Pass @pass_index compiled and readied for its pipeline, in pass
 * order, on one thread at a time. */
bool vulkan_filter_chain_prepare_pass(
      vulkan_filter_chain_t *chain,
      unsigned pass_index,
      enum glslang_filter_chain_filter filter,
      void *include_cache);

/* Between the two, of the chain's final pass: it will draw into @info's
 * render pass, not the one the chain was created for. Nothing for any
 * other pass. The count of images stays. */
void vulkan_filter_chain_retarget_unbuilt(
      vulkan_filter_chain_t *chain,
      unsigned pass_index,
      const struct vulkan_filter_chain_swapchain_info *info);

/* The prepared pass's modules and pipeline, on any thread, beside the
 * preparation of later passes and the pipelines of others; every one
 * is in before vulkan_filter_chain_finalize(). */
bool vulkan_filter_chain_build_pipeline(
      vulkan_filter_chain_t *chain,
      unsigned pass_index);

/* A lent chain's LUT files its passes read, decoded once every pass is
 * prepared, on the load's thread, so its finalize reads none. */
bool vulkan_filter_chain_read_luts(vulkan_filter_chain_t *chain);

bool vulkan_filter_chain_finalize(vulkan_filter_chain_t *chain);

RETRO_END_DECLS

#endif
