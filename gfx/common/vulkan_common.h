/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2016-2017 - Hans-Kristian Arntzen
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

#ifndef VULKAN_COMMON_H__
#define VULKAN_COMMON_H__

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../gpu_names.h"
#include <retro_inline.h>

#define VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS    16
#define VULKAN_MAX_DESCRIPTOR_POOL_SIZES        16
#define VULKAN_BUFFER_BLOCK_SIZE                (64 * 1024)

#define VULKAN_MAX_SWAPCHAIN_IMAGES             16
/* Presents whose frame is kept on file for the display's reports; a
 * power of two, and a bit each in a uint32_t */
#define VULKAN_PRESENT_FRAMES                   32

#define VULKAN_DIRTY_DYNAMIC_BIT                0x0001

#ifdef ANDROID
#include <compat/android_native_window.h>
#endif
#include "vksym.h"
#ifdef HAVE_VAAPI
#include "vulkan_drm_identity.h"
#endif

#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include <libretro.h>
#include <libretro_vulkan.h>

#include "../video_defines.h"
#include "../font_driver.h"
#include "../drivers_shader/shader_vulkan.h"
#include "../include/vulkan/vulkan.h"

#ifndef VK_KHR_unified_image_layouts
#define VK_KHR_unified_image_layouts 1
#define VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME "VK_KHR_unified_image_layouts"
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR ((VkStructureType)1000527000)
typedef struct VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR
{
   VkStructureType sType;
   void *pNext;
   VkBool32 unifiedImageLayouts;
   VkBool32 unifiedImageLayoutsVideo;
} VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR;
#endif

#define VULKAN_IMAGE_LAYOUT_TRANSITION_LEVELS(cmd, img, levels, old_layout, new_layout, src_access, dst_access, src_stages, dst_stages, src_queue_family_idx, dst_queue_family_idx) \
{ \
   VkImageMemoryBarrier barrier; \
   barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; \
   barrier.pNext                           = NULL; \
   barrier.srcAccessMask                   = src_access; \
   barrier.dstAccessMask                   = dst_access; \
   barrier.oldLayout                       = old_layout; \
   barrier.newLayout                       = new_layout; \
   barrier.srcQueueFamilyIndex             = src_queue_family_idx; \
   barrier.dstQueueFamilyIndex             = dst_queue_family_idx; \
   barrier.image                           = img; \
   barrier.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT; \
   barrier.subresourceRange.baseMipLevel   = 0; \
   barrier.subresourceRange.levelCount     = levels; \
   barrier.subresourceRange.baseArrayLayer = 0; \
   barrier.subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS; \
   vkCmdPipelineBarrier(cmd, src_stages, dst_stages, 0, 0, NULL, 0, NULL, 1, &barrier); \
}

#define VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, img, old_layout, new_layout, src_access, dst_access, src_stages, dst_stages) VULKAN_IMAGE_LAYOUT_TRANSITION_LEVELS(cmd, img, VK_REMAINING_MIP_LEVELS, old_layout, new_layout, src_access, dst_access, src_stages, dst_stages, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED)

#define VULKAN_SET_UNIFORM_BUFFER(_device, _set, _binding, _buffer, _offset, _range) \
{ \
   VkWriteDescriptorSet write; \
   VkDescriptorBufferInfo buffer_info; \
   buffer_info.buffer         = _buffer; \
   buffer_info.offset         = _offset; \
   buffer_info.range          = _range; \
   write.sType                = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; \
   write.pNext                = NULL; \
   write.dstSet               = _set; \
   write.dstBinding           = _binding; \
   write.dstArrayElement      = 0; \
   write.descriptorCount      = 1; \
   write.descriptorType       = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; \
   write.pImageInfo           = NULL; \
   write.pBufferInfo          = &buffer_info; \
   write.pTexelBufferView     = NULL; \
   vkUpdateDescriptorSets(_device, 1, &write, 0, NULL); \
}

RETRO_BEGIN_DECLS

enum vk_flags
{
   VK_FLAG_VSYNC               = (1 << 0),
   VK_FLAG_KEEP_ASPECT         = (1 << 1),
   VK_FLAG_FULLSCREEN          = (1 << 2),
   VK_FLAG_QUITTING            = (1 << 3),
   VK_FLAG_SHOULD_RESIZE       = (1 << 4),
   VK_FLAG_TRACKER_USE_SCISSOR = (1 << 5),
   VK_FLAG_HW_ENABLE           = (1 << 6),
   VK_FLAG_HW_VALID_SEMAPHORE  = (1 << 7),
   VK_FLAG_MENU_ENABLE         = (1 << 8),
   VK_FLAG_MENU_FULLSCREEN     = (1 << 9),
   VK_FLAG_HDR_SUPPORT         = (1 << 10),
   VK_FLAG_DISPLAY_BLEND       = (1 << 11),
   VK_FLAG_READBACK_PENDING    = (1 << 12),
   VK_FLAG_READBACK_STREAMED   = (1 << 13),
   VK_FLAG_OVERLAY_ENABLE      = (1 << 14),
   VK_FLAG_OVERLAY_FULLSCREEN  = (1 << 15),
   VK_FLAG_SDR_PIPELINE        = (1 << 16),
   /* The core's frames are already PQ-encoded Rec.2020 at absolute
    * luminance (RETRO_PIXEL_FORMAT_HDR10_2101010), so the HDR composition
    * must pass them through rather than encode them again. */
   VK_FLAG_SOURCE_HDR10        = (1 << 17),
   /* A synchronous HDR screenshot read-back is pending: the frame path
    * should copy the HDR backbuffer (not the tone-mapped SDR one) into the
    * HDR readback staging buffer. Distinct from READBACK_PENDING so the two
    * never interfere. */
   VK_FLAG_READBACK_HDR        = (1 << 18),
   /* GPU recording is on: taken from the frame the frontend hands over,
    * so this thread never reads the recording state the main thread
    * writes (video_frame_info_t::gpu_recording). */
   VK_FLAG_GPU_RECORDING       = (1 << 19),
   /* VK_ERROR_DEVICE_LOST was seen and reported to the runloop once;
    * the frames until the reinit fail quietly. */
   VK_FLAG_DEVICE_LOST_REPORTED = (1 << 20),
   /* Held across creating a frame texture to lend the core: it stays in
    * cached system memory, never video memory, because the core and the
    * frontend may read a lent frame back. */
   VK_FLAG_TEXTURE_FOR_LEND     = (1 << 21),
   /* A headset's own context: the window is images nothing presents,
    * and the headset's frame is begun and ended around this one. */
   VK_FLAG_OPEN_XR              = (1 << 22),
   /* Held across creating a texture a compute shader writes */
   VK_FLAG_TEXTURE_FOR_STORAGE  = (1 << 24)
};

enum vk_texture_type
{
   /* We will use the texture as a sampled linear texture. */
   VULKAN_TEXTURE_STREAMED = 0,

   /* We will use the texture as a linear texture, but only
    * for copying to a DYNAMIC texture. */
   VULKAN_TEXTURE_STAGING,

   /* We will use the texture as an optimally tiled texture,
    * and we will update the texture by copying from STAGING
    * textures. */
   VULKAN_TEXTURE_DYNAMIC,

   /* We will upload content once. */
   VULKAN_TEXTURE_STATIC,

   /* We will use the texture for reading back transfers from GPU. */
   VULKAN_TEXTURE_READBACK
};

enum vulkan_wsi_type
{
   VULKAN_WSI_NONE = 0,
   VULKAN_WSI_WAYLAND,
   VULKAN_WSI_MIR,
   VULKAN_WSI_ANDROID,
   VULKAN_WSI_WIN32,
   VULKAN_WSI_XCB,
   VULKAN_WSI_XLIB,
   VULKAN_WSI_DISPLAY,
   VULKAN_WSI_MVK_MACOS,
   VULKAN_WSI_MVK_IOS,
   VULKAN_WSI_SDL3,
   VULKAN_WSI_SWITCH
};

enum vulkan_context_flags
{
   VK_CTX_FLAG_INVALID_SWAPCHAIN            = (1 << 0),
   VK_CTX_FLAG_HDR_ENABLE                   = (1 << 1),
   /* Used by screenshot to get blits with correct colorspace. */
   VK_CTX_FLAG_SWAPCHAIN_IS_SRGB            = (1 << 2),
   VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK = (1 << 3),
   VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN       = (1 << 4),
   /* Whether HDR colorspaces are supported by the instance */
   VK_CTX_FLAG_HDR_SUPPORT                  = (1 << 5),
   /* scRGB mode: RGBA16F swapchain with extended linear sRGB colour space */
   VK_CTX_FLAG_HDR_SCRGB                    = (1 << 6),
   /* The device was made with timeline semaphores, which imported
    * frames are synchronised with */
   VK_CTX_FLAG_TIMELINE_SEMAPHORE           = (1 << 7),
   /* The swapchain was rebuilt because the one before it presented
    * suboptimal, and has not presented optimally since: a suboptimal
    * present from it is the surface's standing answer, not a request
    * to rebuild again. */
   VK_CTX_FLAG_SUBOPTIMAL_REBUILT           = (1 << 8),
   VK_CTX_FLAG_VIDEO_GENERAL                = (1 << 9),
   VK_CTX_FLAG_ANDROID_IMAGES               = (1 << 10),
   VK_CTX_FLAG_DEFERRED_PRESENT             = (1 << 11),
   VK_CTX_FLAG_FRAME_SLOT_PENDING           = (1 << 12),
   /* The surface makes no swapchain whose images can be sampled (v3dv
    * on VK_KHR_display): they are only drawn in and copied. */
   VK_CTX_FLAG_SWAPCHAIN_UNSAMPLED          = (1 << 13)
};

enum gfx_ctx_vulkan_data_flags
{
   /* If set, prefer a path where we use
    * semaphores instead of fences for vkAcquireNextImageKHR.
    * Helps workaround certain performance issues on some drivers. */
   VK_DATA_FLAG_USE_WSI_SEMAPHORE       = (1 << 0),
   VK_DATA_FLAG_NEED_NEW_SWAPCHAIN      = (1 << 1),
   VK_DATA_FLAG_CREATED_NEW_SWAPCHAIN   = (1 << 2),
   VK_DATA_FLAG_EMULATE_MAILBOX         = (1 << 3),
   VK_DATA_FLAG_EMULATING_MAILBOX       = (1 << 4),
   /* Used to check if we need to use mailbox emulation or not.
    * Only relevant on Windows for now. */
   VK_DATA_FLAG_FULLSCREEN              = (1 << 5),
   /* Destroy drops the context even under VIDEO_FLAG_CACHE_CONTEXT. */
   VK_DATA_FLAG_DROP_CONTEXT            = (1 << 6)
};

enum vk_texture_flags
{
   VK_TEX_FLAG_DEFAULT_SMOOTH               = (1 << 0),
   VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT = (1 << 1),
   VK_TEX_FLAG_MIPMAP                       = (1 << 2),
   /* Streamed texture in device-local host-visible memory: written by
    * the CPU, never read by it. */
   VK_TEX_FLAG_BAR_MAPPED                   = (1 << 3),
   VK_TEX_FLAG_RETAIN_HANDLE                = (1 << 4)
};

/* The settings a swapchain is made from.  The thread that draws can
 * make one (a lost swapchain is remade on the next acquire), so it is
 * made from this copy: seeded when the context is made, and taken
 * from each frame after that, never read from the settings there. */
typedef struct vulkan_swapchain_settings
{
   float    display_peak;        /* nits; 0 for the fixed metadata  */
   unsigned hdr_mode;
   unsigned bit_depth;           /* video_swapchain_bit_depth       */
   unsigned max_images;
   unsigned fse_negotiation;
   bool     vsync;
   bool     adaptive_vsync;
   bool     windowed_fullscreen;
   bool     dxgi_present;
   bool     skip_late_frames;
} vulkan_swapchain_settings_t;

typedef struct vulkan_context
{
   slock_t *queue_lock;
   retro_vulkan_destroy_device_t destroy_device;   /* ptr alignment */
   /* Headset output, or NULL. Always present, like debug_callback: every
    * translation unit that includes this header shares the layout. */
   struct vulkan_openxr *xr;
   struct vulkan_session_key *session_instance_key;
   struct vulkan_session_key *session_device_key;
   struct vulkan_upscaler *session_upscaler;
   char *session_upscaler_dir;
   struct vulkan_upscaler_instance *upscaler_instance_owner;
   struct vulkan_upscaler_device *upscaler_device_owner;

   VkInstance instance;
   VkPhysicalDevice gpu;
   VkDevice device;
   VkQueue queue;

   VkPhysicalDeviceProperties gpu_properties;
   VkPhysicalDeviceMemoryProperties memory_properties;
   VkInstance properties2_instance;
   uint32_t instance_api_version;
#ifdef HAVE_VAAPI
   vulkan_drm_identity_t drm_identity;
   bool instance_properties2;
   bool prime_import_device;
#endif
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   unsigned android_sampler_descriptors;
   bool android_legacy_descriptor_budget;
#endif

   VkPresentModeKHR present_modes[16];
   /* Whether the surface offers FIFO_RELAXED, which is what the
    * context drivers answer GFX_CTX_FLAGS_ADAPTIVE_VSYNC from. Settled
    * where the swapchain is created and read through an acquire: the
    * array above is rewritten by the thread that draws, while the main
    * thread is the one asking. */
   retro_atomic_int_t supports_adaptive_vsync;
   /* Swapchains made and thrown away without a frame ever reaching the
    * display: says the chosen GPU cannot present here, which no Vulkan
    * query reports in advance. */
   unsigned swapchain_never_presented;
   /* The device in use, as the GPU list numbers it */
   int gpu_index;
   bool swapchain_external;
   VkImage swapchain_images[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkFence swapchain_fences[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkFormat swapchain_format;
#ifdef VULKAN_HDR_SWAPCHAIN
   VkColorSpaceKHR swapchain_colour_space;
#endif /* VULKAN_HDR_SWAPCHAIN */

   VkSemaphore swapchain_semaphores[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkSemaphore swapchain_acquire_semaphore;
   /* Acquire semaphores not in use: one per frame in flight, one
    * for the current acquire, and up to VULKAN_MAX_SWAPCHAIN_IMAGES
    * stale ones (below) - all of them can be recycled at once. */
   VkSemaphore swapchain_recycled_semaphores[2 * VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   /* The acquire semaphores each frame's submission waits on: its
    * own acquire plus any stale ones it drained (see
    * swapchain_stale_acquire_semaphores). Recycled once that frame's
    * fence has signalled. */
   VkSemaphore swapchain_wait_semaphores[VULKAN_MAX_SWAPCHAIN_IMAGES][VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   unsigned    swapchain_num_wait_semaphores[VULKAN_MAX_SWAPCHAIN_IMAGES];
   /* Acquire semaphores whose acquire happened but whose frame never
    * submitted - so their signal is still pending, and they can be
    * neither reused for an acquire nor destroyed. The next submission
    * waits on them alongside its own acquire, which consumes the
    * signal, and they recycle with that frame. Before, each one
    * drained the whole device to be destroyed. */
   VkSemaphore swapchain_stale_acquire_semaphores[VULKAN_MAX_SWAPCHAIN_IMAGES];
   unsigned    num_stale_acquire_semaphores;
   /* Fence an empty submission on the queue signals, taken behind
    * the presents when a swapchain is rebuilt or torn down: a present
    * is a queue operation that vkQueuePresentKHR returns ahead of, its
    * wait on the frame's swapchain semaphore is not covered by any
    * frame fence, and the semaphore and the swapchain must outlive it.
    * Nothing per frame. See vulkan_context_wait_frames(). */
   VkFence     present_fence;

   /* Only used under VULKAN_DEBUG, but always present: this struct
    * is shared by every TU that includes this header, and a member
    * that exists in some builds of it and not others shifts every
    * field after it - a debug and a non-debug object linked together
    * disagreed on graphics_queue_index. VK_NULL_HANDLE otherwise. */
   VkDebugUtilsMessengerEXT debug_callback;
   uint32_t graphics_queue_index;
   uint32_t num_swapchain_images;
   uint32_t current_swapchain_index;
   uint32_t current_frame_index;

   unsigned swapchain_dims;      /* VIDEO_SCALE_PACK */
   unsigned num_recycled_acquire_semaphores;
   vulkan_swapchain_settings_t swapchain_settings;
   /* Present mode the current swapchain was created with; compared
    * against the mode a new swap_interval resolves to so a request
    * that would not change the swapchain does not recreate it. */
   VkPresentModeKHR swapchain_present_mode;

   uint16_t flags;
   int8_t swap_interval;

   bool swapchain_fences_signalled[VULKAN_MAX_SWAPCHAIN_IMAGES];
   /* A present was queued since present_fence was last waited on. */
   bool present_pending;
   /* Hardware video decode (vulkan_video_decode.c), where the device
    * was made with it: the family of the video decode queues, and the
    * family and first index of as many transfer queues beside them,
    * which decoded pictures are copied out on. One of each per stream
    * decoding at once; video_lanes 0 when there are none. */
   uint32_t video_decode_family;
   uint32_t video_xfer_family;
   uint32_t video_xfer_first;
   uint32_t video_lanes;
   uint32_t video_codec_operations;
   uint32_t recording_family;
   uint32_t recording_queue_index;
   bool recording_device;
   bool recording_storage_images;
   bool recording_hevc;
} vulkan_context_t;

/* The acquire thread behind emulated mailbox, and the thread that
 * presents. There is no lock between them: three words, each written
 * by one side and taken by the other, and an eventcount each way.
 *
 *   request   the presenting thread wants an image; the acquire
 *             thread takes it (exchange) and acquires
 *   acquired  the acquire thread has an answer; result and index were
 *             written before it was raised, and are not written again
 *             until the presenting thread has lowered it and asked
 *             again
 *   dead      teardown
 */
struct vulkan_emulated_mailbox
{
   sthread_t *thread;
   VkDevice device;              /* ptr alignment */
   VkSwapchainKHR swapchain;     /* ptr alignment */
   /* Every wait this object makes, from the display's rate; sampled at
    * init so the thread never reads video state. */
   int64_t timeout_us;

   retro_eventcount_t work;      /* the acquire thread sleeps: request, dead */
   retro_eventcount_t answered;  /* the presenting thread sleeps: acquired */
   retro_atomic_int_t request;
   retro_atomic_int_t acquired;
   retro_atomic_int_t dead;

   unsigned index;
   VkResult result;              /* enum alignment */
   /* The presenting thread only: a request is out and its answer has
    * not been taken yet. */
   bool has_pending_request;
};

/* VK_NV_low_latency2 (NVIDIA Reflex) on the native swapchain, behind
 * the driver_pacing_* pokes. The mode is a property of one swapchain:
 * a replacement starts from nothing, and @swapchain records which one
 * the mode was set on so a sleep or a marker never names an obsolete
 * one. Each content frame's present is followed by one sleep that
 * signals @semaphore, a timeline semaphore of the device, to the
 * frame's identity; the frame loop waits for the identity of the frame
 * it last handed over. @frame_id is the identity the presenter is on
 * and @stage how far its markers have gone: 1 its render submission
 * began, 2 it was presented (any present after that is out of band:
 * a repeat, a dark frame, a sub-frame, the same frame again).
 *
 * The presenter's thread owns everything above; under the threaded
 * wrapper the frame loop is another thread, and what crosses is
 * lock-free: @want and @answer carry the mode request and the answer
 * the presenter gave it; @pub_gen and @pub_table publish the swapchain
 * the mode is on for the frame loop's own markers, written only while
 * that thread is seen out of a call (@in_call), and @retired keeps a
 * replaced swapchain alive until it is (vulkan_low_latency_mark_main). @failed latches
 * on a backend error, or on sleeps the driver stopped signalling,
 * until the mode is asked for again; the semaphore is then left to the
 * device. */
/* VK_AMD_anti_lag postdates the tree's Vulkan headers; the types it
 * uses are the registry's, declared here when the headers lack them */
#ifndef VK_AMD_anti_lag
#define VK_AMD_ANTI_LAG_EXTENSION_NAME "VK_AMD_anti_lag"
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ANTI_LAG_FEATURES_AMD ((VkStructureType)1000476000)
#define VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD                     ((VkStructureType)1000476001)
#define VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD        ((VkStructureType)1000476002)
typedef enum VkAntiLagModeAMD
{
   VK_ANTI_LAG_MODE_DRIVER_CONTROL_AMD = 0,
   VK_ANTI_LAG_MODE_ON_AMD             = 1,
   VK_ANTI_LAG_MODE_OFF_AMD            = 2,
   VK_ANTI_LAG_MODE_MAX_ENUM_AMD       = 0x7FFFFFFF
} VkAntiLagModeAMD;
typedef enum VkAntiLagStageAMD
{
   VK_ANTI_LAG_STAGE_INPUT_AMD    = 0,
   VK_ANTI_LAG_STAGE_PRESENT_AMD  = 1,
   VK_ANTI_LAG_STAGE_MAX_ENUM_AMD = 0x7FFFFFFF
} VkAntiLagStageAMD;
typedef struct VkPhysicalDeviceAntiLagFeaturesAMD
{
   VkStructureType sType;
   void           *pNext;
   VkBool32        antiLag;
} VkPhysicalDeviceAntiLagFeaturesAMD;
typedef struct VkAntiLagPresentationInfoAMD
{
   VkStructureType   sType;
   void             *pNext;
   VkAntiLagStageAMD stage;
   uint64_t          frameIndex;
} VkAntiLagPresentationInfoAMD;
typedef struct VkAntiLagDataAMD
{
   VkStructureType                     sType;
   const void                         *pNext;
   VkAntiLagModeAMD                    mode;
   uint32_t                            maxFPS;
   const VkAntiLagPresentationInfoAMD *pPresentationInfo;
} VkAntiLagDataAMD;
typedef void (VKAPI_PTR *PFN_vkAntiLagUpdateAMD)(VkDevice device,
      const VkAntiLagDataAMD *pData);
#endif

#if defined(_WIN32) && !defined(__WINRT__)
#include "d3d_driver_pacing.h"
#define VULKAN_DXGI_PACING
#endif

typedef struct vulkan_low_latency
{
   uint64_t frame_id;
   uint64_t sleep_value;
   VkSemaphore semaphore;        /* 64-bit handle */
   VkSwapchainKHR swapchain;     /* 64-bit handle */
   VkSwapchainKHR pub_table[2];
   VkSwapchainKHR pub_pending;
   VkSwapchainKHR retired[4];
   PFN_vkVoidFunction set_sleep_mode;
   PFN_vkVoidFunction sleep;
   PFN_vkVoidFunction set_marker;
   PFN_vkVoidFunction wait_semaphores;
   /* VK_AMD_anti_lag, where the device has it and not the above: the
    * frame loop's INPUT update is the hold, the presenter's PRESENT
    * update names the same frame. Device-wide, no swapchain, so the
    * mode crosses threads as @amd_mode alone. */
   PFN_vkVoidFunction anti_lag_update;
   retro_atomic_size_t pub_gen;
   retro_atomic_int_t want;
   retro_atomic_int_t answer;
   retro_atomic_int_t in_call;
   retro_atomic_int_t stalled;   /* the frame loop gave up waiting */
   retro_atomic_int_t amd_mode;  /* enum video_driver_pacing_mode in effect */
   retro_atomic_int_t amd_max_fps; /* the frame limit, from the presenter */
   uint32_t min_interval_us;
   uint32_t spec_version;
   unsigned num_retired;
   unsigned timeouts;
   uint8_t mode;        /* enum video_driver_pacing_mode set on @swapchain */
   uint8_t stage;
   bool supported;
   bool failed;
   bool publish_pending;
   bool anti_lag;        /* VK_AMD_anti_lag and its feature are on */
   bool anti_lag_ext;    /* the extension is in the device's list */
   /* The device is a core's, made without RetroArch's list (an older
    * negotiation interface, or the core's own) */
   bool core_device;
   bool noted;           /* this device's extensions were seen */
#ifdef VULKAN_DXGI_PACING
   /* Presented through DXGI: Reflex through NVAPI on the D3D12 device
    * that presents, the presenter's to set as the native path's mode
    * is. @dxgi_pub is the device the frame loop sleeps and marks on
    * while the mode is in effect there, 0 otherwise; every device it
    * has been is referenced in @dxgi_held until the context goes. */
   d3d_driver_pacing_t dxgi;
   void *dxgi_held[4];
   unsigned dxgi_num_held;
   retro_atomic_size_t dxgi_pub;
#endif
} vulkan_low_latency_t;

typedef struct gfx_ctx_vulkan_data
{
   struct gfx_gpu_names *gpu_list;
   vulkan_context_t context;
   vulkan_low_latency_t low_latency;
   VkSurfaceKHR vk_surface;      /* ptr alignment */
   VkSwapchainKHR swapchain;     /* ptr alignment */
   struct vulkan_emulated_mailbox mailbox;
   void *dxgi_presenter;
   void *dxgi_window;
   bool dxgi_failed;
   uint8_t flags;
   enum vulkan_wsi_type wsi_type;
   bool fse_supported;
   /* Set once VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT has
    * been acquired on the current swapchain, so it is released before
    * that swapchain is destroyed. */
   bool fse_acquired;
   /* PFN_vkVoidFunction rather than the extension's own typedefs: this
    * header is included by every Vulkan context and by shader_vulkan.c,
    * most of which never see vulkan_win32.h. Cast at the call site. */
   PFN_vkVoidFunction fse_acquire;
   PFN_vkVoidFunction fse_release;
   /* VK_GOOGLE_display_timing, when the device has it: each present
    * carries a present ID and the driver reports when it actually
    * reached the display, on the platform's monotonic clock. The
    * reports come late and several at a time, so each present is filed
    * under the frame it showed (present_frame, which the video driver
    * counts) and the report kept is of a frame's first present: two of
    * them are then a whole number of frames apart, whatever else was
    * presented in between.
    *
    * A present carries an ID only while the reports are read: timing
    * one is work for the driver, so each read pays for the next
    * VULKAN_PRESENT_FRAMES presents (display_timing_asked). */
   retro_time_t display_timed_at;
   PFN_vkVoidFunction display_timing_query;
   uint32_t present_frames[VULKAN_PRESENT_FRAMES];
   uint32_t present_id;
   uint32_t present_frame;
   uint32_t display_timed_frame;
   /* The frame of the last present, with an ID or not, and a bit per
    * present_frames entry: set for a frame's first present. */
   uint32_t presented_frame;
   uint32_t present_first;
   uint8_t display_timing_asked;
   bool display_timing_supported;
#ifdef __APPLE__
   /* Bound on the acquire fence wait, from the display's rate. */
   int64_t acquire_timeout_us;
#endif
   /* Skip Late Frames: on, the mailbox thread waits out a late image. */
   video_late_wait_t late;
#ifdef HAVE_OPENXR
   /* A headset's own context (the Quest's): OpenXR starts whatever
    * Headset Output says, and a failure falls through to the flat
    * context instead of rebuilding video. */
   bool openxr_headset;
#endif
#ifdef VULKAN_HDR_SWAPCHAIN
   /* Loaded from VK_EXT_hdr_metadata when that optional device extension is
    * present; NULL otherwise. Used to signal SMPTE-2086 mastering-display
    * metadata to the compositor after (re)creating an HDR swapchain. */
   PFN_vkSetHdrMetadataEXT set_hdr_metadata;
   /* The HDR fallback last warned of, (asked << 2) | made; 0 for none. */
   uint8_t hdr_fallback_warned;
   /* vulkan_hdr_surface_serves() of the swapchain; 0 for none known. */
   uint8_t hdr_serves;
   /* vulkan_hdr_surface_outcome() of the swapchain */
   unsigned hdr_outcome;
#endif
} gfx_ctx_vulkan_data_t;

static INLINE bool vulkan_has_swapchain(const gfx_ctx_vulkan_data_t *vk)
{
   return vk->swapchain != VK_NULL_HANDLE || vk->context.swapchain_external;
}

static INLINE VkImageLayout vulkan_swapchain_layout(const vulkan_context_t *ctx)
{
   return ctx->swapchain_external ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
}


struct vulkan_display_surface_info
{
   unsigned dims;                /* VIDEO_SCALE_PACK; 0 for the largest mode */
   unsigned monitor_index;
   unsigned refresh_rate_x1000;
};

struct vk_buffer
{
   VkDeviceSize size;      /* uint64_t alignment */
   void *mapped;
   VkBuffer buffer;        /* ptr alignment */
   VkDeviceMemory memory;  /* ptr alignment */
};

struct vk_buffer_node
{
   struct vk_buffer buffer;      /* uint64_t alignment */
   struct vk_buffer_node *next;
};

struct vk_buffer_chain
{
   VkDeviceSize block_size; /* uint64_t alignment */
   VkDeviceSize alignment;  /* uint64_t alignment */
   VkDeviceSize offset;     /* uint64_t alignment */
   struct vk_buffer_node *head;
   struct vk_buffer_node *current;
   VkBufferUsageFlags usage; /* uint32_t alignment */
};

struct vk_buffer_range
{
   VkDeviceSize offset; /* uint64_t alignment */
   uint8_t *data;
   VkBuffer buffer;     /* ptr alignment */
};

struct vk_descriptor_pool
{
   struct vk_descriptor_pool *next;
   VkDescriptorPool pool; /* ptr alignment */
   VkDescriptorSet sets[VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS]; /* ptr alignment */
};

struct vk_descriptor_manager
{
   struct vk_descriptor_pool *head;
   struct vk_descriptor_pool *current;
   VkDescriptorSetLayout set_layout; /* ptr alignment */
   VkDescriptorPoolSize sizes[VULKAN_MAX_DESCRIPTOR_POOL_SIZES]; /* uint32_t alignment */
   unsigned count;
   unsigned num_sizes;
};

uint32_t vulkan_find_memory_type(
      const VkPhysicalDeviceMemoryProperties *mem_props,
      uint32_t device_reqs, uint32_t host_reqs);

/* Signals @fence once the work already on @queue is done: an empty
 * batch, not a NULL one, as layers such as OptiScaler refuse a NULL
 * pSubmits. The caller holds the queue lock. */
VkResult vulkan_queue_signal_fence(VkQueue queue, VkFence fence);

/* Allocates alloc->allocationSize for a buffer the CPU only writes and
 * the GPU reads. alloc->memoryTypeIndex is the caller's host-visible
 * choice; it is used as given unless the device maps all of its memory
 * host-visible (resizable BAR, unified memory), where the device-local
 * host-visible coherent type is tried first. */
VkResult vulkan_allocate_cpu_write_memory(VkDevice device,
      const VkPhysicalDeviceMemoryProperties *mem_props,
      uint32_t type_bits, const VkMemoryAllocateInfo *alloc,
      VkDeviceMemory *memory);

uint32_t vulkan_find_memory_type_fallback(
      const VkPhysicalDeviceMemoryProperties *mem_props,
      uint32_t device_reqs, uint32_t host_reqs_first,
      uint32_t host_reqs_second);

void vulkan_debug_mark_buffer(VkDevice device, VkBuffer buffer);

bool vulkan_context_init(gfx_ctx_vulkan_data_t *vk,
      enum vulkan_wsi_type type);

#ifdef HAVE_OPENXR
bool vulkan_context_init_headless_device(gfx_ctx_vulkan_data_t *vk);
#endif
#if defined(HAVE_OPENXR) && defined(ANDROID)
bool vulkan_context_create_android_surface(gfx_ctx_vulkan_data_t *vk,
   void *window);
void vulkan_context_advance_frame(gfx_ctx_vulkan_data_t *vk);
/* Waits on the frame fences, not the device: no queue lock needed. */
void vulkan_context_finish_frames(gfx_ctx_vulkan_data_t *vk);
#endif

#ifdef __APPLE__
/* Returns the version string of the MoltenVK implementation in use,
 * captured at Vulkan context creation. Returns an empty string if no
 * Vulkan context has been initialized yet, or if its driver is not
 * MoltenVK. */
const char *vulkan_get_moltenvk_version(void);
#endif

void vulkan_context_destroy(gfx_ctx_vulkan_data_t *vk,
      bool destroy_surface);

/* After all video drivers have stopped, including a non-Vulkan one. */
void vulkan_context_session_cache_free(void);
/* Keep native NGX from keep_dir until its replacement is ready.
 * NULL retires all cached sessions. Returns whether a session remains. */
bool vulkan_context_session_cache_prune(const char *keep_dir);

bool vulkan_surface_create(gfx_ctx_vulkan_data_t *vk,
      enum vulkan_wsi_type type,
      void *display, void *surface,
      unsigned dims, int8_t swap_interval);

bool vulkan_surface_destroy(gfx_ctx_vulkan_data_t *vk);

void vulkan_present(gfx_ctx_vulkan_data_t *vk, unsigned index);

retro_time_t vulkan_last_present_time(gfx_ctx_vulkan_data_t *vk,
      uint32_t *frame);

/* The context driver hands the video driver &data->vk.context and keeps
 * the swapchain beside it; every context embeds gfx_ctx_vulkan_data_t
 * that way, so the owner is recoverable from the pointer the driver
 * holds. Used by the driver for the timing query, which needs the
 * swapchain handle. */
#define VULKAN_CTX_DATA_FROM_CONTEXT(ctx) \
   ((gfx_ctx_vulkan_data_t*)((char*)(ctx) - offsetof(gfx_ctx_vulkan_data_t, context)))

void vulkan_acquire_next_image(gfx_ctx_vulkan_data_t *vk);
/* Poll the next offscreen frame slot after a deferred present; never waits. */
bool vulkan_context_continue_frame(gfx_ctx_vulkan_data_t *vk);

/* Takes the acquire semaphore of the current frame, if one was
 * acquired, and every stale one, into sems[] and stages[] (each with
 * room for VULKAN_MAX_SWAPCHAIN_IMAGES + 1 entries) for a submission
 * that will wait on them, records them against frame_index so they
 * recycle with its fence, and returns how many it added. stage is the
 * wait stage for all of them. */
unsigned vulkan_context_take_acquire_waits(struct vulkan_context *ctx,
      unsigned frame_index, VkSemaphore *sems,
      VkPipelineStageFlags *stages, VkPipelineStageFlags stage);

/* dims is the size wanted, VIDEO_SCALE_PACK'd; used where the surface
 * leaves the extent to the swapchain. */
bool vulkan_create_swapchain(gfx_ctx_vulkan_data_t *vk,
      unsigned dims, int8_t swap_interval);

/* The low-latency release, behind the video driver's driver_pacing_*
 * pokes (gfx/video_driver.h says what each does and answers). The
 * three below are the frame loop's, safe from a thread other than the
 * presenter's; the rest run on the presenter's thread. */
unsigned vulkan_low_latency_set(gfx_ctx_vulkan_data_t *vk, unsigned mode);
bool vulkan_low_latency_wait(gfx_ctx_vulkan_data_t *vk,
      uint64_t frame_id, uint64_t next_id, unsigned max_wait_us);
void vulkan_low_latency_mark_main(gfx_ctx_vulkan_data_t *vk,
      uint64_t frame_id, unsigned marker);
/* The driver's frame begins, with the frame's identity and interval
 * from its info: applies a mode the frame loop asked for, takes the
 * identity, and says the frame's simulation ended and its render
 * submission began, once per identity. */
void vulkan_low_latency_frame_begin(gfx_ctx_vulkan_data_t *vk,
      uint64_t frame_id, unsigned min_interval_us);
/* Around every present of the swapchain: the released frame's own
 * present gets its markers and the sleep that follows; any other is
 * marked out of band on the same identity. */
void vulkan_low_latency_present_begin(gfx_ctx_vulkan_data_t *vk);
void vulkan_low_latency_present_end(gfx_ctx_vulkan_data_t *vk);
/* A swapchain goes: destroyed now, or once the frame loop is seen out
 * of a marker call that may name it. Every swapchain destroy of the
 * context goes through here. */
void vulkan_low_latency_retire(gfx_ctx_vulkan_data_t *vk,
      VkSwapchainKHR swapchain);

#ifdef HAVE_VIDEO_WINDOWS
#define VULKAN_OUTPUT_RETIRED_MAX 2

/* A swapchain an output let go of, destroyed once its fence shows that
 * the frames that drew into it and its presents have run */
struct vulkan_output_retired
{
   VkSwapchainKHR swapchain;     /* ptr alignment */
   VkImageView views[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkFramebuffer framebuffers[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkSemaphore semaphores[VULKAN_MAX_SWAPCHAIN_IMAGES];
   /* Made with the output; signalled by an empty submission queued
    * behind its last present */
   VkFence fence;
   unsigned num_images;
   bool pending;
};

enum vulkan_output_flags
{
   /* images[index] is acquired and not yet presented */
   VK_OUTPUT_FLAG_ACQUIRED           = (1 << 0),
   /* and acquire_fence has signalled: the image is free to draw into */
   VK_OUTPUT_FLAG_READY              = (1 << 1),
   /* acquire_fence went to an acquire and needs a reset before the next */
   VK_OUTPUT_FLAG_FENCE_USED         = (1 << 2),
   /* out of date or suboptimal: remade at the next chance */
   VK_OUTPUT_FLAG_RECREATE           = (1 << 3),
   /* remade for a suboptimal present; another suboptimal one is kept */
   VK_OUTPUT_FLAG_SUBOPTIMAL_REBUILT = (1 << 4),
   /* the surface is gone, or no swapchain can be made for it */
   VK_OUTPUT_FLAG_LOST               = (1 << 5),
   /* teardown gave up on acquire_fence, which may still be signalled:
    * it is left, never destroyed */
   VK_OUTPUT_FLAG_FENCE_PENDING      = (1 << 6),
   /* made again since the caller last took hdr_outcome */
   VK_OUTPUT_FLAG_OUTCOME            = (1 << 7)
};

/* vulkan_output_t::hdr_listed */
#define VULKAN_OUTPUT_LISTS_HDR10 1
#define VULKAN_OUTPUT_LISTS_SCRGB 2

/* The caller's render pass for a swapchain in @format, VK_NULL_HANDLE
 * for none */
typedef VkRenderPass (*vulkan_output_pass_t)(void *data, VkFormat format);

/* A second presentable surface on the context's device and queue, with
 * a swapchain of its own. The driver draws into it in the frame's own
 * submission, which signals semaphores[index], and presents it after.
 * Nothing here waits in a frame: the acquire takes no time, its fence
 * is polled, and a swapchain let go of is destroyed once a fence says
 * its work is done. */
typedef struct vulkan_output
{
   vulkan_context_t *owner;      /* borrowed: instance, device, queue */
   /* Set by the caller before create */
   vulkan_output_pass_t pass_for;
   void *pass_data;
#ifdef VULKAN_HDR_SWAPCHAIN
   /* Sends an HDR10 swapchain's metadata; NULL where the main window's
    * gets none */
   PFN_vkSetHdrMetadataEXT set_hdr_metadata;
#endif
   VkSurfaceKHR surface;
   VkSwapchainKHR swapchain;
   /* pass_for's answer for format: the framebuffers are made for it */
   VkRenderPass render_pass;
   VkFence acquire_fence;
   VkImage images[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkImageView views[VULKAN_MAX_SWAPCHAIN_IMAGES];
   VkFramebuffer framebuffers[VULKAN_MAX_SWAPCHAIN_IMAGES];
   /* Signalled by the submission that drew image i, waited by its
    * present */
   VkSemaphore semaphores[VULKAN_MAX_SWAPCHAIN_IMAGES];
   struct vulkan_output_retired retired[VULKAN_OUTPUT_RETIRED_MAX];
   VkFormat format;
   VkColorSpaceKHR color_space;
   VkPresentModeKHR present_mode;
   unsigned num_images;
   unsigned index;
   unsigned dims;                /* VIDEO_SCALE_PACK of the extent */
   unsigned flags;               /* VK_OUTPUT_FLAG_* */
#ifdef VULKAN_HDR_SWAPCHAIN
   /* The display's peak for the metadata, set by the caller; 0 for
    * 1000 nits */
   float peak_nits;
   /* The HDR mode its display asks for, set by the caller: 0 SDR,
    * 1 HDR10, 2 scRGB */
   unsigned hdr_mode_wanted;
   /* The video_hdr_outcome_table() word of the swapchain last made */
   unsigned hdr_outcome;
   /* VULKAN_OUTPUT_LISTS_*: the HDR pairs the surface listed when the
    * swapchain was last made */
   uint8_t hdr_listed;
   /* Set by create: the WSI tells an SDR display from a missing HDR
    * path */
   bool sdr_known;
#endif
   /* The main window's 10-bit SDR option, set by the caller */
   bool sdr_10bit;
} vulkan_output_t;

/* @output's surface, from @display and @surface as
 * vulkan_surface_create() takes them, and a swapchain of @dims (or of
 * the surface's own extent): in the HDR mode hdr_mode_wanted asks,
 * else the other one, where the surface lists it; else in SDR, in
 * @owner's swapchain format when @owner's output is SDR. MAILBOX
 * where the surface offers it, else FIFO. @output is zeroed by the
 * caller, with pass_for, pass_data, set_hdr_metadata, peak_nits,
 * hdr_mode_wanted and sdr_10bit set. False when it can't be made;
 * retire still frees what was. */
bool vulkan_output_create(vulkan_output_t *output,
      vulkan_context_t *owner, enum vulkan_wsi_type type,
      void *display, void *surface, unsigned dims);

/* A new swapchain at @dims, the old one retired behind a fence, with
 * its metadata sent when it is HDR10. False while it can't be yet (an
 * acquire still pending, both retired slots busy, a zero extent), and
 * with VK_OUTPUT_FLAG_LOST when it can't be. */
bool vulkan_output_resize(vulkan_output_t *output, unsigned dims);

/* True when images[index] is free to draw into. Never waits: an image
 * whose fence has not signalled is kept for the next call, and out of
 * date remakes the swapchain and tries once more. */
bool vulkan_output_acquire(vulkan_output_t *output);

/* Presents images[index] behind semaphores[index]. Never waits. Out of
 * date, or suboptimal once, remakes the swapchain. False with
 * VK_OUTPUT_FLAG_LOST when the surface is gone. */
bool vulkan_output_present(vulkan_output_t *output);

/* Lets go of everything, the surface last: true once all of it is
 * destroyed. Never waits; call it again on a later frame until true. */
bool vulkan_output_retire(vulkan_output_t *output);

/* The driver's teardown only, after its own submissions: waits for
 * what retire waits on, so that the next vulkan_output_retire() returns
 * true. An acquire never answered is waited on for a bound. */
void vulkan_output_finish(vulkan_output_t *output);
#endif

void vulkan_debug_mark_image(VkDevice device, VkImage image);
void vulkan_debug_mark_memory(VkDevice device, VkDeviceMemory memory);

#ifdef VULKAN_HDR_SWAPCHAIN
bool vulkan_is_hdr10_format(VkFormat format);

/* Warns once per driver init or change of outcome that the main
 * surface makes HDR mode @asked as @made */
void vulkan_hdr_fallback_warn(gfx_ctx_vulkan_data_t *vk,
      unsigned asked, unsigned made);

/* @vk's device's vkSetHdrMetadataEXT where it may be called, else NULL:
 * for any of its swapchains, each sending it only in HDR10 */
PFN_vkSetHdrMetadataEXT vulkan_hdr_metadata_device_entry(
      const gfx_ctx_vulkan_data_t *vk);

/* @vk's vkSetHdrMetadataEXT where its HDR10 swapchain takes metadata,
 * else NULL */
PFN_vkSetHdrMetadataEXT vulkan_hdr_metadata_entry(
      const gfx_ctx_vulkan_data_t *vk);

/* SMPTE-2086 metadata for an HDR10 @swapchain, with @peak_nits (1000
 * when 0) as the mastering display's peak and the content's light
 * levels */
void vulkan_hdr_metadata_send(PFN_vkSetHdrMetadataEXT set_hdr_metadata,
      VkDevice device, VkSwapchainKHR swapchain, float peak_nits);
#endif /* VULKAN_HDR_SWAPCHAIN */

RETRO_END_DECLS

#endif
