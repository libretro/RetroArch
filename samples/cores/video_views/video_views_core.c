/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

/* Core for checking RetroArch's view presentation: it sends a view map
 * (RETRO_ENVIRONMENT_SET_VIDEO_VIEWS), draws every view in its own solid
 * colour with a white marker at its top-left corner, follows
 * RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, and logs where touches land
 * in the packed frame. It sends its map even without
 * RETRO_VIDEO_VIEWS_STATUS_PRESENTS, so the frontend's answer there is
 * logged too. It draws in software, or with the video_views_test_hw
 * option through a GL core context, with either origin, or a
 * compatibility one (gl_compat, which the gl driver takes), or a GLES 3
 * one (gles3, which the gl driver takes on Android), into Vulkan
 * images of its own handed over with set_image (vulkan_srgb views them
 * as sRGB, holding the same stored values), or on Windows into
 * D3D11 textures of its own, one per sync index, handed over with
 * set_texture (libretro_d3d11.h version 2), or into D3D12 textures
 * handed over with set_texture_fenced (libretro_d3d12.h version 2), or
 * into Direct3D 9 render target textures handed over with set_texture
 * (libretro_d3d9.h), which the d3d9_hlsl driver takes. With
 * video_views_test_max it declares a far larger maximum than it draws.
 * With video_views_test_map_change it changes to another map, or with
 * none clears its map, once video_views_test_map_change_frame frames
 * have run, for checking where a game whose map changes is shown.
 * e2e/run.py checks the colours on screen and the status in the log;
 * e2e/d3d.sh checks the d3d11 and d3d12 drivers' frames, under Wine
 * or on Windows.
 *
 * In the Vulkan modes context_destroy first waits on the device without
 * the queue lock, as a core draining its work may, and logs when:
 * samples/openxr/e2e/run.py checks nothing of the frontend's used the
 * queue meanwhile. vulkan_keep keeps its context over video reinits.
 *
 * It also logs its pads, analog values and light gun when they change,
 * and rumbles a port while it holds Start, for the headset input tests.
 *
 * With video_views_test_fps it reports another frame rate, and logs
 * every tenth frame with the monotonic time, for the headset pacing
 * tests. With video_views_test_pattern checker it fills each view with
 * a one-pixel black and white checkerboard instead of its colour, for
 * the headset's shrinking, and with noise a different colour in every
 * pixel, for e2e/run.py to check views arrive pixel for pixel. A pattern
 * is drawn in software or its own Vulkan images and, in the GL modes,
 * uploaded and blitted into the core's framebuffer. With
 * video_views_test_format rgb565 a software frame is sent in RGB565,
 * with hdr10 in HDR10_2101010 (each code widened to 10 bits, sent as
 * PQ) and with scrgb in SCRGB_RGBA16F (each code decoded from sRGB, 1.0
 * at 80 nits).
 *
 * With video_views_test_vr local or stage it sends its stereo map as
 * TRACKED while the frontend reports HMD, reads the pose calls first,
 * and logs what they answer with the frame's number. Each eye carries
 * that number's low sixteen bits along its bottom (white for a set bit,
 * low bit first), so what the headset shows can be matched with the
 * poses it was drawn from. nopair sends a TRACKED map without eyes,
 * which the frontend must refuse. poses reads the pose calls and sends
 * its map flat, as a core sampled through them alone. It logs HMD and
 * the recommended eye size whatever the mode. Once a file named vr_flat
 * is in its working directory it sends the map flat. With
 * video_views_test_vr_scene grid, software eyes draw one world-locked
 * floor grid, axes and a wall ahead from their own poses, instead of
 * a solid colour, for checking by eye that the world holds still.
 *
 * With video_views_test_screens the ds map describes its screens, as
 * does the 3ds map in the modes besides rules. rules
 * asks for a screen buffer on its first frame, then sends one map a
 * frame, each keeping or breaking one of the header's screen rules, and
 * logs whether it was accepted and its screens_left_out, 0xa5a5a5a5
 * where the frontend wrote none; after the last, the full map every
 * frame. Its image cases send screen 2 a picture the frontend cannot
 * take (no pixels, a format or a size it does not know), which it
 * leaves out; its layer cases make screen 2 Gel, a LAYER on the top
 * screen, left out while no blend is drawn, or break one LAYER rule.
 * no_input names the two screens and marks the bottom one
 * NO_INPUT, for e2e/run.py's light gun check; no_input_off only names
 * them. The other modes name them too and send the bottom one as:
 * shown, SHOWN; hidden, HIDDEN; over, OVER the top one's bottom right
 * corner at a quarter of its height; over_half, the same at half
 * opacity; over_blank, the same BLANK; over_blank_half, BLANK at half
 * opacity; blank, BLANK; absent, ABSENT with its view kept. blank_late
 * sends it ACTIVE and from frame 60 BLANK, absent_back ABSENT and from
 * frame 60 ACTIVE, each logging the switch once. hide_null, no_input_null
 * and blank_null send it SHOWN and from frame 60 HIDDEN, NO_INPUT or
 * BLANK, that frame and every one after it as a NULL refresh, each
 * logging the switch once. none_shown sends both screens HIDDEN.
 * over_no_input sends the bottom one as over does, NO_INPUT;
 * shown_sized, SHOWN at a quarter of the top one's height; noshader,
 * SHOWN with NO_SHADER; noshader_inset, as over_half with NO_SHADER;
 * noshader_restart, noshader restarting as image_restart does;
 * sharp_view, SHOWN with SHARP, whose sampling the checker pattern
 * shows; integer, SHOWN with INTEGER. The image modes send the bottom
 * one HIDDEN and screen 2, VMU, as a 48x32 picture of four colours,
 * through a lent buffer or, with video_views_test_image copy, from
 * padded rows of the core's own;
 * SHARP unless video_views_test_image_sharp is off, or with flip every
 * other SCR_IMAGE_FLIP frames, logging each change, or with late from
 * SCR_GAP_TO, logging then and SCR_GAP_SETTLED frames later: image,
 * SHOWN; image_noshader, the same with NO_SHADER; image_aspect, image
 * with the picture's aspect_ratio 2:1; image_over, OVER as over
 * does, at opacity 1; image_over_half, the same at half opacity;
 * image_over_blank, the same BLANK.
 * image_over_bottom_half sends the bottom one SHOWN and the picture
 * OVER its bottom right corner at a quarter of its height, at half
 * opacity; image_over_bottom_blank_half, the same BLANK. image_null
 * sends it SHOWN and from frame 60 mirrored under a new serial, on a
 * NULL refresh, and every refresh after it NULL. image_restart raises
 * the maximum size at frame 60, which restarts the driver. Each
 * picture is sent until the frontend takes it; each one sent, and each
 * refused map without one, logs its serial and the answer.
 * image_lend_open is lent its buffer and fills it in the first
 * retro_run(), sends VMU ABSENT without a picture, restarts the driver
 * as image_restart does and hands that buffer in 30 frames later. The
 * layer modes send the bottom one HIDDEN and have Gel, a 48x32 picture
 * of (255, 128, 255) that multiplies the top screen: layer sends it as
 * screen 2, a LAYER, while the status has BLEND_MULTIPLY, and
 * otherwise multiplies the top screen's colour itself; layer_sent
 * sends it whatever the status. The turned modes send SET_ROTATION 1
 * before their first map: image_turned and image_upright_turned are image,
 * the second with UPRIGHT on VMU; upright_turned sends the bottom one
 * SHOWN with UPRIGHT and from frame 60 SET_ROTATION 0, logging the
 * switch once; upright_over sends the bottom one so too and VMU's
 * picture OVER it. hide_back and blank_back send it SHOWN, from frame
 * 181 to 300 HIDDEN or BLANK, logging when it goes, comes back and has
 * been back 120 frames; hide_churn likewise, hiding it every other 10
 * frames from 181 to 540, and sending Top SHARP every other 45;
 * sharp_late sends it SHOWN and both screens SHARP from frame 301,
 * logging then and 120 frames later. pair, emphasis, order, three and
 * emphasis-flip send both SHOWN for the screen layouts: with a third
 * screen of the ds map, red, that names Top its swap pair, which names
 * none back; the bottom one with EMPHASIS; the bottom one first by order;
 * with that third screen and no pair; and EMPHASIS on the bottom one for
 * 10 frames, then on Top and on none in turn, 29 frames each, logging
 * once when it has moved for 40. The modes besides rules log their map's
 * screens_left_out each time it changes.
 *
 * VIDEO_VIEWS_TEST_LIBRARY_NAME in the environment replaces the library
 * name, so one build can load as a second core. */
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include <libretro.h>
#include <libretro_vulkan.h>
#ifdef _WIN32
#include <libretro_d3d11.h>
#include <libretro_d3d12.h>
#include <libretro_d3d9.h>
#endif

#define MAX_W 800
#define MAX_H 480
/* The crop map's frame, past the declared maximum. Threaded video keeps
 * next_pow2(MAX_W)^2 pixels of it: 655 rows at this width. */
#define CROP_W 1600
#define CROP_H 960
/* Azahar's maximum, at 10x. */
#define LARGE_MAX_W 8000
#define LARGE_MAX_H 4800
/* image_restart's maximum: past what a driver keeps in place. */
#define RAISED_MAX 4096

/* Two eyes of the largest grid size. */
#define GRID_MAX 1024
#define GRID_MAX_PIXELS (2 * GRID_MAX * GRID_MAX)
#define FRAME_MAX_PIXELS ((GRID_MAX_PIXELS > CROP_W * CROP_H) \
      ? GRID_MAX_PIXELS : CROP_W * CROP_H)

#define COL_BG     0x202020
#define COL_RED    0xFF0000
#define COL_BLUE   0x0000FF
#define COL_GREEN  0x00FF00
#define COL_YELLOW 0xFFFF00
#define COL_WHITE  0xFFFFFF
#define COL_BLACK  0x000000
#define COL_MAGENTA 0xFF00FF

enum map_kind
{
   MAP_3DS = 0,
   MAP_3DS_FORCE,
   MAP_DS,
   MAP_VB,
   MAP_INVALID,
   MAP_NONE,
   MAP_CROP
};

enum hw_kind
{
   HW_OFF = 0,
   HW_GL,         /* bottom-left origin */
   HW_GL_TOPLEFT,
   HW_VULKAN,
   HW_VULKAN_KEEP,
   HW_D3D11,
   HW_D3D12,
   HW_D3D9
};

/* The Vulkan modes, by the order above. */
#define HW_IS_VULKAN(k) ((k) == HW_VULKAN || (k) == HW_VULKAN_KEEP)

enum pattern_kind
{
   PATTERN_SOLID = 0,
   PATTERN_CHECKER,
   PATTERN_NOISE
};

enum vr_kind
{
   VR_OFF = 0,
   VR_LOCAL,
   VR_STAGE,
   VR_NOPAIR,
   VR_POSES
};

enum screens_kind
{
   SCREENS_OFF = 0,
   SCREENS_RULES,
   SCREENS_MODE,
   SCREENS_STACK
};

enum stack_kind
{
   STACK_STYLES,
   STACK_ORDER,
   STACK_ALPHA,
   STACK_BLANK,
   STACK_BLANK_ROOT,
   STACK_PLACEMENT,
   STACK_ABSENT,
   STACK_LAYER_OFF,
   STACK_CROP,
   STACK_DERIVED,
   STACK_OVER_GAME,
   STACK_OVER_ART,
   STACK_TURN,
   STACK_TURN_BACK,
   STACK_UPRIGHT_ROOT,
   STACK_IMAGE_ROOT,
   STACK_TURN_AIM,
   STACK_STEREO,
   STACK_PRESET,
   STACK_STATE,
   STACK_GL_EDGE,
   STACK_REPEAT,
   STACK_SWITCH,
   STACK_NOLAYER,
   STACK_SRGB,
   STACK_HDR_RAW,
   STACK_HDR,
   STACK_WINDOW,
   STACK_WINDOW_REPEAT,
   STACK_XR,
   STACK_TRACKED
};

/* The GL the hardware mode uses, loaded through the frontend's
 * get_proc_address: the core links no GL library. */
#ifndef APIENTRY
#ifdef _WIN32
#define APIENTRY __stdcall
#else
#define APIENTRY
#endif
#endif
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_SCISSOR_TEST     0x0C11
#define GL_FRAMEBUFFER      0x8D40
#define GL_TEXTURE_2D       0x0DE1
#define GL_RGBA8            0x8058
#define GL_BGRA             0x80E1
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#define GL_NEAREST          0x2600
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_COLOR_ATTACHMENT0 0x8CE0
typedef void (APIENTRY *gl_bind_framebuffer_t)(unsigned, unsigned);
typedef void (APIENTRY *gl_enable_t)(unsigned);
typedef void (APIENTRY *gl_scissor_t)(int, int, int, int);
typedef void (APIENTRY *gl_clear_color_t)(float, float, float, float);
typedef void (APIENTRY *gl_clear_t)(unsigned);
typedef void (APIENTRY *gl_gen_t)(int, unsigned*);
typedef void (APIENTRY *gl_delete_t)(int, const unsigned*);
typedef void (APIENTRY *gl_bind_texture_t)(unsigned, unsigned);
typedef void (APIENTRY *gl_tex_image_2d_t)(unsigned, int, int, int, int,
      int, unsigned, unsigned, const void*);
typedef void (APIENTRY *gl_tex_sub_image_2d_t)(unsigned, int, int, int,
      int, int, unsigned, unsigned, const void*);
typedef void (APIENTRY *gl_framebuffer_texture_2d_t)(unsigned, unsigned,
      unsigned, unsigned, int);
typedef void (APIENTRY *gl_blit_framebuffer_t)(int, int, int, int,
      int, int, int, int, unsigned, unsigned);

/* The Vulkan modes' device functions, from the frontend's
 * get_device_proc_addr: the core links no Vulkan loader either. */
struct vk_funcs
{
   PFN_vkCreateImage                 vkCreateImage;
   PFN_vkDestroyImage                vkDestroyImage;
   PFN_vkGetImageMemoryRequirements  vkGetImageMemoryRequirements;
   PFN_vkBindImageMemory             vkBindImageMemory;
   PFN_vkCreateImageView             vkCreateImageView;
   PFN_vkDestroyImageView            vkDestroyImageView;
   PFN_vkCreateBuffer                vkCreateBuffer;
   PFN_vkDestroyBuffer               vkDestroyBuffer;
   PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements;
   PFN_vkBindBufferMemory            vkBindBufferMemory;
   PFN_vkAllocateMemory              vkAllocateMemory;
   PFN_vkFreeMemory                  vkFreeMemory;
   PFN_vkMapMemory                   vkMapMemory;
   PFN_vkCreateCommandPool           vkCreateCommandPool;
   PFN_vkDestroyCommandPool          vkDestroyCommandPool;
   PFN_vkAllocateCommandBuffers      vkAllocateCommandBuffers;
   PFN_vkBeginCommandBuffer          vkBeginCommandBuffer;
   PFN_vkEndCommandBuffer            vkEndCommandBuffer;
   PFN_vkCmdPipelineBarrier          vkCmdPipelineBarrier;
   PFN_vkCmdCopyBufferToImage        vkCmdCopyBufferToImage;
   PFN_vkQueueSubmit                 vkQueueSubmit;
   PFN_vkDeviceWaitIdle              vkDeviceWaitIdle;
   PFN_vkCreateFence                 vkCreateFence;
   PFN_vkDestroyFence                vkDestroyFence;
   PFN_vkWaitForFences               vkWaitForFences;
   PFN_vkResetFences                 vkResetFences;
   PFN_vkCreateSemaphore             vkCreateSemaphore;
   PFN_vkDestroySemaphore            vkDestroySemaphore;
};

/* A sync index's frame: the image handed over, the host copy of the
 * frame it is filled from, and the submission filling it. */
struct vk_slot
{
   struct retro_vulkan_image image;
   VkDeviceMemory  image_memory;
   VkBuffer        buffer;
   VkDeviceMemory  buffer_memory;
   void           *mapped;
   VkCommandBuffer cmd;
   VkFence         fence;
   VkSemaphore     semaphore;
   bool            pending;
};

/* One per bit get_sync_index_mask can set. */
#define VK_SLOTS 32

static retro_environment_t   environ_cb;
static retro_video_refresh_t video_cb;
static retro_input_poll_t    input_poll_cb;
static retro_input_state_t   input_state_cb;
static retro_log_printf_t    log_cb;

static uint32_t frame_buf[FRAME_MAX_PIXELS];
static uint16_t frame_buf16[FRAME_MAX_PIXELS];
static enum map_kind map_kind = MAP_3DS;
static enum map_kind map_change;
/* Frames until the change, or -1 for none. */
static int map_change_left    = -1;
static bool map_changed;
static enum hw_kind hw_kind   = HW_OFF;
/* HW_GL through a compatibility context. */
static bool hw_gl_compat;
static bool hw_gles3;
static bool hw_vk_srgb;
#ifdef _WIN32
static bool hw_d3d11_srgb;
#endif
static enum pattern_kind pattern = PATTERN_SOLID;
static bool large_max;
static bool rgb565;
/* video_views_test_format hdr10 or scrgb: the software frame's format,
 * converted into frame_hdr as it is sent */
static enum retro_pixel_format hdr_fmt = RETRO_PIXEL_FORMAT_XRGB8888;
static void *frame_hdr;
/* Each 8-bit sRGB code in linear scRGB, as a half */
static uint16_t srgb_half[256];
static double core_fps = 60.0;
static unsigned frames_run;
static struct retro_hw_render_callback hw_render;
static gl_bind_framebuffer_t p_glBindFramebuffer;
static gl_enable_t           p_glEnable;
static gl_enable_t           p_glDisable;
static gl_scissor_t          p_glScissor;
static gl_clear_color_t      p_glClearColor;
static gl_clear_t            p_glClear;
static gl_gen_t              p_glGenTextures;
static gl_delete_t           p_glDeleteTextures;
static gl_bind_texture_t     p_glBindTexture;
static gl_tex_image_2d_t     p_glTexImage2D;
static gl_tex_sub_image_2d_t p_glTexSubImage2D;
static gl_gen_t              p_glGenFramebuffers;
static gl_delete_t           p_glDeleteFramebuffers;
static gl_framebuffer_texture_2d_t p_glFramebufferTexture2D;
static gl_blit_framebuffer_t p_glBlitFramebuffer;
static bool gl_ready;
/* A pattern's upload: a frame_buf-sized texture and its framebuffer. */
static unsigned gl_upload_tex;
static unsigned gl_upload_fbo;
static const struct retro_hw_render_interface_vulkan *vk;
static struct vk_funcs vkf;
static VkPhysicalDeviceMemoryProperties vk_memory;
static VkCommandPool vk_pool;
static struct vk_slot vk_slots[VK_SLOTS];
static bool vk_ready;
static int last_status        = -1;
static int last_accepted      = -1;
static int last_pressed[2]    = { -1, -1 };
static int16_t last_px[2], last_py[2];
static struct retro_rumble_interface rumble;
static int last_pad[2][7];      /* buttons, lx, ly, rx, ry, l2, r2 */
static bool pad_logged[2];
static int last_gun[4];         /* x, y, offscreen, trigger */
static bool gun_logged;
static unsigned last_rumble[2];
static enum vr_kind vr_kind = VR_OFF;
static int last_hmd         = -1;
static unsigned last_rec_w, last_rec_h;
static float last_eyes[14];
static bool eyes_logged;
static bool vr_flat;
static bool grid_scene;
static unsigned grid_cap = 512;
static unsigned eye_w, eye_h;
static unsigned geo_w, geo_h;
static struct retro_vr_frame_state vr_fs;
static bool vr_fs_ok;
static uint32_t last_head_flags = 0xffffffffu;
static enum screens_kind screens_kind = SCREENS_OFF;
/* The rules case sent next, and the case and answer logged last. */
static unsigned screens_next;
static const char *screens_logged;
static int screens_logged_accepted = -1;
static unsigned screens_logged_left_out;
/* A map's screens_left_out, set to this before each call so that a
 * call that writes none shows. */
#define SCR_LEFT_OUT_NONE 0xA5A5A5A5u
static unsigned scr_left_out;
/* With SCREENS_MODE, the scr_modes entry, and whether it has switched. */
static unsigned screens_mode;
static bool screens_switched;
/* The lines of a @gap mode's steps logged so far, a bit each */
static unsigned screens_gap_logged;
/* The rotation the turned modes sent last; 4 before the first. */
static unsigned scr_rotation;
/* The image modes' options, the serial the frontend took last, and
 * whether image_restart has raised the maximum size. */
static bool vmu_copy;
static bool vmu_sharp = true;
static bool vmu_flip  = false;
static bool vmu_late  = false;
static bool vmu_late_settled = false;
static unsigned vmu_held;
static bool max_raised;
/* image_lend_open's buffer, lent in the first retro_run(). */
static const void *vmu_lent;

/* The rules mode's maps: the ds map with three screens, which each case
 * changes in one way. As samples/gfx/video_views/video_views_test.c's
 * full map. */
static struct retro_video_view   scr_views[2];
static struct retro_video_screen scr_screens[RETRO_VIDEO_SCREENS_MAX];
static struct retro_video_screen_image scr_image;
static uint32_t scr_pixels[48 * 32];
static uint32_t scr_large[4096 + 1]; /* One row wider than VIDEO_VIEWS_IMAGE_MAX. */

static const char *const stack_names[] = {
   "stack_styles", "stack_order", "stack_alpha", "stack_blank",
   "stack_blank_root", "stack_placement", "stack_absent", "stack_layer_off",
   "stack_crop", "stack_derived", "stack_over_game", "stack_over_art",
   "stack_turn", "stack_turn_back", "stack_upright_root", "stack_image_root",
   "stack_turn_aim", "stack_stereo", "stack_preset", "stack_state",
   "stack_gl_edge", "stack_repeat", "stack_switch", "stack_nolayer",
   "stack_srgb", "stack_hdr_raw", "stack_hdr",
   "stack_window", "stack_window_repeat", "stack_xr", "stack_tracked"
};
static enum stack_kind stack_kind;
static struct retro_video_screen_image stack_images[RETRO_VIDEO_SCREENS_MAX];
static uint32_t stack_pixels[RETRO_VIDEO_SCREENS_MAX][8];
static unsigned stack_held, stack_lent, stack_writes, stack_sent, stack_pictures;
static unsigned stack_prev_sent, stack_phase, stack_switch_send;

/* A mode whose @late differs from its @state switches at this frame. */
#define SCR_SWITCH_FRAME 60
/* image_lend_open hands its buffer in this long after the switch. */
#define SCR_LEND_FRAMES 30
/* A @gap mode hides (SCR_GAP_HIDE) or blanks (SCR_GAP_BLANK) screen 1
 * after SCR_GAP_FROM until SCR_GAP_TO, and logs a line once it has been
 * back SCR_GAP_SETTLED frames. */
#define SCR_GAP_HIDE    1
#define SCR_GAP_BLANK   2
#define SCR_GAP_FROM    180
#define SCR_GAP_TO      300
#define SCR_GAP_SETTLED 120
/* SCR_GAP_CHURN hides it every other SCR_CHURN_PERIOD frames from
 * SCR_GAP_FROM until SCR_CHURN_TO, and sends screen 0 SHARP every other
 * SCR_CHURN_SHARP */
#define SCR_GAP_CHURN   3
/* SCR_GAP_SHARP hides nothing, and sends both screens SHARP after
 * SCR_GAP_TO */
#define SCR_GAP_SHARP   4
#define SCR_CHURN_PERIOD 10
#define SCR_CHURN_SHARP 45
#define SCR_CHURN_TO    540
/* video_views_test_image_sharp flip turns VMU's SHARP over this often */
#define SCR_IMAGE_FLIP  45
/* A mode's Gel: sent while the status says its blend is drawn, or
 * whatever it says. */
#define GEL_IF_DRAWN 1
#define GEL_ALWAYS   2
#define GEL_COL      0xFF80FF
/* A mode's SET_ROTATION, sent when it changes: 1, or 1 until the
 * switch and 0 from it. */
#define TURN_ALWAYS 1
#define TURN_EARLY  2

/* A mode's word on where the screen layouts put its screens: screen 2 of
 * the ds map alone names screen 0 its swap pair, screen 1 has EMPHASIS,
 * it moves, screen 1 is first by order, or the ds map has a screen 2 in
 * no pair. */
#define PLACE_PAIR     1
#define PLACE_EMPHASIS 2
#define PLACE_FLIP     3
#define PLACE_ORDER    4
#define PLACE_THREE    5
/* PLACE_FLIP's EMPHASIS: on screen 1 until SCR_FLIP_FROM, then on screen 0
 * and on none in turn, SCR_FLIP_PERIOD frames each, too short to be taken.
 * Either one taken makes screen 0 large for good, so every frame after
 * SCR_FLIP_SEEN tells whether it was. */
#define SCR_FLIP_FROM   10
#define SCR_FLIP_PERIOD 29
#define SCR_FLIP_SEEN   50

/* video_views_test_screens' modes besides rules: how the ds map's
 * screen 1 is sent, @late being its state from SCR_SWITCH_FRAME on.
 * @both gives screen 0 the same show. @opacity is screen 1's. A @null
 * mode switches there with a NULL refresh and sends every refresh after
 * it NULL, screen 1 from then @null_show with @null_flags. @size is
 * screen 1's when it is not OVER. @image sends screen 1 HIDDEN and the
 * fields above for screen 2, the VMU picture, which a @null mode
 * mirrors at the switch. @restart raises the maximum size there.
 * @lend_open keeps the picture's buffer from the first frame and sends
 * no picture until SCR_LEND_FRAMES after the switch. @gel, a GEL_
 * value, has Gel multiply screen 0: as screen 2, a LAYER, when it is
 * sent, in the core's own drawing when it is not. @turn, a TURN_ value,
 * turns the core. @upright_base sends an image mode's screen 1 SHOWN
 * with UPRIGHT, as the picture's base; @shown_base, SHOWN without it.
 * @gap hides or blanks screen 1 for a while, as SCR_GAP_FROM says.
 * @aspect is the picture's aspect_ratio. @place is a PLACE_ value. */
static const struct
{
   const char *name;
   unsigned flags;
   unsigned show;
   unsigned state;
   unsigned late;
   bool both;
   float opacity;
   bool null;
   unsigned null_show;
   unsigned null_flags;
   float size;
   bool image;
   bool restart;
   bool lend_open;
   unsigned gel;
   unsigned turn;
   bool upright_base;
   bool shown_base;
   unsigned gap;
   float aspect;
   unsigned place;
} scr_modes[] = {
   { "no_input",     RETRO_VIDEO_SCREEN_FLAG_NO_INPUT,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "no_input_off", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "shown",        0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "hidden",       0, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "over",         0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "over_half",    0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.5f },
   { "over_blank",   0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_BLANK,  RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 0.0f },
   { "over_blank_half", 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_BLANK,  RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 0.5f },
   { "blank",        0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_BLANK,  RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 0.0f },
   { "blank_late",   0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 0.0f },
   { "absent",       0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ABSENT, RETRO_VIDEO_SCREEN_STATE_ABSENT,
      false, 0.0f },
   { "absent_back",  0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ABSENT, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "none_shown",   0, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      true, 0.0f },
   { "hide_null",    0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, true, RETRO_VIDEO_SCREEN_SHOW_HIDDEN, 0 },
   { "no_input_null", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, true, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_FLAG_NO_INPUT },
   { "blank_null",   0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 0.0f, true, RETRO_VIDEO_SCREEN_SHOW_SHOWN, 0 },
   { "over_no_input", RETRO_VIDEO_SCREEN_FLAG_NO_INPUT,
      RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "shown_sized",  0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.25f },
   { "noshader",     RETRO_VIDEO_SCREEN_FLAG_NO_SHADER,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "noshader_inset", RETRO_VIDEO_SCREEN_FLAG_NO_SHADER,
      RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.5f },
   { "noshader_restart", RETRO_VIDEO_SCREEN_FLAG_NO_SHADER,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, true },
   { "sharp_view",   RETRO_VIDEO_SCREEN_FLAG_SHARP,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "integer",      RETRO_VIDEO_SCREEN_FLAG_INTEGER,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f },
   { "image",        0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true },
   { "image_noshader", RETRO_VIDEO_SCREEN_FLAG_NO_SHADER,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true },
   { "image_aspect", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true, false, false, 0, 0, false,
      false, 0, 2.0f },
   { "image_over",   0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 1.0f, false, 0, 0, 0.0f, true },
   { "image_over_half", 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.5f, false, 0, 0, 0.0f, true },
   { "image_over_blank", 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_BLANK,  RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 1.0f, false, 0, 0, 0.0f, true },
   { "image_over_bottom_half", 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.5f, false, 0, 0, 0.0f, true, false, false, 0, 0, false,
      true },
   { "image_over_bottom_blank_half", 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_BLANK,  RETRO_VIDEO_SCREEN_STATE_BLANK,
      false, 0.5f, false, 0, 0, 0.0f, true, false, false, 0, 0, false,
      true },
   { "image_null",   0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, true, RETRO_VIDEO_SCREEN_SHOW_SHOWN, 0, 0.0f, true },
   { "image_restart", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true, true },
   { "image_lend_open", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true, true, true },
   { "layer",        0, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, GEL_IF_DRAWN },
   { "layer_sent",   0, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, GEL_ALWAYS },
   { "image_turned", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true, false, false, 0, TURN_ALWAYS },
   { "image_upright_turned", RETRO_VIDEO_SCREEN_FLAG_UPRIGHT,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, true, false, false, 0, TURN_ALWAYS },
   { "upright_turned", RETRO_VIDEO_SCREEN_FLAG_UPRIGHT,
      RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, TURN_EARLY },
   { "upright_over", 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 1.0f, false, 0, 0, 0.0f, true, false, false, 0, TURN_ALWAYS,
      true },
   { "hide_back",    0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, SCR_GAP_HIDE },
   { "blank_back",   0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, SCR_GAP_BLANK },
   { "hide_churn",   0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, SCR_GAP_CHURN },
   { "sharp_late",   0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, SCR_GAP_SHARP },
   { "pair",         0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, 0, 0.0f, PLACE_PAIR },
   { "emphasis",     0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, 0, 0.0f, PLACE_EMPHASIS },
   { "order",        0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, 0, 0.0f, PLACE_ORDER },
   { "three",        0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, 0, 0.0f, PLACE_THREE },
   { "emphasis-flip", 0, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
      RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
      false, 0.0f, false, 0, 0, 0.0f, false, false, false, 0, 0, false,
      false, 0, 0.0f, PLACE_FLIP }
};

/* The image modes' picture, and the core's own rows of it, padded as a
 * core's may be. */
#define VMU_W     48
#define VMU_H     32
#define VMU_PITCH 200
static struct retro_video_screen_image vmu_image;
static uint32_t vmu_own[VMU_PITCH / sizeof(uint32_t) * VMU_H];

static void fallback_log(enum retro_log_level level, const char *fmt, ...)
{
   va_list va;
   (void)level;
   va_start(va, fmt);
   vfprintf(stderr, fmt, va);
   va_end(va);
}

static struct retro_video_view mkview(unsigned x, unsigned y,
      unsigned w, unsigned h, unsigned screen, unsigned eye)
{
   struct retro_video_view v;
   v.x            = x;
   v.y            = y;
   v.width        = w;
   v.height       = h;
   v.screen       = screen;
   v.eye          = eye;
   v.aspect_ratio = 0.0f;
   return v;
}

static void fill(unsigned x, unsigned y, unsigned w, unsigned h,
      unsigned fw, uint32_t c)
{
   unsigned i, j;
   for (j = y; j < y + h; j++)
      for (i = x; i < x + w; i++)
         frame_buf[j * fw + i] = c;
}

/* By frame position, so neighbouring views meet seamlessly. */
static void fill_checker(unsigned x, unsigned y, unsigned w, unsigned h,
      unsigned fw)
{
   unsigned i, j;
   for (j = y; j < y + h; j++)
      for (i = x; i < x + w; i++)
         frame_buf[j * fw + i] = ((i ^ j) & 1) ? COL_WHITE : COL_BLACK;
}

/* One of seven colours by frame position, so a view copied from the
 * wrong place shows. None is white, which the markers keep, and every
 * channel is 0 or 255, exact in RGB565. e2e/run.py repeats it. */
static uint32_t noise_colour(unsigned x, unsigned y)
{
   static const uint32_t cols[7] = { COL_BLACK, COL_RED, COL_GREEN,
      COL_BLUE, 0x00FFFF, 0xFF00FF, COL_YELLOW };
   uint32_t h = (uint32_t)x * 0x9E3779B1u + (uint32_t)y * 0x85EBCA77u;
   h ^= h >> 15;
   h *= 0x2C1B3C6Du;
   h ^= h >> 12;
   return cols[h % 7];
}

static void fill_noise(unsigned x, unsigned y, unsigned w, unsigned h,
      unsigned fw)
{
   unsigned i, j;
   for (j = y; j < y + h; j++)
      for (i = x; i < x + w; i++)
         frame_buf[j * fw + i] = noise_colour(i, j);
}

/* Whether the frame is drawn through GL clears rather than into
 * frame_buf: GL modes do so for solid colours only. */
static bool gl_clears(void)
{
   return (hw_kind == HW_GL || hw_kind == HW_GL_TOPLEFT)
      && pattern == PATTERN_SOLID;
}

/* frame_buf into the core's framebuffer, its top row last with a
 * bottom-left origin. Scissor must be off: it clips a blit. */
static void gl_upload(unsigned fw, unsigned fh)
{
   unsigned fbo = (unsigned)hw_render.get_current_framebuffer();
   if (!gl_upload_tex)
   {
      p_glGenTextures(1, &gl_upload_tex);
      p_glBindTexture(GL_TEXTURE_2D, gl_upload_tex);
      p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, CROP_W, CROP_H, 0,
            GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
      p_glGenFramebuffers(1, &gl_upload_fbo);
      p_glBindFramebuffer(GL_FRAMEBUFFER, gl_upload_fbo);
      p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, gl_upload_tex, 0);
   }
   p_glBindTexture(GL_TEXTURE_2D, gl_upload_tex);
   p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (int)fw, (int)fh,
         GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, frame_buf);
   p_glBindTexture(GL_TEXTURE_2D, 0);
   p_glBindFramebuffer(GL_READ_FRAMEBUFFER, gl_upload_fbo);
   p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
   if (hw_kind == HW_GL)
      p_glBlitFramebuffer(0, 0, (int)fw, (int)fh, 0, (int)fh, (int)fw, 0,
            GL_COLOR_BUFFER_BIT, GL_NEAREST);
   else
      p_glBlitFramebuffer(0, 0, (int)fw, (int)fh, 0, 0, (int)fw, (int)fh,
            GL_COLOR_BUFFER_BIT, GL_NEAREST);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
}

static void send_rgb565(unsigned fw, unsigned fh)
{
   unsigned i;
   for (i = 0; i < fw * fh; i++)
   {
      uint32_t c     = frame_buf[i];
      frame_buf16[i] = (uint16_t)(((c >> 8) & 0xF800)
            | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
   }
   video_cb(frame_buf16, fw, fh, fw * sizeof(uint16_t));
}

/* @v, 0 to 1, as an IEEE 754 binary16 */
static uint16_t half_of(float v)
{
   union { float f; uint32_t u; } in;
   uint32_t e;
   in.f = v;
   e    = (in.u >> 23) & 0xff;
   if (e < 113)
      return 0;
   return (uint16_t)(((e - 112) << 10) | ((in.u >> 13) & 0x3ff));
}

static void send_hdr(unsigned fw, unsigned fh)
{
   unsigned i;
   if (hdr_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010)
   {
      uint32_t *out = (uint32_t*)frame_hdr;
      for (i = 0; i < fw * fh; i++)
      {
         uint32_t c = frame_buf[i];
         uint32_t r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;
         out[i]     = (((r << 2) | (r >> 6)) << 20)
            | (((g << 2) | (g >> 6)) << 10) | ((b << 2) | (b >> 6));
      }
      video_cb(out, fw, fh, fw * sizeof(uint32_t));
   }
   else
   {
      uint16_t *out = (uint16_t*)frame_hdr;
      for (i = 0; i < fw * fh; i++)
      {
         uint32_t c     = frame_buf[i];
         out[i * 4]     = srgb_half[(c >> 16) & 0xff];
         out[i * 4 + 1] = srgb_half[(c >> 8) & 0xff];
         out[i * 4 + 2] = srgb_half[c & 0xff];
         out[i * 4 + 3] = 0x3c00;
      }
      video_cb(out, fw, fh, fw * 4 * sizeof(uint16_t));
   }
}

/* A top-left rectangle of the frame, cleared to c through the scissor.
 * With a bottom-left origin, GL counts rows from the frame's bottom. */
static void gl_rect(unsigned x, unsigned y, unsigned w, unsigned h,
      unsigned fh, uint32_t c)
{
   int gy = (hw_kind == HW_GL) ? (int)(fh - (y + h)) : (int)y;
   p_glScissor((int)x, gy, (int)w, (int)h);
   p_glClearColor(((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f,
         (c & 0xff) / 255.0f, 1.0f);
   p_glClear(GL_COLOR_BUFFER_BIT);
}

static void rect(unsigned x, unsigned y, unsigned w, unsigned h,
      unsigned fw, unsigned fh, uint32_t c)
{
   if (gl_clears())
      gl_rect(x, y, w, h, fh, c);
   else
      fill(x, y, w, h, fw, c);
}

static void context_reset(void)
{
   p_glBindFramebuffer = (gl_bind_framebuffer_t)
      hw_render.get_proc_address("glBindFramebuffer");
   p_glEnable          = (gl_enable_t)hw_render.get_proc_address("glEnable");
   p_glDisable         = (gl_enable_t)hw_render.get_proc_address("glDisable");
   p_glScissor         = (gl_scissor_t)hw_render.get_proc_address("glScissor");
   p_glClearColor      = (gl_clear_color_t)
      hw_render.get_proc_address("glClearColor");
   p_glClear           = (gl_clear_t)hw_render.get_proc_address("glClear");
   p_glGenTextures     = (gl_gen_t)hw_render.get_proc_address("glGenTextures");
   p_glDeleteTextures  = (gl_delete_t)
      hw_render.get_proc_address("glDeleteTextures");
   p_glBindTexture     = (gl_bind_texture_t)
      hw_render.get_proc_address("glBindTexture");
   p_glTexImage2D      = (gl_tex_image_2d_t)
      hw_render.get_proc_address("glTexImage2D");
   p_glTexSubImage2D   = (gl_tex_sub_image_2d_t)
      hw_render.get_proc_address("glTexSubImage2D");
   p_glGenFramebuffers = (gl_gen_t)
      hw_render.get_proc_address("glGenFramebuffers");
   p_glDeleteFramebuffers = (gl_delete_t)
      hw_render.get_proc_address("glDeleteFramebuffers");
   p_glFramebufferTexture2D = (gl_framebuffer_texture_2d_t)
      hw_render.get_proc_address("glFramebufferTexture2D");
   p_glBlitFramebuffer = (gl_blit_framebuffer_t)
      hw_render.get_proc_address("glBlitFramebuffer");
   gl_upload_tex       = 0;
   gl_upload_fbo       = 0;
   gl_ready            = p_glBindFramebuffer && p_glEnable && p_glDisable
      && p_glScissor && p_glClearColor && p_glClear && p_glGenTextures
      && p_glDeleteTextures && p_glBindTexture && p_glTexImage2D
      && p_glTexSubImage2D && p_glGenFramebuffers && p_glDeleteFramebuffers
      && p_glFramebufferTexture2D && p_glBlitFramebuffer;
   if (!gl_ready)
      log_cb(RETRO_LOG_ERROR, "[video_views] GL entry points missing\n");
}

static long long now_us(void);
static bool screens_mode_named(const char *name);

/* When, for a test that orders it against the headset's session. */
static void context_destroy(void)
{
   if (gl_ready && gl_upload_tex)
   {
      p_glDeleteFramebuffers(1, &gl_upload_fbo);
      p_glDeleteTextures(1, &gl_upload_tex);
   }
   gl_upload_tex = 0;
   gl_upload_fbo = 0;
   gl_ready      = false;
   log_cb(RETRO_LOG_INFO, "[video_views] context_destroy at %lld us\n",
         now_us());
}

static long long now_us(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static bool vk_alloc(const VkMemoryRequirements *req,
      VkMemoryPropertyFlags flags, VkDeviceMemory *mem)
{
   uint32_t i;
   VkMemoryAllocateInfo info;
   for (i = 0; i < vk_memory.memoryTypeCount; i++)
      if (     (req->memoryTypeBits & (1u << i))
            && (vk_memory.memoryTypes[i].propertyFlags & flags) == flags)
         break;
   if (i == vk_memory.memoryTypeCount)
      return false;
   memset(&info, 0, sizeof(info));
   info.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   info.allocationSize  = req->size;
   info.memoryTypeIndex = i;
   return vkf.vkAllocateMemory(vk->device, &info, NULL, mem) == VK_SUCCESS;
}

/* Command buffers go with the pool. */
static void vk_slot_free(struct vk_slot *s)
{
   VkDevice dev = vk->device;
   if (s->image.image_view)
      vkf.vkDestroyImageView(dev, s->image.image_view, NULL);
   if (s->image.create_info.image)
      vkf.vkDestroyImage(dev, s->image.create_info.image, NULL);
   if (s->image_memory)
      vkf.vkFreeMemory(dev, s->image_memory, NULL);
   if (s->buffer)
      vkf.vkDestroyBuffer(dev, s->buffer, NULL);
   if (s->buffer_memory)
      vkf.vkFreeMemory(dev, s->buffer_memory, NULL);
   if (s->fence)
      vkf.vkDestroyFence(dev, s->fence, NULL);
   if (s->semaphore)
      vkf.vkDestroySemaphore(dev, s->semaphore, NULL);
   memset(s, 0, sizeof(*s));
}

static bool vk_slot_init(struct vk_slot *s, unsigned fw, unsigned fh)
{
   VkImageCreateInfo image;
   VkBufferCreateInfo buffer;
   VkMemoryRequirements req;
   VkCommandBufferAllocateInfo cmd;
   VkFenceCreateInfo fence;
   VkSemaphoreCreateInfo sem;
   VkImageViewCreateInfo *view = &s->image.create_info;
   VkDevice dev                = vk->device;

   memset(&image, 0, sizeof(image));
   image.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   /* The frontend may view an 8-bit format as sRGB. */
   image.flags         = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
   image.imageType     = VK_IMAGE_TYPE_2D;
   image.format        = VK_FORMAT_B8G8R8A8_UNORM;
   image.extent.width  = fw;
   image.extent.height = fh;
   image.extent.depth  = 1;
   image.mipLevels     = 1;
   image.arrayLayers   = 1;
   image.samples       = VK_SAMPLE_COUNT_1_BIT;
   image.tiling        = VK_IMAGE_TILING_OPTIMAL;
   image.usage         = VK_IMAGE_USAGE_TRANSFER_SRC_BIT
      | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   image.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
   image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

   memset(&buffer, 0, sizeof(buffer));
   buffer.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer.size        = (VkDeviceSize)fw * fh * sizeof(uint32_t);
   buffer.usage       = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

   memset(view, 0, sizeof(*view));
   view->sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view->viewType                    = VK_IMAGE_VIEW_TYPE_2D;
   view->format                      = hw_vk_srgb
      ? VK_FORMAT_B8G8R8A8_SRGB : image.format;
   view->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   view->subresourceRange.levelCount = 1;
   view->subresourceRange.layerCount = 1;

   memset(&cmd, 0, sizeof(cmd));
   cmd.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd.commandPool        = vk_pool;
   cmd.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd.commandBufferCount = 1;
   memset(&fence, 0, sizeof(fence));
   fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   memset(&sem, 0, sizeof(sem));
   sem.sType   = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

   if (vkf.vkCreateImage(dev, &image, NULL, &view->image) != VK_SUCCESS)
      return false;
   vkf.vkGetImageMemoryRequirements(dev, view->image, &req);
   if (     !vk_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
               &s->image_memory)
         || vkf.vkBindImageMemory(dev, view->image, s->image_memory, 0)
            != VK_SUCCESS
         || vkf.vkCreateImageView(dev, view, NULL, &s->image.image_view)
            != VK_SUCCESS
         || vkf.vkCreateBuffer(dev, &buffer, NULL, &s->buffer) != VK_SUCCESS)
      return false;
   vkf.vkGetBufferMemoryRequirements(dev, s->buffer, &req);
   if (     !vk_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
               | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &s->buffer_memory)
         || vkf.vkBindBufferMemory(dev, s->buffer, s->buffer_memory, 0)
            != VK_SUCCESS
         || vkf.vkMapMemory(dev, s->buffer_memory, 0, VK_WHOLE_SIZE, 0,
            &s->mapped) != VK_SUCCESS
         || vkf.vkAllocateCommandBuffers(dev, &cmd, &s->cmd) != VK_SUCCESS
         || vkf.vkCreateFence(dev, &fence, NULL, &s->fence) != VK_SUCCESS
         || vkf.vkCreateSemaphore(dev, &sem, NULL, &s->semaphore)
            != VK_SUCCESS)
      return false;
   s->image.image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   return true;
}

#define VK_LOAD(name) ok = (vkf.name = (PFN_##name) \
      vk->get_device_proc_addr(vk->device, #name)) && ok

static void vk_context_reset(void)
{
   VkCommandPoolCreateInfo pool;
   PFN_vkGetPhysicalDeviceMemoryProperties get_memory;
   bool ok  = true;
   vk_ready = false;
   vk       = NULL;
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE,
               (void*)&vk)
         || !vk || vk->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN)
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] no Vulkan interface\n");
      return;
   }
   get_memory = (PFN_vkGetPhysicalDeviceMemoryProperties)
      vk->get_instance_proc_addr(vk->instance,
            "vkGetPhysicalDeviceMemoryProperties");
   VK_LOAD(vkCreateImage);
   VK_LOAD(vkDestroyImage);
   VK_LOAD(vkGetImageMemoryRequirements);
   VK_LOAD(vkBindImageMemory);
   VK_LOAD(vkCreateImageView);
   VK_LOAD(vkDestroyImageView);
   VK_LOAD(vkCreateBuffer);
   VK_LOAD(vkDestroyBuffer);
   VK_LOAD(vkGetBufferMemoryRequirements);
   VK_LOAD(vkBindBufferMemory);
   VK_LOAD(vkAllocateMemory);
   VK_LOAD(vkFreeMemory);
   VK_LOAD(vkMapMemory);
   VK_LOAD(vkCreateCommandPool);
   VK_LOAD(vkDestroyCommandPool);
   VK_LOAD(vkAllocateCommandBuffers);
   VK_LOAD(vkBeginCommandBuffer);
   VK_LOAD(vkEndCommandBuffer);
   VK_LOAD(vkCmdPipelineBarrier);
   VK_LOAD(vkCmdCopyBufferToImage);
   VK_LOAD(vkQueueSubmit);
   VK_LOAD(vkDeviceWaitIdle);
   VK_LOAD(vkCreateFence);
   VK_LOAD(vkDestroyFence);
   VK_LOAD(vkWaitForFences);
   VK_LOAD(vkResetFences);
   VK_LOAD(vkCreateSemaphore);
   VK_LOAD(vkDestroySemaphore);
   if (!ok || !get_memory)
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] Vulkan entry points missing\n");
      return;
   }
   get_memory(vk->gpu, &vk_memory);

   memset(&pool, 0, sizeof(pool));
   pool.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool.queueFamilyIndex = vk->queue_index;
   if (vkf.vkCreateCommandPool(vk->device, &pool, NULL, &vk_pool)
         != VK_SUCCESS)
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] no Vulkan command pool\n");
      return;
   }
   vk_ready = true;
   log_cb(RETRO_LOG_INFO, "[video_views] Vulkan context reset\n");
}

/* Half a second of waits, so a submission beside them is caught. */
static void vk_context_destroy(void)
{
   unsigned i;
   long long t0 = now_us();
   long long t1 = t0;
   if (!vk_ready)
      return;
   while (t1 - t0 < 500000)
   {
      vkf.vkDeviceWaitIdle(vk->device);
      t1 = now_us();
   }
   log_cb(RETRO_LOG_INFO,
         "[video_views] context_destroy waited on the device from %lld to %lld us\n",
         t0, t1);
   for (i = 0; i < VK_SLOTS; i++)
      vk_slot_free(&vk_slots[i]);
   vkf.vkDestroyCommandPool(vk->device, vk_pool, NULL);
   vk_pool  = VK_NULL_HANDLE;
   vk_ready = false;
}

/* Copies frame_buf into the image for this sync index and hands the
 * image over, behind a semaphore the copy signals. */
static bool vk_send(unsigned fw, unsigned fh)
{
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier barrier;
   VkBufferImageCopy region;
   VkSubmitInfo submit;
   VkResult res;
   struct vk_slot *s;
   uint32_t index;

   vk->wait_sync_index(vk->handle);
   index = vk->get_sync_index(vk->handle);
   if (index >= VK_SLOTS)
      return false;
   s = &vk_slots[index];
   if (!s->semaphore && !vk_slot_init(s, fw, fh))
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] Vulkan image %u not made\n",
            index);
      vk_slot_free(s);
      return false;
   }
   if (s->pending)
   {
      vkf.vkWaitForFences(vk->device, 1, &s->fence, VK_TRUE, UINT64_MAX);
      vkf.vkResetFences(vk->device, 1, &s->fence);
      s->pending = false;
   }
   memcpy(s->mapped, frame_buf, (size_t)fw * fh * sizeof(uint32_t));

   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   vkf.vkBeginCommandBuffer(s->cmd, &begin);

   memset(&barrier, 0, sizeof(barrier));
   barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
   barrier.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.image               = s->image.create_info.image;
   barrier.subresourceRange    = s->image.create_info.subresourceRange;
   vkf.vkCmdPipelineBarrier(s->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);

   memset(&region, 0, sizeof(region));
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width           = fw;
   region.imageExtent.height          = fh;
   region.imageExtent.depth           = 1;
   vkf.vkCmdCopyBufferToImage(s->cmd, s->buffer, barrier.image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

   barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
   barrier.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   barrier.newLayout     = s->image.image_layout;
   vkf.vkCmdPipelineBarrier(s->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL,
         1, &barrier);
   vkf.vkEndCommandBuffer(s->cmd);

   memset(&submit, 0, sizeof(submit));
   submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount   = 1;
   submit.pCommandBuffers      = &s->cmd;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores    = &s->semaphore;
   vk->lock_queue(vk->handle);
   res = vkf.vkQueueSubmit(vk->queue, 1, &submit, s->fence);
   vk->unlock_queue(vk->handle);
   if (res != VK_SUCCESS)
      return false;
   s->pending = true;
   vk->set_image(vk->handle, &s->image, 1, &s->semaphore,
         VK_QUEUE_FAMILY_IGNORED);
   return true;
}

static void log_status(unsigned status, int accepted, unsigned n)
{
   if ((int)status == last_status && accepted == last_accepted)
      return;
   log_cb(RETRO_LOG_INFO,
         "[video_views] presents=%d stereo=%d accepted=%d views=%u "
         "screens=%d images=%d\n",
         (status & RETRO_VIDEO_VIEWS_STATUS_PRESENTS) ? 1 : 0,
         (status & RETRO_VIDEO_VIEWS_STATUS_STEREO) ? 1 : 0, accepted, n,
         (status & RETRO_VIDEO_VIEWS_STATUS_SCREENS) ? 1 : 0,
         (status & RETRO_VIDEO_VIEWS_STATUS_IMAGES) ? 1 : 0);
   if (screens_kind != SCREENS_OFF)
      log_cb(RETRO_LOG_INFO, "[video_views] blend=0x%x\n", status
            & (RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA
             | RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD
             | RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY
             | RETRO_VIDEO_VIEWS_STATUS_BLEND_NONE));
   last_status   = (int)status;
   last_accepted = accepted;
}

/* Whether the grid draws eyes sized by the headset: software only,
 * where the frame is not tied to an image of the Vulkan modes. */
static bool grid_sized(void)
{
   return grid_scene && (vr_kind == VR_LOCAL || vr_kind == VR_STAGE)
      && hw_kind == HW_OFF
      && (map_kind == MAP_3DS || map_kind == MAP_3DS_FORCE);
}

/* The ds map has a third screen, right of the top one in the frame. */
static bool ds_three(void)
{
   return map_kind == MAP_DS && screens_kind == SCREENS_MODE
      && (   scr_modes[screens_mode].place == PLACE_THREE
          || scr_modes[screens_mode].place == PLACE_PAIR);
}

static void frame_size(unsigned *fw, unsigned *fh)
{
   if (eye_w)
   {
      *fw = 2 * eye_w;
      *fh = eye_h;
      return;
   }
   switch (map_kind)
   {
      case MAP_DS: *fw = ds_three() ? 512 : 256; *fh = 384; break;
      case MAP_VB: *fw = 768; *fh = 224; break;
      case MAP_CROP: *fw = CROP_W; *fh = CROP_H; break;
      default:     *fw = 800; *fh = 480; break;
   }
}

static unsigned build_map(struct retro_video_view *v, uint32_t *c,
      bool stereo)
{
   switch (map_kind)
   {
      case MAP_DS:
         v[0] = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
         v[1] = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
         c[0] = COL_GREEN;
         c[1] = COL_YELLOW;
         if (!ds_three())
            return 2;
         v[2] = mkview(256, 0, 256, 192, 2, RETRO_VIDEO_VIEW_EYE_NONE);
         c[2] = COL_RED;
         return 3;
      case MAP_VB:
         if (!stereo)
         {
            v[0] = mkview(0, 0, 384, 224, 0, RETRO_VIDEO_VIEW_EYE_NONE);
            c[0] = COL_GREEN;
            return 1;
         }
         v[0] = mkview(  0, 0, 384, 224, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
         v[1] = mkview(384, 0, 384, 224, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
         c[0] = COL_RED;
         c[1] = COL_BLUE;
         return 2;
      case MAP_CROP:
         /* The second screen lies past the rows threaded video keeps. */
         v[0] = mkview(0,   0, CROP_W, 480, 0, RETRO_VIDEO_VIEW_EYE_NONE);
         v[1] = mkview(0, 480, CROP_W, 480, 1, RETRO_VIDEO_VIEW_EYE_NONE);
         c[0] = COL_GREEN;
         c[1] = COL_YELLOW;
         return 2;
      case MAP_INVALID:
         /* A left eye with no right: the frontend must refuse it. */
         v[0] = mkview(0, 0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
         c[0] = COL_RED;
         return 1;
      default:
         if (eye_w)
         {
            v[0] = mkview(    0, 0, eye_w, eye_h, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
            v[1] = mkview(eye_w, 0, eye_w, eye_h, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
            c[0] = COL_RED;
            c[1] = COL_BLUE;
            return 2;
         }
         if (stereo || map_kind == MAP_3DS_FORCE)
         {
            v[0] = mkview(  0,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_LEFT);
            v[1] = mkview(400,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_RIGHT);
            v[2] = mkview(240, 240, 320, 240, 1, RETRO_VIDEO_VIEW_EYE_NONE);
            c[0] = COL_RED;
            c[1] = COL_BLUE;
            c[2] = COL_YELLOW;
            return 3;
         }
         v[0] = mkview(  0,   0, 400, 240, 0, RETRO_VIDEO_VIEW_EYE_NONE);
         v[1] = mkview(240, 240, 320, 240, 1, RETRO_VIDEO_VIEW_EYE_NONE);
         c[0] = COL_GREEN;
         c[1] = COL_YELLOW;
         return 2;
   }
}

static enum map_kind map_named(const char *name)
{
   if (!strcmp(name, "3ds_force"))
      return MAP_3DS_FORCE;
   if (!strcmp(name, "ds"))
      return MAP_DS;
   if (!strcmp(name, "vb"))
      return MAP_VB;
   if (!strcmp(name, "invalid"))
      return MAP_INVALID;
   if (!strcmp(name, "none"))
      return MAP_NONE;
   if (!strcmp(name, "crop"))
      return MAP_CROP;
   return MAP_3DS;
}

static void read_options(void)
{
   struct retro_variable var;
   var.key   = "video_views_test_hw";
   var.value = NULL;
   hw_kind      = HW_OFF;
   hw_gl_compat = false;
   hw_gles3     = false;
   hw_vk_srgb   = false;
#ifdef _WIN32
   hw_d3d11_srgb = false;
#endif
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "gl"))
         hw_kind = HW_GL;
      else if (!strcmp(var.value, "gl_compat"))
      {
         hw_kind      = HW_GL;
         hw_gl_compat = true;
      }
      else if (!strcmp(var.value, "gles3"))
      {
         hw_kind  = HW_GL;
         hw_gles3 = true;
      }
      else if (!strcmp(var.value, "gl_topleft"))
         hw_kind = HW_GL_TOPLEFT;
      else if (!strcmp(var.value, "vulkan"))
         hw_kind = HW_VULKAN;
      else if (!strcmp(var.value, "vulkan_keep"))
         hw_kind = HW_VULKAN_KEEP;
      else if (!strcmp(var.value, "vulkan_srgb"))
      {
         hw_kind    = HW_VULKAN;
         hw_vk_srgb = true;
      }
#ifdef _WIN32
      else if (!strcmp(var.value, "d3d11"))
         hw_kind = HW_D3D11;
      else if (!strcmp(var.value, "d3d11_srgb"))
      {
         hw_kind       = HW_D3D11;
         hw_d3d11_srgb = true;
      }
      else if (!strcmp(var.value, "d3d12"))
         hw_kind = HW_D3D12;
      else if (!strcmp(var.value, "d3d9"))
         hw_kind = HW_D3D9;
#endif
   }

   var.key   = "video_views_test_max";
   var.value = NULL;
   large_max = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
      && var.value && !strcmp(var.value, "large");

   var.key   = "video_views_test_pattern";
   var.value = NULL;
   pattern   = PATTERN_SOLID;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "checker"))
         pattern = PATTERN_CHECKER;
      else if (!strcmp(var.value, "noise"))
         pattern = PATTERN_NOISE;
   }
   if (hw_gles3 && pattern != PATTERN_SOLID)
      log_cb(RETRO_LOG_ERROR,
            "[video_views] gles3 can't upload a pattern: BGRA isn't GLES 3.0\n");

   var.key   = "video_views_test_format";
   var.value = NULL;
   rgb565    = false;
   hdr_fmt   = RETRO_PIXEL_FORMAT_XRGB8888;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      rgb565 = !strcmp(var.value, "rgb565");
      if (!strcmp(var.value, "hdr10"))
         hdr_fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
      else if (!strcmp(var.value, "scrgb"))
         hdr_fmt = RETRO_PIXEL_FORMAT_SCRGB_RGBA16F;
   }

   var.key   = "video_views_test_fps";
   var.value = NULL;
   core_fps  = 60.0;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      core_fps = atof(var.value);
   if (core_fps <= 0.0)
      core_fps = 60.0;

   var.key   = "video_views_test_vr";
   var.value = NULL;
   vr_kind   = VR_OFF;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "local"))
         vr_kind = VR_LOCAL;
      else if (!strcmp(var.value, "stage"))
         vr_kind = VR_STAGE;
      else if (!strcmp(var.value, "nopair"))
         vr_kind = VR_NOPAIR;
      else if (!strcmp(var.value, "poses"))
         vr_kind = VR_POSES;
   }

   var.key    = "video_views_test_vr_scene";
   var.value  = NULL;
   grid_scene = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
      && var.value && !strcmp(var.value, "grid");

   var.key   = "video_views_test_vr_scene_size";
   var.value = NULL;
   grid_cap  = 512;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      unsigned n = (unsigned)atoi(var.value);
      if (n >= 384 && n <= GRID_MAX)
         grid_cap = n;
   }

   var.key      = "video_views_test_screens";
   var.value    = NULL;
   screens_kind = SCREENS_OFF;
   screens_next = 0;
   screens_switched = false;
   screens_gap_logged = 0;
   scr_rotation = 4;
   vmu_held     = 0;
   max_raised   = false;
   vmu_lent     = NULL;
   screens_logged_left_out = SCR_LEFT_OUT_NONE;
   stack_held = stack_lent = stack_writes = stack_phase = 0;
   stack_switch_send = 0;
   stack_prev_sent = SCR_LEFT_OUT_NONE;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      unsigned i;
      if (!strcmp(var.value, "rules"))
         screens_kind = SCREENS_RULES;
      else if (screens_mode_named(var.value))
         screens_kind = SCREENS_MODE;
      else
         for (i = 0; i < sizeof(stack_names) / sizeof(stack_names[0]); i++)
            if (!strcmp(var.value, stack_names[i]))
            {
               stack_kind   = (enum stack_kind)i;
               screens_kind = SCREENS_STACK;
               break;
            }
   }

   var.key   = "video_views_test_image";
   var.value = NULL;
   vmu_copy  = environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var)
      && var.value && !strcmp(var.value, "copy");

   var.key   = "video_views_test_image_sharp";
   var.value = NULL;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var))
      var.value = NULL;
   vmu_flip  = var.value && !strcmp(var.value, "flip");
   vmu_late  = var.value && !strcmp(var.value, "late");
   vmu_late_settled = false;
   vmu_sharp = !vmu_flip && !vmu_late
      && !(var.value && !strcmp(var.value, "off"));

   var.key   = "video_views_test_map";
   var.value = NULL;
   map_kind  = MAP_3DS;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      map_kind = map_named(var.value);

   var.key         = "video_views_test_map_change";
   var.value       = NULL;
   map_change_left = -1;
   map_changed     = false;
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) || !var.value
         || !strcmp(var.value, "off"))
      return;
   map_change      = map_named(var.value);
   var.key         = "video_views_test_map_change_frame";
   var.value       = NULL;
   map_change_left = 60;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      map_change_left = atoi(var.value);
   if (map_change_left < 0)
      map_change_left = 60;
}

/* A core may show or hide options by the views status; this one only
 * logs it, for the e2e checks that the frontend asks after a change. */
static bool options_update_display(void)
{
   unsigned status = 0;
   if (!environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status))
      status = 0;
   log_cb(RETRO_LOG_INFO, "[video_views] options display status=%u\n",
         status);
   return false;
}

void retro_set_environment(retro_environment_t cb)
{
   static const struct retro_variable vars[] = {
      { "video_views_test_map",
        "View map; 3ds|3ds_force|ds|vb|invalid|none|crop" },
      { "video_views_test_map_change",
        "View map after a set frame; off|3ds|3ds_force|ds|vb|invalid|none|crop" },
      { "video_views_test_map_change_frame",
        "Frames before the map changes; 60|5|10|30|180|300|600" },
      { "video_views_test_hw",
        "Hardware rendering; off|gl|gl_topleft|gl_compat|vulkan|vulkan_keep|vulkan_srgb|d3d11|d3d11_srgb|d3d12|d3d9|gles3" },
      { "video_views_test_max",
        "Declared maximum size; normal|large" },
      { "video_views_test_fps",
        "Frame rate; 60|10|16" },
      { "video_views_test_pattern",
        "View fill; solid|checker|noise" },
      { "video_views_test_format",
        "Software pixel format; xrgb8888|rgb565|hdr10|scrgb" },
      { "video_views_test_vr",
        "Head tracking; off|local|stage|nopair|poses" },
      { "video_views_test_vr_scene",
        "Head tracking scene; solid|grid" },
      { "video_views_test_vr_scene_size",
        "Grid eye size, at most; 512|384|768|1024" },
      { "video_views_test_screens",
        "ds map screens; off|rules|no_input|no_input_off"
        "|shown|hidden|over|over_half|over_blank|over_blank_half|blank"
        "|blank_late|absent|absent_back|none_shown|hide_null"
        "|no_input_null|blank_null|over_no_input|shown_sized|image"
        "|image_noshader|image_over|image_over_half|image_over_blank"
        "|image_over_bottom_half|image_over_bottom_blank_half|image_null"
        "|image_restart|image_lend_open|layer|layer_sent|image_turned"
        "|image_upright_turned|upright_turned|upright_over|noshader"
        "|noshader_inset|noshader_restart|sharp_view|integer|hide_back"
        "|blank_back|hide_churn|sharp_late|image_aspect"
        "|pair|emphasis|order|three|emphasis-flip"
        "|stack_styles|stack_order|stack_alpha|stack_blank|stack_blank_root"
        "|stack_placement|stack_absent|stack_layer_off|stack_crop|stack_derived"
        "|stack_over_game|stack_over_art|stack_turn|stack_turn_back"
        "|stack_upright_root|stack_image_root|stack_turn_aim"
        "|stack_stereo|stack_preset|stack_state|stack_gl_edge|stack_repeat"
        "|stack_switch|stack_nolayer|stack_srgb|stack_hdr_raw|stack_hdr"
        "|stack_window|stack_window_repeat|stack_xr|stack_tracked" },
      { "video_views_test_image",
        "Image screen pixels; lend|copy" },
      { "video_views_test_image_sharp",
        "Image screen SHARP; on|off|flip|late" },
      { NULL, NULL }
   };
   struct retro_log_callback logging;
   struct retro_core_options_update_display_callback update_display;
   bool no_content = true;

   environ_cb = cb;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_content);
   cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void*)vars);
   log_cb = fallback_log;
   if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging) && logging.log)
      log_cb = logging.log;
   update_display.callback = options_update_display;
   cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK,
         &update_display);
}

void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

void retro_init(void) { }
void retro_deinit(void)
{
   free(frame_hdr);
   frame_hdr = NULL;
}
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
   const char *name = getenv("VIDEO_VIEWS_TEST_LIBRARY_NAME");
   memset(info, 0, sizeof(*info));
   info->library_name     = (name && *name) ? name : "video_views test";
   info->library_version  = "1";
   info->valid_extensions = "";
   info->need_fullpath    = false;
   info->block_extract    = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   unsigned fw, fh;
   frame_size(&fw, &fh);
   memset(info, 0, sizeof(*info));
   info->geometry.base_width   = fw;
   info->geometry.base_height  = fh;
   info->geometry.max_width    = large_max ? LARGE_MAX_W : MAX_W;
   info->geometry.max_height   = large_max ? LARGE_MAX_H : MAX_H;
   if (max_raised)
   {
      info->geometry.max_width  = RAISED_MAX;
      info->geometry.max_height = RAISED_MAX;
   }
   if (grid_sized())
   {
      if (info->geometry.max_width < 2 * grid_cap)
         info->geometry.max_width = 2 * grid_cap;
      if (info->geometry.max_height < grid_cap)
         info->geometry.max_height = grid_cap;
   }
   info->geometry.aspect_ratio = (float)fw / (float)fh;
   info->timing.fps            = core_fps;
   info->timing.sample_rate    = 48000.0;
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
   (void)port;
   (void)device;
}

void retro_reset(void) { }

static void log_pads(void)
{
   unsigned p;
   for (p = 0; p < 2; p++)
   {
      int s[7];
      s[0] = (int)(uint16_t)input_state_cb(p, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_MASK);
      s[1] = input_state_cb(p, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
      s[2] = input_state_cb(p, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
      s[3] = input_state_cb(p, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
      s[4] = input_state_cb(p, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
      s[5] = input_state_cb(p, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
      s[6] = input_state_cb(p, RETRO_DEVICE_ANALOG,
            RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
      if (pad_logged[p] && !memcmp(s, last_pad[p], sizeof(s)))
         continue;
      log_cb(RETRO_LOG_INFO,
            "[video_views] pad port=%u buttons=0x%04x lx=%d ly=%d rx=%d ry=%d l2=%d r2=%d\n",
            p, (unsigned)s[0], s[1], s[2], s[3], s[4], s[5], s[6]);
      memcpy(last_pad[p], s, sizeof(s));
      pad_logged[p] = true;
   }
}

static void log_lightgun(unsigned fw, unsigned fh)
{
   int s[4];
   int cx = -1;
   int cy = -1;
   s[0] = input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0,
         RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
   s[1] = input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0,
         RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
   s[2] = input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0,
         RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) ? 1 : 0;
   s[3] = input_state_cb(0, RETRO_DEVICE_LIGHTGUN, 0,
         RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) ? 1 : 0;
   if (gun_logged && !memcmp(s, last_gun, sizeof(s)))
      return;
   if (!s[2])
   {
      cx = (int)(((long)s[0] + 0x7fff) * (long)(fw - 1) / 0xfffe);
      cy = (int)(((long)s[1] + 0x7fff) * (long)(fh - 1) / 0xfffe);
   }
   log_cb(RETRO_LOG_INFO,
         "[video_views] lightgun x=%d y=%d offscreen=%d trigger=%d packed=(%d,%d)\n",
         s[0], s[1], s[2], s[3], cx, cy);
   memcpy(last_gun, s, sizeof(s));
   gun_logged = true;
}

/* Pointer @idx logged when it changes; 1 is the second finger, for
 * touches on two displays at once. True while pressed, at @cx,@cy in
 * the frame. */
static bool log_pointer(unsigned idx, unsigned fw, unsigned fh,
      unsigned *cx, unsigned *cy)
{
   const char *name = idx ? "pointer1" : "pointer";
   int16_t x        = input_state_cb(0, RETRO_DEVICE_POINTER, idx,
         RETRO_DEVICE_ID_POINTER_X);
   int16_t y        = input_state_cb(0, RETRO_DEVICE_POINTER, idx,
         RETRO_DEVICE_ID_POINTER_Y);
   int pressed      = input_state_cb(0, RETRO_DEVICE_POINTER, idx,
         RETRO_DEVICE_ID_POINTER_PRESSED) ? 1 : 0;
   *cx = (unsigned)(((long)x + 0x7fff) * (long)(fw - 1) / 0xfffe);
   *cy = (unsigned)(((long)y + 0x7fff) * (long)(fh - 1) / 0xfffe);
   if (pressed)
   {
      if (     x != last_px[idx] || y != last_py[idx]
            || pressed != last_pressed[idx])
         log_cb(RETRO_LOG_INFO,
               "[video_views] %s x=%d y=%d pressed=1 packed=(%u,%u)\n",
               name, x, y, *cx, *cy);
   }
   else if (last_pressed[idx] == 1)
      log_cb(RETRO_LOG_INFO, "[video_views] %s pressed=0\n", name);
   last_px[idx]      = x;
   last_py[idx]      = y;
   last_pressed[idx] = pressed;
   return pressed != 0;
}

/* A port rumbles while it holds Start; each port at its own strength. */
static void update_rumble(void)
{
   static const uint16_t strong[2] = { 0xC000, 0x8000 };
   static const uint16_t weak[2]   = { 0x4000, 0x2000 };
   unsigned p;
   if (!rumble.set_rumble_state)
      return;
   for (p = 0; p < 2; p++)
   {
      unsigned on = ((unsigned)last_pad[p][0] >> RETRO_DEVICE_ID_JOYPAD_START) & 1;
      if (on == last_rumble[p])
         continue;
      rumble.set_rumble_state(p, RETRO_RUMBLE_STRONG, on ? strong[p] : 0);
      rumble.set_rumble_state(p, RETRO_RUMBLE_WEAK,   on ? weak[p]   : 0);
      log_cb(RETRO_LOG_INFO, "[video_views] rumble port=%u strong=%u weak=%u\n",
            p, on ? (unsigned)strong[p] : 0u, on ? (unsigned)weak[p] : 0u);
      last_rumble[p] = on;
   }
}

#ifdef _WIN32
/* The D3D11 mode: frame_buf uploaded into a texture per sync index,
 * exactly the frame's size, and handed over with set_texture. */
#define D3D_TEXTURES 8
static const struct retro_hw_render_interface_d3d11 *d3d;
static ID3D11Texture2D *d3d_tex[D3D_TEXTURES];
static unsigned d3d_dims[D3D_TEXTURES];
static struct retro_hw_render_context_negotiation_interface_d3d11 d3d_nego;

static void d3d_context_reset(void)
{
   d3d = NULL;
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE,
               (void*)&d3d)
         || !d3d
         || d3d->interface_type    != RETRO_HW_RENDER_INTERFACE_D3D11
         || d3d->interface_version <  RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2)
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] no D3D11 interface version 2\n");
      d3d = NULL;
   }
}

static void d3d_context_destroy(void)
{
   unsigned i;
   for (i = 0; i < D3D_TEXTURES; i++)
   {
      if (d3d_tex[i])
         d3d_tex[i]->lpVtbl->Release(d3d_tex[i]);
      d3d_tex[i]  = NULL;
      d3d_dims[i] = 0;
   }
   d3d = NULL;
}

/* With the large maximum the frame is drawn into the corner of a
 * texture of the regular maximum's size, as a core rendering at a
 * varying resolution does. */
static bool d3d_send(unsigned fw, unsigned fh)
{
   unsigned i, k;
   D3D11_BOX box;
   ID3D11DeviceContext *ctx;
   unsigned tw = (large_max && fw <= MAX_W && fh <= MAX_H) ? MAX_W : fw;
   unsigned th = (large_max && fw <= MAX_W && fh <= MAX_H) ? MAX_H : fh;
   if (!d3d)
      return false;
   i = d3d->get_sync_index(d3d->handle);
   if (i >= D3D_TEXTURES)
      return false;
   d3d->wait_sync_index(d3d->handle);
   /* Always taken; true only says the frontend has used the context,
    * and an upload binds nothing. */
   d3d->lock_context(d3d->handle);
   if (!d3d_tex[i] || d3d_dims[i] != (tw << 16 | th))
   {
      D3D11_TEXTURE2D_DESC desc;
      if (d3d_tex[i])
         d3d_tex[i]->lpVtbl->Release(d3d_tex[i]);
      d3d_tex[i]              = NULL;
      memset(&desc, 0, sizeof(desc));
      desc.Width              = tw;
      desc.Height             = th;
      desc.MipLevels          = 1;
      desc.ArraySize          = 1;
      desc.Format             = hw_d3d11_srgb
         ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
      desc.SampleDesc.Count   = 1;
      desc.Usage              = D3D11_USAGE_DEFAULT;
      desc.BindFlags          = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(d3d->device->lpVtbl->CreateTexture2D(d3d->device, &desc,
                  NULL, &d3d_tex[i])))
      {
         d3d_tex[i] = NULL;
         d3d->unlock_context(d3d->handle);
         return false;
      }
      d3d_dims[i] = tw << 16 | th;
   }
   /* XRGB: the X byte is the texture's alpha. */
   for (k = 0; k < fw * fh; k++)
      frame_buf[k] |= 0xFF000000u;
   ctx        = d3d->context;
   box.left   = 0;
   box.top    = 0;
   box.front  = 0;
   box.right  = fw;
   box.bottom = fh;
   box.back   = 1;
   ctx->lpVtbl->UpdateSubresource(ctx, (ID3D11Resource*)d3d_tex[i], 0,
         &box, frame_buf, fw * sizeof(uint32_t), 0);
   d3d->set_texture(d3d->handle, d3d_tex[i]);
   d3d->unlock_context(d3d->handle);
   return true;
}

/* The D3D9 mode: frame_buf written into a system memory surface and
 * copied with UpdateSurface into a render target texture per sync
 * index, then handed over with set_texture. With the large maximum the
 * textures are the regular maximum's size, as in the D3D11 mode. */
static const struct retro_hw_render_interface_d3d9 *d9;
static LPDIRECT3DTEXTURE9 d9_tex[D3D_TEXTURES];
static unsigned           d9_dims[D3D_TEXTURES];
static LPDIRECT3DSURFACE9 d9_sys;
static unsigned           d9_sys_dims;

static void d9_context_destroy(void)
{
   unsigned i;
   if (d9)
      d9->lock_context(d9->handle);
   for (i = 0; i < D3D_TEXTURES; i++)
   {
      if (d9_tex[i])
         d9_tex[i]->lpVtbl->Release(d9_tex[i]);
      d9_tex[i]  = NULL;
      d9_dims[i] = 0;
   }
   if (d9_sys)
      d9_sys->lpVtbl->Release(d9_sys);
   d9_sys      = NULL;
   d9_sys_dims = 0;
   if (d9)
      d9->unlock_context(d9->handle);
   d9 = NULL;
}

static void d9_context_reset(void)
{
   d9 = NULL;
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE,
               (void*)&d9)
         || !d9
         || d9->interface_type    != RETRO_HW_RENDER_INTERFACE_D3D9
         || d9->interface_version <  RETRO_HW_RENDER_INTERFACE_D3D9_VERSION)
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] no D3D9 interface\n");
      d9 = NULL;
   }
}

static bool d9_send(unsigned fw, unsigned fh)
{
   unsigned i, y;
   RECT rect;
   POINT at;
   D3DLOCKED_RECT lr;
   LPDIRECT3DSURFACE9 level = NULL;
   LPDIRECT3DDEVICE9 dev;
   unsigned tw = (large_max && fw <= MAX_W && fh <= MAX_H) ? MAX_W : fw;
   unsigned th = (large_max && fw <= MAX_W && fh <= MAX_H) ? MAX_H : fh;
   bool ok     = false;
   if (!d9)
      return false;
   i = d9->get_sync_index(d9->handle);
   if (i >= D3D_TEXTURES)
      return false;
   d9->wait_sync_index(d9->handle);
   d9->lock_context(d9->handle);
   dev = d9->device;
   if (!d9_tex[i] || d9_dims[i] != (tw << 16 | th))
   {
      if (d9_tex[i])
         d9_tex[i]->lpVtbl->Release(d9_tex[i]);
      d9_tex[i]  = NULL;
      d9_dims[i] = 0;
      if (FAILED(dev->lpVtbl->CreateTexture(dev, tw, th, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &d9_tex[i], NULL)))
         d9_tex[i] = NULL;
      else
         d9_dims[i] = tw << 16 | th;
   }
   if (!d9_sys || d9_sys_dims != (fw << 16 | fh))
   {
      if (d9_sys)
         d9_sys->lpVtbl->Release(d9_sys);
      d9_sys_dims = 0;
      if (FAILED(dev->lpVtbl->CreateOffscreenPlainSurface(dev, fw, fh,
                  D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &d9_sys, NULL)))
         d9_sys = NULL;
      else
         d9_sys_dims = fw << 16 | fh;
   }
   if (     d9_tex[i] && d9_sys
         && SUCCEEDED(d9_sys->lpVtbl->LockRect(d9_sys, &lr, NULL, 0)))
   {
      for (y = 0; y < fh; y++)
         memcpy((uint8_t*)lr.pBits + (size_t)y * lr.Pitch,
               frame_buf + (size_t)y * fw, fw * sizeof(uint32_t));
      d9_sys->lpVtbl->UnlockRect(d9_sys);
      rect.left   = 0;
      rect.top    = 0;
      rect.right  = (LONG)fw;
      rect.bottom = (LONG)fh;
      at.x        = 0;
      at.y        = 0;
      if (     SUCCEEDED(d9_tex[i]->lpVtbl->GetSurfaceLevel(d9_tex[i], 0,
                  &level))
            && SUCCEEDED(dev->lpVtbl->UpdateSurface(dev, d9_sys, &rect,
                  level, &at)))
      {
         d9->set_texture(d9->handle, d9_tex[i]);
         ok = true;
      }
      if (level)
         level->lpVtbl->Release(level);
   }
   d9->unlock_context(d9->handle);
   return ok;
}

/* The D3D12 mode: frame_buf copied through an upload buffer into a
 * texture per sync index, on the frontend's queue, and handed over with
 * set_texture_fenced and the fence the copy signals. With the large
 * maximum the textures are the regular maximum's size, as in the D3D11
 * mode. */
static const struct retro_hw_render_interface_d3d12 *d12;
static ID3D12Resource            *d12_tex[D3D_TEXTURES];
static unsigned                   d12_dims[D3D_TEXTURES];
static ID3D12Resource            *d12_upload;
static size_t                     d12_upload_size;
static ID3D12CommandAllocator    *d12_alloc;
static ID3D12GraphicsCommandList *d12_list;
static ID3D12Fence               *d12_fence;
static HANDLE                     d12_event;
static UINT64                     d12_value;
static struct retro_hw_render_context_negotiation_interface_d3d12 d12_nego;

/* The last copy has executed: its upload buffer and list are free. */
static void d12_wait(void)
{
   if (!d12_fence || d12_fence->lpVtbl->GetCompletedValue(d12_fence) >= d12_value)
      return;
   d12_fence->lpVtbl->SetEventOnCompletion(d12_fence, d12_value, d12_event);
   WaitForSingleObject(d12_event, INFINITE);
}

static void d12_context_destroy(void)
{
   unsigned i;
   d12_wait();
   for (i = 0; i < D3D_TEXTURES; i++)
   {
      if (d12_tex[i])
         d12_tex[i]->lpVtbl->Release(d12_tex[i]);
      d12_tex[i]  = NULL;
      d12_dims[i] = 0;
   }
   if (d12_upload)
      d12_upload->lpVtbl->Release(d12_upload);
   if (d12_list)
      d12_list->lpVtbl->Release(d12_list);
   if (d12_alloc)
      d12_alloc->lpVtbl->Release(d12_alloc);
   if (d12_fence)
      d12_fence->lpVtbl->Release(d12_fence);
   if (d12_event)
      CloseHandle(d12_event);
   d12_upload      = NULL;
   d12_upload_size = 0;
   d12_list        = NULL;
   d12_alloc       = NULL;
   d12_fence       = NULL;
   d12_event       = NULL;
   d12_value       = 0;
   d12             = NULL;
}

static void d12_context_reset(void)
{
   ID3D12Device *dev;
   d12 = NULL;
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE,
               (void*)&d12)
         || !d12
         || d12->interface_type    != RETRO_HW_RENDER_INTERFACE_D3D12
         || d12->interface_version <  RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2)
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] no D3D12 interface version 2\n");
      d12 = NULL;
      return;
   }
   dev       = d12->device;
   d12_event = CreateEvent(NULL, FALSE, FALSE, NULL);
   if (     !d12_event
         || FAILED(dev->lpVtbl->CreateCommandAllocator(dev,
               D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
               (void**)&d12_alloc))
         || FAILED(dev->lpVtbl->CreateCommandList(dev, 0,
               D3D12_COMMAND_LIST_TYPE_DIRECT, d12_alloc, NULL,
               &IID_ID3D12GraphicsCommandList, (void**)&d12_list))
         || FAILED(dev->lpVtbl->CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE,
               &IID_ID3D12Fence, (void**)&d12_fence)))
   {
      log_cb(RETRO_LOG_ERROR, "[video_views] D3D12 setup failed\n");
      d12_context_destroy();
      return;
   }
   d12_list->lpVtbl->Close(d12_list);
}

static void d12_barrier(ID3D12Resource *res, D3D12_RESOURCE_STATES before,
      D3D12_RESOURCE_STATES after)
{
   D3D12_RESOURCE_BARRIER b;
   memset(&b, 0, sizeof(b));
   b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource   = res;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = before;
   b.Transition.StateAfter  = after;
   d12_list->lpVtbl->ResourceBarrier(d12_list, 1, &b);
}

static bool d12_send(unsigned fw, unsigned fh)
{
   unsigned i, j;
   uint8_t *dst;
   ID3D12CommandList *lists[1];
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   D3D12_TEXTURE_COPY_LOCATION from, to;
   D3D12_RANGE none;
   ID3D12Device *dev;
   unsigned tw    = (large_max && fw <= MAX_W && fh <= MAX_H) ? MAX_W : fw;
   unsigned th    = (large_max && fw <= MAX_W && fh <= MAX_H) ? MAX_H : fh;
   unsigned pitch = (fw * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1)
      & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
   size_t   size  = (size_t)pitch * fh;
   if (!d12)
      return false;
   dev = d12->device;
   i   = d12->get_sync_index(d12->handle);
   if (i >= D3D_TEXTURES)
      return false;
   d12->wait_sync_index(d12->handle);
   d12_wait();

   memset(&heap, 0, sizeof(heap));
   memset(&desc, 0, sizeof(desc));
   desc.DepthOrArraySize = 1;
   desc.MipLevels        = 1;
   desc.SampleDesc.Count = 1;
   if (!d12_tex[i] || d12_dims[i] != (tw << 16 | th))
   {
      if (d12_tex[i])
         d12_tex[i]->lpVtbl->Release(d12_tex[i]);
      d12_tex[i]       = NULL;
      heap.Type        = D3D12_HEAP_TYPE_DEFAULT;
      desc.Dimension   = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      desc.Width       = tw;
      desc.Height      = th;
      desc.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;
      if (FAILED(dev->lpVtbl->CreateCommittedResource(dev, &heap,
                  D3D12_HEAP_FLAG_NONE, &desc, d12->required_state, NULL,
                  &IID_ID3D12Resource, (void**)&d12_tex[i])))
      {
         d12_tex[i] = NULL;
         return false;
      }
      d12_dims[i] = tw << 16 | th;
   }
   if (d12_upload_size < size)
   {
      if (d12_upload)
         d12_upload->lpVtbl->Release(d12_upload);
      d12_upload       = NULL;
      d12_upload_size  = 0;
      heap.Type        = D3D12_HEAP_TYPE_UPLOAD;
      desc.Dimension   = D3D12_RESOURCE_DIMENSION_BUFFER;
      desc.Width       = size;
      desc.Height      = 1;
      desc.Format      = DXGI_FORMAT_UNKNOWN;
      desc.Layout      = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      if (FAILED(dev->lpVtbl->CreateCommittedResource(dev, &heap,
                  D3D12_HEAP_FLAG_NONE, &desc,
                  D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                  &IID_ID3D12Resource, (void**)&d12_upload)))
      {
         d12_upload = NULL;
         return false;
      }
      d12_upload_size = size;
   }

   /* XRGB: the X byte is the texture's alpha. */
   none.Begin = 0;
   none.End   = 0;
   if (FAILED(d12_upload->lpVtbl->Map(d12_upload, 0, &none, (void**)&dst)))
      return false;
   for (j = 0; j < fh; j++)
   {
      unsigned k;
      uint32_t *row = (uint32_t*)(dst + (size_t)j * pitch);
      for (k = 0; k < fw; k++)
         row[k] = frame_buf[j * fw + k] | 0xFF000000u;
   }
   d12_upload->lpVtbl->Unmap(d12_upload, 0, NULL);

   d12_alloc->lpVtbl->Reset(d12_alloc);
   d12_list->lpVtbl->Reset(d12_list, d12_alloc, NULL);
   d12_barrier(d12_tex[i], d12->required_state,
         D3D12_RESOURCE_STATE_COPY_DEST);
   memset(&from, 0, sizeof(from));
   memset(&to, 0, sizeof(to));
   from.pResource                          = d12_upload;
   from.Type                               = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   from.PlacedFootprint.Footprint.Format   = DXGI_FORMAT_B8G8R8A8_UNORM;
   from.PlacedFootprint.Footprint.Width    = fw;
   from.PlacedFootprint.Footprint.Height   = fh;
   from.PlacedFootprint.Footprint.Depth    = 1;
   from.PlacedFootprint.Footprint.RowPitch = pitch;
   to.pResource                            = d12_tex[i];
   to.Type                                 = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   d12_list->lpVtbl->CopyTextureRegion(d12_list, &to, 0, 0, 0, &from, NULL);
   d12_barrier(d12_tex[i], D3D12_RESOURCE_STATE_COPY_DEST,
         d12->required_state);
   d12_list->lpVtbl->Close(d12_list);
   lists[0] = (ID3D12CommandList*)d12_list;
   d12->queue->lpVtbl->ExecuteCommandLists(d12->queue, 1, lists);
   d12->queue->lpVtbl->Signal(d12->queue, d12_fence, ++d12_value);
   d12->set_texture_fenced(d12->handle, d12_tex[i],
         DXGI_FORMAT_B8G8R8A8_UNORM, d12_fence, d12_value);
   return true;
}
#endif

/* The pose calls, as a VR core makes them before drawing; what changed
 * is logged, rounded so a still headset logs once. */
static void read_vr(void)
{
   unsigned i;
   float e[14];
   struct retro_vr_frame_state fs;
   struct retro_vr_head_pose head;

   memset(&fs, 0, sizeof(fs));
   vr_fs_ok = environ_cb(RETRO_ENVIRONMENT_GET_VR_FRAME_STATE, &fs);
   if (vr_fs_ok)
   {
      vr_fs = fs;
      if (fs.flags)
         log_cb(RETRO_LOG_INFO, "[video_views] vr frame flags=%u\n",
               (unsigned)fs.flags);
      for (i = 0; i < 3; i++)
      {
         e[i]     = fs.eyes[0].position[i];
         e[i + 3] = fs.eyes[1].position[i];
      }
      for (i = 0; i < 4; i++)
      {
         e[i + 6]  = fs.eyes[0].fov_tan[i];
         e[i + 10] = fs.eyes[1].fov_tan[i];
      }
      for (i = 0; i < 14; i++)
         e[i] = (float)((long)(e[i] * 100000.0f + (e[i] < 0 ? -0.5f : 0.5f)))
            / 100000.0f;
      if (!eyes_logged || memcmp(e, last_eyes, sizeof(e)))
      {
         log_cb(RETRO_LOG_INFO,
               "[video_views] vr eyes frame=%u left=%.5f,%.5f,%.5f "
               "right=%.5f,%.5f,%.5f fov=%.5f,%.5f,%.5f,%.5f "
               "rfov=%.5f,%.5f,%.5f,%.5f\n",
               frames_run, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7],
               e[8], e[9], e[10], e[11], e[12], e[13]);
         memcpy(last_eyes, e, sizeof(e));
         eyes_logged = true;
      }
   }
   memset(&head, 0, sizeof(head));
   if (     environ_cb(RETRO_ENVIRONMENT_GET_VR_HEAD_POSE, &head)
         && head.flags != last_head_flags)
   {
      log_cb(RETRO_LOG_INFO, "[video_views] vr head flags=%u\n",
            (unsigned)head.flags);
      last_head_flags = head.flags;
   }
}

#define SCENE_EYE_HEIGHT 1.6f
#define SCENE_WALL_Z    -2.0f

/* Every mix is a convex blend, so the channels stay within 0..1. */
static uint32_t scene_rgb(float r, float g, float b)
{
   return ((uint32_t)(r * 255.0f) << 16) | ((uint32_t)(g * 255.0f) << 8)
      | (uint32_t)(b * 255.0f);
}

static float scene_abs(float x)
{
   return x < 0.0f ? -x : x;
}

static float scene_clamp01(float x)
{
   return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

/* Coverage of a pixel fp wide by a line of half-width w, dist from its
 * centre; past a spacing of step it settles at the line's density. */
static float scene_line(float dist, float w, float fp, float step)
{
   float cov, m;
   if (fp < step * 0.5f && dist >= w + fp * 0.5f)
      return 0.0f;
   cov = scene_clamp01((w + fp * 0.5f - dist) / fp);
   if (cov > 2.0f * w / fp)
      cov = 2.0f * w / fp;
   m   = scene_clamp01((fp - step * 0.5f) / (step * 0.5f));
   return cov + (scene_clamp01(2.0f * w / step) - cov) * m;
}

static void scene_mix(float *c, float r, float g, float b, float a)
{
   if (a <= 0.0f)
      return;
   c[0] += (r - c[0]) * a;
   c[1] += (g - c[1]) * a;
   c[2] += (b - c[2]) * a;
}

static void scene_sky(float *c, float elev)
{
   float t = elev < 0.0f ? 0.0f : (elev > 1.0f ? 1.0f : elev);
   c[0] = 0.62f - 0.40f * t;
   c[1] = 0.70f - 0.32f * t;
   c[2] = 0.78f - 0.14f * t;
}

/* Colour of the world ray o + t * d; the floor is the plane y = fy.
 * ps is the pixel's size on the eye's z = -1 plane, for edge coverage. */
static uint32_t scene_ray(const float *o, const float *d, float fy,
      float ps)
{
   float c[3], hx, hz, w, fp, a, tw, tf, qx, qz, fx, fz;
   long ix, iz;
   float ad1 = scene_abs(d[1]);

   tf = (d[1] < 0.0f && o[1] > fy) ? (fy - o[1]) / d[1] : -1.0f;
   tw = (d[2] < 0.0f && o[2] > SCENE_WALL_Z)
      ? (SCENE_WALL_Z - o[2]) / d[2] : -1.0f;

   /* Past the fog only the horizon shows, and the casts below stay
    * in range. */
   if (tf >= 40.0f)
      scene_sky(c, 0.0f);
   else if (tf <= 0.0f)
      scene_sky(c, d[1] / (scene_abs(d[0]) + ad1 + scene_abs(d[2])) * 2.0f);
   else
   {
      hx = o[0] + tf * d[0];
      hz = o[2] + tf * d[2];
      /* The footprint along the floor, which the grazing view stretches. */
      fp = tf * ps / ad1;
      w  = 0.008f;
      /* Faint checker under the grid lines, flat where it is too fine.
       * The half-metre index gives the checker cell and which lines are
       * the thick metre ones. */
      qx = (hx + 1024.0f) * 2.0f;
      qz = (hz + 1024.0f) * 2.0f;
      ix = (long)qx;
      iz = (long)qz;
      fx = qx - (float)ix;
      fz = qz - (float)iz;
      if (((ix >> 1) + (iz >> 1)) & 1)
      {
         c[0] = 0.26f;
         c[1] = 0.30f;
         c[2] = 0.28f;
      }
      else
      {
         c[0] = 0.32f;
         c[1] = 0.36f;
         c[2] = 0.34f;
      }
      scene_mix(c, 0.29f, 0.33f, 0.31f, scene_clamp01(fp));
      if (fx > 0.5f)
      {
         fx = 1.0f - fx;
         ix++;
      }
      if (fz > 0.5f)
      {
         fz = 1.0f - fz;
         iz++;
      }
      if (ix & 1)
         a = scene_line(fx * 0.5f, w, fp, 0.5f);
      else
         a = scene_line(fx * 0.5f, w * 2.5f, fp, 1.0f);
      scene_mix(c, ix & 1 ? 0.55f : 0.80f, ix & 1 ? 0.58f : 0.82f,
            ix & 1 ? 0.58f : 0.80f, a);
      if (iz & 1)
         a = scene_line(fz * 0.5f, w, fp, 0.5f);
      else
         a = scene_line(fz * 0.5f, w * 2.5f, fp, 1.0f);
      scene_mix(c, iz & 1 ? 0.55f : 0.80f, iz & 1 ? 0.58f : 0.82f,
            iz & 1 ? 0.58f : 0.80f, a);
      /* Axes: X red, Z blue, brighter toward -Z, the way ahead. */
      hx = scene_abs(hx);
      hz = scene_abs(hz);
      if (hz < 0.25f + fp)
      {
         a = scene_line(hz, w * 3.0f, fp, 1000.0f);
         scene_mix(c, 0.85f, 0.25f, 0.25f, a);
      }
      if (hx < 0.25f + fp)
      {
         a = scene_line(hx, w * 3.0f, fp, 1000.0f);
         if (o[2] + tf * d[2] < 0.0f)
            scene_mix(c, 0.25f, 0.45f, 1.0f, a);
         else
            scene_mix(c, 0.20f, 0.28f, 0.50f, a);
         if (hz < 0.25f + fp)
         {
            a = scene_clamp01((0.25f - hx) / fp + 0.5f)
               * scene_clamp01((0.25f - hz) / fp + 0.5f);
            scene_mix(c, 0.95f, 0.95f, 0.85f, a);
         }
      }
      a = tf / 40.0f;
      scene_mix(c, 0.62f, 0.70f, 0.78f, a);
   }

   if (tw > 0.0f && (tf < 0.0f || tw < tf))
   {
      hx = o[0] + tw * d[0];
      hz = o[1] + tw * d[1] - (fy + SCENE_EYE_HEIGHT);
      fp = tw * ps / scene_abs(d[2]);
      /* The patch hangs 2 m ahead, at eye height over the floor. */
      a = scene_clamp01((0.5f - scene_abs(hx)) / fp + 0.5f)
         * scene_clamp01((0.5f - scene_abs(hz)) / fp + 0.5f);
      if (a > 0.0f)
      {
         float in = scene_clamp01((0.1f - scene_abs(hx)) / fp + 0.5f)
            * scene_clamp01((0.1f - scene_abs(hz)) / fp + 0.5f);
         scene_mix(c, 0.90f + 0.05f * in, 0.55f + 0.40f * in,
               0.20f + 0.65f * in, a);
      }
   }
   return scene_rgb(c[0], c[1], c[2]);
}

/* One eye of the shared world, from the eye's own pose and tangents. */
static void draw_scene(const struct retro_video_view *v, unsigned fw,
      const struct retro_vr_eye_state *e, bool stage)
{
   unsigned i, j;
   float fy  = stage ? 0.0f : -SCENE_EYE_HEIGHT;
   float qx  = e->orientation[0];
   float qy  = e->orientation[1];
   float qz  = e->orientation[2];
   float qw  = e->orientation[3];
   float l   = e->fov_tan[0];
   float r   = e->fov_tan[1];
   float u   = e->fov_tan[2];
   float dn  = e->fov_tan[3];
   float sx  = (l + r) / (float)v->width;
   float sy  = (u + dn) / (float)v->height;
   float ps  = sx > sy ? sx : sy;
   float rx[3], ry[3], rz[3];
   /* The eye's axes in world space: the rotated unit vectors. */
   rx[0] = 1.0f - 2.0f * (qy * qy + qz * qz);
   rx[1] = 2.0f * (qx * qy + qw * qz);
   rx[2] = 2.0f * (qx * qz - qw * qy);
   ry[0] = 2.0f * (qx * qy - qw * qz);
   ry[1] = 1.0f - 2.0f * (qx * qx + qz * qz);
   ry[2] = 2.0f * (qy * qz + qw * qx);
   rz[0] = 2.0f * (qx * qz + qw * qy);
   rz[1] = 2.0f * (qy * qz - qw * qx);
   rz[2] = 1.0f - 2.0f * (qx * qx + qy * qy);

   for (j = 0; j < v->height; j++)
   {
      uint32_t *row = &frame_buf[(v->y + j) * fw + v->x];
      float py = u - sy * ((float)j + 0.5f);
      float px = -l + sx * 0.5f;
      float d[3], step[3];
      /* d = px * right + py * up - forward, advanced along the row. */
      for (i = 0; i < 3; i++)
      {
         d[i]    = px * rx[i] + py * ry[i] - rz[i];
         step[i] = sx * rx[i];
      }
      for (i = 0; i < v->width; i++)
      {
         row[i] = scene_ray(e->position, d, fy, ps);
         d[0] += step[0];
         d[1] += step[1];
         d[2] += step[2];
      }
   }
}

static void frame_tag(const struct retro_video_view *v, unsigned fw,
      unsigned fh)
{
   unsigned b;
   for (b = 0; b < 16; b++)
      rect(v->x + 16 + 20 * b, v->y + v->height - 24, 16, 16, fw, fh,
            ((frames_run >> b) & 1) ? COL_WHITE : COL_BLACK);
}

/* Whether this frame's map is TRACKED: with HMD, until vr_flat exists. */
static bool vr_tracking(bool hmd)
{
   FILE *flat;
   if (vr_kind == VR_OFF || vr_kind == VR_POSES || !hmd || vr_flat)
      return false;
   if (!(flat = fopen("vr_flat", "rb")))
      return true;
   fclose(flat);
   vr_flat = true;
   log_cb(RETRO_LOG_INFO, "[video_views] vr flat\n");
   return false;
}

static void change_map(void)
{
   unsigned w, h, nw, nh;
   enum map_kind first = map_kind;
   frame_size(&w, &h);
   map_kind = map_change;
   frame_size(&nw, &nh);
   /* A Vulkan slot's image keeps the size it was made at. */
   if (HW_IS_VULKAN(hw_kind) && (nw != w || nh != h))
   {
      map_kind = first;
      log_cb(RETRO_LOG_ERROR,
            "[video_views] map not changed at frame %u: the Vulkan frame "
            "would change size\n", frames_run);
      return;
   }
   map_changed = true;
   log_cb(RETRO_LOG_INFO, "[video_views] map changed at frame %u\n",
         frames_run);
}

static struct retro_video_screen mkscreen(const char *name, unsigned flags,
      unsigned state, unsigned show, unsigned base, float size,
      unsigned anchor, float opacity, unsigned order, unsigned owners,
      unsigned swap_with, unsigned group)
{
   struct retro_video_screen s;
   s.name      = name;
   s.flags     = flags;
   s.state     = state;
   s.show      = show;
   s.base      = base;
   s.size      = size;
   s.anchor    = anchor;
   s.opacity   = opacity;
   s.order     = order;
   s.owners    = owners;
   s.swap_with = swap_with;
   s.group     = group;
   s.image     = NULL;
   s.blend     = 0;
   s.z         = 0;
   s.x         = 0.0f;
   s.y         = 0.0f;
   s.width     = 0.0f;
   s.height    = 0.0f;
   return s;
}

static void scr_full(struct retro_video_views *in)
{
   scr_views[0]   = mkview(0,   0, 256, 192, 0, RETRO_VIDEO_VIEW_EYE_NONE);
   scr_views[1]   = mkview(0, 192, 256, 192, 1, RETRO_VIDEO_VIEW_EYE_NONE);
   scr_screens[0] = mkscreen("Top",
         RETRO_VIDEO_SCREEN_FLAG_GROUP_VERTICAL
         | RETRO_VIDEO_SCREEN_FLAG_EMPHASIS,
         RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         0, 0.0f, 0, 0.0f, 2, 0, 2, 1);
   scr_screens[1] = mkscreen("Bottom",
         RETRO_VIDEO_SCREEN_FLAG_NO_INPUT | RETRO_VIDEO_SCREEN_FLAG_SHARP
         | RETRO_VIDEO_SCREEN_FLAG_INTEGER,
         RETRO_VIDEO_SCREEN_STATE_BLANK, RETRO_VIDEO_SCREEN_SHOW_SHOWN,
         0, 0.5f, 0, 0.0f, 1, 0, 0, 1);
   scr_screens[2] = mkscreen("VMU A1",
         RETRO_VIDEO_SCREEN_FLAG_PRIVATE | RETRO_VIDEO_SCREEN_FLAG_NO_INPUT
         | RETRO_VIDEO_SCREEN_FLAG_SHARP,
         RETRO_VIDEO_SCREEN_STATE_ABSENT, RETRO_VIDEO_SCREEN_SHOW_OVER,
         0, 0.25f, 8, 0.75f, 3, 0x1, 0, 0);
   in->views       = scr_views;
   in->num_views   = 2;
   in->flags      |= RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in->screens     = scr_screens;
   in->num_screens = 3;
   scr_left_out         = SCR_LEFT_OUT_NONE;
   in->screens_left_out = &scr_left_out;
}

/* Accepted */
static void scr_no_flag(struct retro_video_views *in)
{
   unsigned i;
   in->flags      &= ~RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in->num_screens = 99;
   for (i = 0; i < 3; i++)
      scr_screens[i].anchor = 99;
}

static void scr_zero_screens(struct retro_video_views *in)
{
   in->screens     = NULL;
   in->num_screens = 0;
}

static void scr_absent_viewless(struct retro_video_views *in)
{
   scr_screens[0].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
   in->views            = &scr_views[1];
   in->num_views        = 1;
}

static void scr_swap_one_side(struct retro_video_views *in)
{
   scr_screens[0].swap_with = 0;
   scr_screens[1].swap_with = 1;
}

static void scr_swap_both(struct retro_video_views *in)
{
   scr_screens[1].swap_with = 1;
}

/* Bits the frontend does not know are ignored. */
static void scr_unknown_flags(struct retro_video_views *in)
{
   in->flags            |= 1u << 31;
   scr_screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_UPRIGHT | (1u << 31);
}

/* Refused */
static void scr_too_many(struct retro_video_views *in)
{
   in->num_screens = RETRO_VIDEO_SCREENS_MAX + 1;
}

static void scr_null_screens(struct retro_video_views *in)
{
   in->screens     = NULL;
   in->num_screens = 2;
}

static void scr_view_past_count(struct retro_video_views *in)
{
   in->num_screens          = 1;
   scr_screens[0].swap_with = 0;
}

/* Accepted; the screen is left out where the frontend cannot take it */
static void scr_image_screen(struct retro_video_views *in)
{
   scr_image.data         = scr_pixels;
   scr_image.width        = 48;
   scr_image.height       = 32;
   scr_image.pitch        = 48 * sizeof(uint32_t);
   scr_image.format       = RETRO_PIXEL_FORMAT_XRGB8888;
   scr_image.aspect_ratio = 0.0f;
   scr_image.serial       = 1;
   scr_screens[2].image   = &scr_image;
}

static void scr_image_null(struct retro_video_views *in)
{
   scr_image_screen(in);
   scr_image.data = NULL;
}

/* Serial 2 is never taken. Under serial 1, which "image" leaves held, a
 * new format or size is refused, not left out. */
static void scr_image_null_serial(struct retro_video_views *in)
{
   scr_image_null(in);
   scr_image.serial = 2;
}

static void scr_image_format(struct retro_video_views *in)
{
   scr_image_screen(in);
   scr_image.format = RETRO_PIXEL_FORMAT_0RGB1555;
   scr_image.pitch  = 48 * sizeof(uint16_t);
   scr_image.serial = 2;
}

static void scr_image_large(struct retro_video_views *in)
{
   scr_image_screen(in);
   scr_image.data   = scr_large;
   scr_image.width  = sizeof(scr_large) / sizeof(scr_large[0]);
   scr_image.height = 1;
   scr_image.pitch  = sizeof(scr_large);
   scr_image.serial = 2;
}

static void scr_image_argb(struct retro_video_views *in)
{
   scr_image_screen(in);
   scr_image.format = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   scr_image.serial = 2;
}

/* Screen @i as Gel: the VMU made a LAYER on @base. */
static void scr_gel(unsigned i, unsigned base)
{
   scr_screens[i]      = scr_screens[2];
   scr_screens[i].name = "Gel";
   scr_screens[i].show = RETRO_VIDEO_SCREEN_SHOW_LAYER;
   scr_screens[i].base = base;
}

/* Accepted; a LAYER is left out while its blend is not drawn */
static void scr_layer_placeholder(struct retro_video_views *in)
{
   scr_gel(2, 0);
}

static void scr_layer_styles(struct retro_video_views *in)
{
   static const unsigned blend[5] = {
      RETRO_VIDEO_SCREEN_BLEND_ALPHA, RETRO_VIDEO_SCREEN_BLEND_ADD,
      RETRO_VIDEO_SCREEN_BLEND_MULTIPLY, RETRO_VIDEO_SCREEN_BLEND_NONE, 7
   };
   unsigned i;
   for (i = 0; i < 5; i++)
   {
      scr_gel(2 + i, 0);
      scr_screens[2 + i].blend = blend[i];
   }
   in->num_screens = 7;
}

static void scr_layer_argb(struct retro_video_views *in)
{
   scr_image_argb(in);
   scr_gel(2, 0);
   scr_screens[2].blend = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
}

static void scr_layer_one_side_image(struct retro_video_views *in)
{
   scr_image_screen(in);
   scr_gel(2, 0);
   scr_screens[2].x      = 0.5f;
   scr_screens[2].height = 1.0f;
}

static void scr_layer_order(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[2].order = 0;
}

static void scr_layer_off(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
   scr_screens[2].flags |= RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
}

static void scr_layer_upright(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[2].flags |= RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
}

/* Refused */
static void scr_layer_self(struct retro_video_views *in)
{
   scr_gel(2, 2);
}

static void scr_layer_on_layer(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_gel(3, 2);
   in->num_screens = 4;
}

static void scr_layer_on_over(struct retro_video_views *in)
{
   scr_gel(3, 2);
   in->num_screens = 4;
}

static void scr_layer_range(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[2].x      = 65.0f;
   scr_screens[2].width  = 1.0f;
   scr_screens[2].height = 1.0f;
}

static void scr_layer_nan(struct retro_video_views *in)
{
   volatile float zero = 0.0f;
   scr_gel(2, 0);
   scr_screens[2].width = zero / zero;
}

static void scr_layer_one_side(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[2].width = 0.5f;
}

/* The top screen's own pair is dropped, so the LAYER is all that is
 * wrong. */
static void scr_layer_swap(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[0].swap_with = 0;
   scr_screens[2].swap_with = 1;
}

static void scr_layer_group(struct retro_video_views *in)
{
   scr_gel(2, 0);
   scr_screens[2].group = 1;
}

static void scr_active_viewless(struct retro_video_views *in)
{
   scr_screens[2].state = RETRO_VIDEO_SCREEN_STATE_ACTIVE;
}

static void scr_blank_viewless(struct retro_video_views *in)
{
   scr_screens[2].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
}

static void scr_eye_unpaired(struct retro_video_views *in)
{
   scr_views[1].eye = RETRO_VIDEO_VIEW_EYE_LEFT;
}

static void scr_base_past_count(struct retro_video_views *in)
{
   scr_screens[1].base = 3;
}

static void scr_over_self(struct retro_video_views *in)
{
   scr_screens[2].base = 2;
}

static void scr_over_over(struct retro_video_views *in)
{
   scr_screens[0].show = RETRO_VIDEO_SCREEN_SHOW_OVER;
   scr_screens[0].base = 1;
}

static void scr_size_negative(struct retro_video_views *in)
{
   scr_screens[1].size = -0.5f;
}

static void scr_anchor(struct retro_video_views *in)
{
   scr_screens[2].anchor = 9;
}

static void scr_over_size(struct retro_video_views *in)
{
   scr_screens[2].size = 1.5f;
}

static void scr_opacity(struct retro_video_views *in)
{
   scr_screens[2].opacity = 1.5f;
}

static void scr_private_owners(struct retro_video_views *in)
{
   scr_screens[2].owners = 0;
}

static void scr_swap_self(struct retro_video_views *in)
{
   scr_screens[0].swap_with = 1;
}

static void scr_swap_past_count(struct retro_video_views *in)
{
   scr_screens[0].swap_with = 4;
}

static void scr_swap_disagree(struct retro_video_views *in)
{
   scr_screens[0].swap_with = 2;
   scr_screens[1].swap_with = 3;
}

static void scr_show_unknown(struct retro_video_views *in)
{
   scr_screens[2].show = 4;
}

static void scr_state_unknown(struct retro_video_views *in)
{
   scr_screens[2].state = 3;
}

/* Screen 2 has no view, so state-unknown breaks the viewless rule too. */
static void scr_state_unknown_viewed(struct retro_video_views *in)
{
   scr_screens[0].state = 3;
}

static void scr_order_mixed(struct retro_video_views *in)
{
   scr_screens[2].order = 0;
}

static void scr_order_mixed_first(struct retro_video_views *in)
{
   scr_screens[0].order = 0;
}

/* In the order sent; e2e/run.py knows which the frontend must accept. */
static const struct
{
   const char *name;
   void (*change)(struct retro_video_views *in);
} scr_cases[] = {
   { "no-flag",              scr_no_flag              },
   { "zero-screens",         scr_zero_screens         },
   { "absent-viewless",      scr_absent_viewless      },
   { "swap-one-side",        scr_swap_one_side        },
   { "swap-both",            scr_swap_both            },
   { "unknown-flags",        scr_unknown_flags        },
   { "too-many",             scr_too_many             },
   { "null-screens",         scr_null_screens         },
   { "view-past-count",      scr_view_past_count      },
   { "image-null-unheld",    scr_image_null           },
   { "image",                scr_image_screen         },
   { "image-null-held",      scr_image_null           },
   { "image-null-serial",    scr_image_null_serial    },
   { "image-format",         scr_image_format         },
   { "image-large",          scr_image_large          },
   { "image-argb",           scr_image_argb           },
   { "layer-placeholder",    scr_layer_placeholder    },
   { "layer-styles",         scr_layer_styles         },
   { "layer-argb",           scr_layer_argb           },
   { "layer-one-side-image", scr_layer_one_side_image },
   { "layer-order",          scr_layer_order          },
   { "layer-off",            scr_layer_off            },
   { "layer-upright",        scr_layer_upright        },
   { "layer-upright-clear",  scr_layer_placeholder    },
   { "layer-self",           scr_layer_self           },
   { "layer-on-layer",       scr_layer_on_layer       },
   { "layer-on-over",        scr_layer_on_over        },
   { "layer-range",          scr_layer_range          },
   { "layer-nan",            scr_layer_nan            },
   { "layer-one-side",       scr_layer_one_side       },
   { "layer-swap",           scr_layer_swap           },
   { "layer-group",          scr_layer_group          },
   { "active-viewless",      scr_active_viewless      },
   { "blank-viewless",       scr_blank_viewless       },
   { "eye-unpaired",         scr_eye_unpaired         },
   { "base-past-count",      scr_base_past_count      },
   { "over-self",            scr_over_self            },
   { "over-over",            scr_over_over            },
   { "size-negative",        scr_size_negative        },
   { "anchor",               scr_anchor               },
   { "over-size",            scr_over_size            },
   { "opacity",              scr_opacity              },
   { "private-owners",       scr_private_owners       },
   { "swap-self",            scr_swap_self            },
   { "swap-past-count",      scr_swap_past_count      },
   { "swap-disagree",        scr_swap_disagree        },
   { "show-unknown",         scr_show_unknown         },
   { "state-unknown",        scr_state_unknown        },
   { "state-unknown-viewed", scr_state_unknown_viewed },
   { "order-mixed",          scr_order_mixed          },
   { "order-mixed-first",    scr_order_mixed_first    }
};

/* A null mode from its switch on: each refresh repeats the last frame */
static bool screens_repeat(void)
{
   return frames_run > SCR_SWITCH_FRAME
      && ((screens_kind == SCREENS_MODE && scr_modes[screens_mode].null)
         || (screens_kind == SCREENS_STACK
            && (stack_kind == STACK_REPEAT
               || stack_kind == STACK_WINDOW_REPEAT
               || (stack_kind == STACK_SWITCH && !stack_switch_send))));
}

static bool screens_mode_named(const char *name)
{
   unsigned i;
   for (i = 0; i < sizeof(scr_modes) / sizeof(scr_modes[0]); i++)
   {
      if (!strcmp(name, scr_modes[i].name))
      {
         screens_mode = i;
         return true;
      }
   }
   return false;
}

/* Whether the mode sends Gel under @status. */
static bool gel_sent(unsigned status)
{
   unsigned gel = scr_modes[screens_mode].gel;
   return gel == GEL_ALWAYS || (gel == GEL_IF_DRAWN
         && (status & RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY));
}

/* @col as BLEND_MULTIPLY draws it under Gel. */
static uint32_t gel_multiply(uint32_t col)
{
   uint32_t out = 0;
   unsigned shift;
   for (shift = 0; shift < 24; shift += 8)
      out |= ((((col >> shift) & 0xFF) * ((GEL_COL >> shift) & 0xFF)
               + 127) / 255) << shift;
   return out;
}

/* Screen 2 as Gel: a LAYER over all of screen 0. */
static void gel_screen(struct retro_video_views *in)
{
   unsigned i;
   for (i = 0; i < sizeof(scr_pixels) / sizeof(scr_pixels[0]); i++)
      scr_pixels[i] = GEL_COL;
   scr_screens[2] = mkscreen("Gel", 0, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
         RETRO_VIDEO_SCREEN_SHOW_LAYER, 0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
   scr_screens[2].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   scr_image_screen(in);
   in->num_screens = 3;
}

static void stack_rect(unsigned screen, unsigned blend, unsigned z,
      float x, float y, float w, float h)
{
   struct retro_video_screen *s = &scr_screens[screen];
   *s = mkscreen("Artwork", 0, RETRO_VIDEO_SCREEN_STATE_ACTIVE,
         RETRO_VIDEO_SCREEN_SHOW_LAYER, 0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
   s->blend  = blend;
   s->z      = z;
   s->x      = x;
   s->y      = y;
   s->width  = w;
   s->height = h;
   stack_sent |= 1u << screen;
}

/* Two by two, with poisoned row padding in the copy source. Each
 * accepted image is subsequently submitted by serial alone. */
static void stack_image(unsigned screen, unsigned format,
      uint32_t tl, uint32_t tr, uint32_t bl, uint32_t br)
{
   struct retro_video_screen_image *image = &stack_images[screen];
   unsigned bit = 1u << screen;
   struct retro_video_screen_buffer buf;
   uint32_t pixels[4];
   unsigned i;
   image->width  = 2;
   image->height = 2;
   image->format = format;
   image->serial = 1;
   image->aspect_ratio = 0.0f;
   scr_screens[screen].image = image;
   stack_pictures |= bit;
   if (stack_held & bit)
   {
      image->data = NULL;
      return;
   }
   if (stack_writes & bit)
      return;
   memset(&buf, 0, sizeof(buf));
   buf.screen = screen;
   buf.width  = image->width;
   buf.height = image->height;
   buf.format = format;
   if (!vmu_copy && environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER, &buf))
      stack_lent |= bit;
   else
   {
      buf.data  = stack_pixels[screen];
      buf.pitch = sizeof(stack_pixels[screen]) / 2;
      memset(buf.data, 0xf7, sizeof(stack_pixels[screen]));
   }
   pixels[0] = tl;
   pixels[1] = tr;
   pixels[2] = bl;
   pixels[3] = br;
   for (i = 0; i < 4; i++)
   {
      size_t size = format == RETRO_PIXEL_FORMAT_RGB565 ? 2 : 4;
      uint8_t *dst = (uint8_t*)buf.data + (i / 2) * buf.pitch + (i % 2) * size;
      if (size == 2)
      {
         uint16_t pixel = (uint16_t)pixels[i];
         memcpy(dst, &pixel, size);
      }
      else
         memcpy(dst, &pixels[i], size);
   }
   image->data  = buf.data;
   image->pitch = buf.pitch;
   stack_writes |= bit;
}

static void stack_solid(unsigned screen, unsigned format, uint32_t colour)
{
   stack_image(screen, format, colour, colour, colour, colour);
}

static void stack_colours(struct retro_video_view *v, uint32_t *c, unsigned n,
      unsigned status)
{
   if (v[0].eye == RETRO_VIDEO_VIEW_EYE_LEFT)
   {
      c[0] = 0xC86432;
      c[1] = 0x3264C8;
   }
   else
      c[0] = 0x646464;
   c[n - 1] = 0x2864DC;
   if (stack_kind == STACK_GL_EDGE)
   {
      c[0] = 0x141414;
      c[n - 1] = 0x1414C8;
   }
   else if (stack_kind == STACK_WINDOW || stack_kind == STACK_WINDOW_REPEAT)
   {
      c[0]     = 0x2864DC;
      c[n - 1] = 0x646464;
   }
   else if (stack_kind == STACK_HDR || stack_kind == STACK_HDR_RAW)
      c[0] = stack_kind == STACK_HDR && frames_run > SCR_SWITCH_FRAME
         && !(status & RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY)
         ? 0x646464 : 0xC8C8C8;
}

static void stack_add(struct retro_video_views *in, unsigned status)
{
   const unsigned argb = RETRO_VIDEO_SCREEN_FORMAT_ARGB8888;
   const unsigned xrgb = RETRO_PIXEL_FORMAT_XRGB8888;
   const unsigned alpha = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   const unsigned add = RETRO_VIDEO_SCREEN_BLEND_ADD;
   const unsigned multiply = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   const unsigned none = RETRO_VIDEO_SCREEN_BLEND_NONE;
   unsigned count = 3;
   unsigned i;
   stack_sent = 0;
   stack_pictures = 0;
   scr_screens[0] = mkscreen("Top", 0, 0, 0, 0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
   scr_screens[1] = mkscreen("Bottom", 0, 0, RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
         0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
   switch (stack_kind)
   {
      case STACK_STYLES:
         for (i = 0; i < 4; i++)
         {
            stack_rect(i + 2, i, 0, i * 0.25f, 0.0f, 0.25f, 0.5f);
            stack_solid(i + 2, argb, 0x80C8C8C8);
         }
         stack_rect(6, add, 0, 0.0f, 0.5f, 0.25f, 0.5f);
         stack_solid(6, argb, 0x80C8C8C8);
         stack_rect(7, none, 0, 0.25f, 0.5f, 0.25f, 0.5f);
         stack_solid(7, argb, 0x00C8C8C8);
         scr_screens[7].opacity = 0.125f;
         count = 8;
         break;
      case STACK_ORDER:
         for (i = 0; i < 3; i++)
         {
            /* The tied pair deliberately has ADD at the lower screen number. */
            unsigned gel = 2 + 2 * i + (i == 2);
            unsigned lamp = 2 + 2 * i + (i != 2);
            stack_rect(gel, multiply, i != 0, i / 3.0f, 0.0f, 1 / 3.0f, 1.0f);
            stack_rect(lamp, add, i != 1, i / 3.0f, 0.0f, 1 / 3.0f, 1.0f);
            stack_solid(gel, xrgb, 0x00808080);
            stack_solid(lamp, xrgb, 0x00282828);
         }
         count = 8;
         break;
      case STACK_ALPHA:
         for (i = 0; i < 2; i++)
         {
            stack_rect(i + 2, alpha, 0, i * 0.5f, 0.0f, 0.5f, 0.5f);
            stack_image(i + 2, argb, 0x00FF00FF, 0xFF141414,
                  0x00FF00FF, 0xFF141414);
         }
         scr_screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_SHARP;
         stack_rect(4, add, 0, 0.0f, 0.5f, 0.25f, 0.5f);
         stack_solid(4, argb, 0x08FFFFFF);
         stack_rect(5, alpha, 0, 0.25f, 0.5f, 0.25f, 0.5f);
         stack_solid(5, xrgb, 0x00DC6414);
         stack_rect(6, multiply, 0, 0.5f, 0.5f, 0.25f, 0.5f);
         stack_solid(6, RETRO_PIXEL_FORMAT_RGB565, 0xF81F);
         stack_rect(1, alpha, 0, 0.75f, 0.5f, 0.25f, 0.5f);
         scr_screens[1].opacity = 0.5f;
         count = 7;
         break;
      case STACK_BLANK:
         for (i = 0; i < 4; i++)
         {
            stack_rect(i + 2, i, 0, i * 0.25f, 0.0f, 0.25f, 1.0f);
            stack_solid(i + 2, argb, 0x00FFFFFF);
            scr_screens[i + 2].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
         }
         count = 6;
         break;
      case STACK_BLANK_ROOT:
         scr_screens[0].state = RETRO_VIDEO_SCREEN_STATE_BLANK;
         stack_rect(2, add, 0, 0.5f, 0.0f, 0.5f, 1.0f);
         stack_solid(2, xrgb, 0x00282828);
         break;
      case STACK_PLACEMENT:
      case STACK_ABSENT:
      case STACK_LAYER_OFF:
         stack_rect(2, none, 0, -0.25f, 0.0f, 0.25f, 1.0f);
         stack_rect(3, none, 0, 1.0f, 0.0f, 0.25f, 1.0f);
         stack_rect(4, none, 0, 0.0f, -0.25f, 1.0f, 0.25f);
         stack_rect(5, none, 0, 0.0f, 1.0f, 1.0f, 0.25f);
         stack_rect(6, none, 0, 0.0f, 0.0f, 0.0f, 0.0f);
         if (stack_kind == STACK_ABSENT)
            scr_screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
         else
            stack_solid(2, xrgb, 0x00C80000);
         stack_solid(3, xrgb, 0x0000C800);
         stack_solid(4, xrgb, 0x000000C8);
         stack_solid(5, xrgb, 0x00C8C800);
         scr_screens[6].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
         if (stack_kind == STACK_LAYER_OFF)
            scr_screens[2].flags |= RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF;
         count = 7;
         break;
      case STACK_CROP:
         scr_screens[0].flags = RETRO_VIDEO_SCREEN_FLAG_INTEGER;
         stack_rect(2, none, 0, -4.0f, 0.0f, 4.0f, 1.0f);
         stack_rect(3, none, 0, 1.0f, 0.0f, 4.0f, 1.0f);
         stack_solid(2, xrgb, 0x00C80000);
         stack_solid(3, xrgb, 0x0000C800);
         count = 4;
         break;
      case STACK_DERIVED:
         stack_rect(2, none, 0, 0.5f, 0.25f, 0.0f, 0.5f);
         stack_solid(2, xrgb, 0x0000C8C8);
         break;
      case STACK_OVER_GAME:
      case STACK_OVER_ART:
         stack_rect(2, none, 0, 0.0f, 0.0f, 0.5f, 1.0f);
         stack_solid(2, xrgb, 0x00C80000);
         scr_screens[1] = mkscreen("Bottom", 0, 0, RETRO_VIDEO_SCREEN_SHOW_OVER,
               stack_kind == STACK_OVER_ART ? 2 : 0, 0.25f,
               RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 0.0f, 0, 0, 0, 0);
         break;
      case STACK_TURN:
      case STACK_TURN_BACK:
      case STACK_UPRIGHT_ROOT:
      case STACK_IMAGE_ROOT:
         i = stack_kind == STACK_TURN_BACK ? 3 : 1;
         if (scr_rotation != i)
            environ_cb(RETRO_ENVIRONMENT_SET_ROTATION, &i);
         scr_rotation = i;
         stack_rect(2, none, 0, 0.0f, 0.0f, 0.25f, 0.25f);
         stack_rect(3, none, 1, 0.375f, 0.375f, 0.25f, 0.25f);
         stack_solid(2, xrgb, 0x0000C8C8);
         stack_image(3, xrgb, 0x00C80000, 0x0000C800, 0x000000C8, 0x00C8C800);
         scr_screens[3].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT
            | RETRO_VIDEO_SCREEN_FLAG_SHARP;
         if (stack_kind == STACK_UPRIGHT_ROOT)
            scr_screens[0].flags |= RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
         if (stack_kind == STACK_IMAGE_ROOT)
         {
            stack_solid(0, xrgb, 0x00646464);
            stack_images[0].aspect_ratio = 4.0f / 3.0f;
            in->views++;
            in->num_views--;
         }
         count = 4;
         break;
      case STACK_TURN_AIM:
         i = 1;
         if (scr_rotation != i)
            environ_cb(RETRO_ENVIRONMENT_SET_ROTATION, &i);
         scr_rotation = i;
         stack_rect(1, none, 0, 0.25f, 0.25f, 0.5f, 0.5f);
         scr_screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_UPRIGHT;
         count = 2;
         break;
      case STACK_STEREO:
         stack_rect(2, add, 0, 0.25f, 0.25f, 0.5f, 0.5f);
         stack_solid(2, xrgb, 0x00282828);
         break;
      case STACK_PRESET:
         stack_rect(2, multiply, 0, 0.25f, 0.25f, 0.5f, 0.5f);
         stack_solid(2, argb, 0x20C86400);
         scr_screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
         scr_screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
         break;
      case STACK_STATE:
         stack_rect(2, multiply, 0, 0.25f, 0.25f, 0.5f, 0.5f);
         stack_solid(2, argb, 0x20C86400);
         scr_screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
         scr_screens[1].flags = RETRO_VIDEO_SCREEN_FLAG_NO_SHADER;
         scr_screens[3] = mkscreen("Inset", RETRO_VIDEO_SCREEN_FLAG_NO_SHADER,
               RETRO_VIDEO_SCREEN_STATE_ACTIVE, RETRO_VIDEO_SCREEN_SHOW_OVER,
               1, 0.5f, RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT, 0.5f,
               0, 0, 0, 0);
         stack_solid(3, xrgb, 0x00F0C814);
         count = 4;
         break;
      case STACK_GL_EDGE:
         stack_rect(1, alpha, 0, 0.5f, 0.0f, 0.5f, 1.0f);
         stack_rect(2, alpha, 1, 0.25f, 0.25f, 0.5f, 0.5f);
         stack_image(2, argb, 0x80F00000, 0x0000F000,
               0x800000F0, 0xFF14F0F0);
         break;
      case STACK_REPEAT:
         stack_rect(2, multiply, 0, frames_run > SCR_SWITCH_FRAME ? 0.5f : 0.0f,
               0.0f, 0.5f, 1.0f);
         stack_solid(2, xrgb, 0x00808080);
         break;
      case STACK_SWITCH:
         if (status & RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY)
         {
            stack_rect(2, multiply, 0, 0.5f, 0.0f, 0.5f, 1.0f);
            stack_solid(2, xrgb, 0x00808080);
            stack_rect(3, none, 1, -0.25f, 0.0f, 0.25f, 1.0f);
            stack_solid(3, xrgb, 0x00C80000);
            count = 4;
         }
         else
            count = 2;
         break;
      case STACK_NOLAYER:
         count = 2;
         break;
      case STACK_SRGB:
         stack_rect(2, multiply, 0, 0.5f, 0.0f, 0.5f, 1.0f);
         stack_solid(2, xrgb, 0x00808080);
         break;
      case STACK_HDR_RAW:
      case STACK_HDR:
         if (stack_kind == STACK_HDR && frames_run > SCR_SWITCH_FRAME
               && !(status & RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY))
            count = 2;
         else
         {
            stack_rect(2, multiply, 0, 0.0f, 0.0f, 1.0f, 1.0f);
            stack_solid(2, xrgb, 0x00808080);
         }
         break;
      case STACK_WINDOW:
         scr_screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
         stack_rect(2, multiply, 0, 0.5f, 0.0f, 0.5f, 1.0f);
         stack_solid(2, xrgb, 0x00808080);
         stack_rect(3, none, 1, -0.25f, 0.0f, 0.25f, 1.0f);
         stack_solid(3, xrgb, 0x00C80000);
         stack_rect(4, add, 2, 0.0f, 0.0f, 0.5f, 0.5f);
         stack_solid(4, argb, 0x80C8C8C8);
         stack_rect(5, none, 3, 1.0f, 0.0f, 0.25f, 1.0f);
         stack_solid(5, xrgb, 0x0000C800);
         count = 6;
         for (i = 2; i < count; i++)
            scr_screens[i].base = 1;
         break;
      case STACK_WINDOW_REPEAT:
         scr_screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
         stack_rect(2, multiply, 0, frames_run > SCR_SWITCH_FRAME ? 0.5f : 0.0f,
               0.0f, 0.5f, 1.0f);
         stack_solid(2, argb, 0x20C86400);
         stack_rect(3, none, 1, -0.25f, 0.0f, 0.25f, 1.0f);
         stack_solid(3, xrgb, 0x00C80000);
         stack_rect(4, none, 2, 1.0f, 0.0f, 0.25f, 1.0f);
         stack_solid(4, xrgb, 0x0000C800);
         count = 5;
         for (i = 2; i < count; i++)
            scr_screens[i].base = 1;
         break;
      case STACK_XR:
         stack_rect(2, none, 0, -0.25f, 0.0f, 0.25f, 1.0f);
         stack_solid(2, xrgb, 0x00C80000);
         stack_rect(3, add, 1, 0.0f, 0.0f, 0.5f, 1.0f);
         stack_solid(3, xrgb, 0x00282828);
         stack_rect(4, multiply, 2, 0.5f, 0.0f, 0.5f, 1.0f);
         stack_solid(4, argb, 0x8000FF00);
         stack_rect(1, none, 3, 0.25f, 0.25f, 0.25f, 0.5f);
         stack_rect(5, add, 4, 0.25f, 0.25f, 0.25f, 0.5f);
         stack_solid(5, xrgb, 0x00001400);
         count = 6;
         break;
      case STACK_TRACKED:
         scr_screens[1].show = RETRO_VIDEO_SCREEN_SHOW_SHOWN;
         stack_rect(2, add, 0, -0.25f, 0.0f, 1.5f, 1.0f);
         stack_solid(2, xrgb, 0x00282828);
         stack_rect(3, none, 0, -0.25f, 0.0f, 0.25f, 1.0f);
         stack_solid(3, xrgb, 0x00C80000);
         scr_screens[3].base = 1;
         stack_rect(4, multiply, 1, 0.5f, 0.0f, 0.5f, 1.0f);
         stack_solid(4, argb, 0x8000FF00);
         scr_screens[4].base = 1;
         count = 5;
         break;
   }
   in->flags    |= RETRO_VIDEO_VIEWS_FLAG_SCREENS;
   in->screens   = scr_screens;
   in->num_screens = count;
   scr_left_out = SCR_LEFT_OUT_NONE;
   in->screens_left_out = &scr_left_out;
}

static void stack_answer(unsigned status, int accepted)
{
   unsigned phase = frames_run > SCR_SWITCH_FRAME;
   unsigned held  = stack_held;
   if (accepted)
   {
      stack_held = (stack_held & (stack_pictures | scr_left_out))
         | (stack_pictures & ~scr_left_out);
      stack_writes &= stack_held;
   }
   if (     stack_sent == stack_prev_sent
         && status == (unsigned)last_status && accepted == last_accepted
         && stack_phase == phase && held == stack_held
         && scr_left_out == screens_logged_left_out)
      return;
   log_cb(RETRO_LOG_INFO, "[video_views] stack frame=%u phase=%u "
         "accepted=%d sent=0x%x left_out=0x%x held=0x%x lent=0x%x\n",
         frames_run, phase, accepted, stack_sent, scr_left_out,
         stack_held, stack_lent);
   stack_prev_sent = stack_sent;
   stack_phase     = phase;
}

/* Red, blue over white, magenta; mirrored, blue, red over magenta,
 * white. The X byte is 0. */
static void vmu_fill(void *px, size_t pitch, bool mirrored)
{
   static const uint32_t cols[4] = { COL_RED, COL_BLUE, COL_WHITE,
      COL_MAGENTA };
   unsigned x, y;
   for (y = 0; y < VMU_H; y++)
   {
      uint32_t *row = (uint32_t*)((uint8_t*)px + y * pitch);
      for (x = 0; x < VMU_W; x++)
         row[x] = cols[(y >= VMU_H / 2 ? 2 : 0)
            + ((x >= VMU_W / 2) != mirrored ? 1 : 0)];
   }
}

/* Screen 2's picture this frame: sent until the frontend takes it,
 * then by its serial alone. A lend refused leaves the core's own. */
static const struct retro_video_screen_image *vmu_picture(void)
{
   struct retro_video_screen_buffer buf;
   bool mirrored   = screens_switched && scr_modes[screens_mode].null;
   unsigned serial = mirrored ? 2 : 1;
   if (vmu_held == serial)
   {
      vmu_image.data = NULL;
      return &vmu_image;
   }
   memset(&buf, 0, sizeof(buf));
   buf.screen = 2;
   buf.width  = VMU_W;
   buf.height = VMU_H;
   buf.format = RETRO_PIXEL_FORMAT_XRGB8888;
   if (     vmu_copy
         || !environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER, &buf))
   {
      if (!vmu_copy)
         log_cb(RETRO_LOG_INFO, "[video_views] image buffer refused\n");
      buf.data  = vmu_own;
      buf.pitch = VMU_PITCH;
   }
   vmu_fill(buf.data, buf.pitch, mirrored);
   vmu_image.data         = buf.data;
   vmu_image.width        = VMU_W;
   vmu_image.height       = VMU_H;
   vmu_image.pitch        = buf.pitch;
   vmu_image.format       = RETRO_PIXEL_FORMAT_XRGB8888;
   vmu_image.aspect_ratio = scr_modes[screens_mode].aspect;
   vmu_image.serial       = serial;
   return &vmu_image;
}

/* image_lend_open's picture: lent and filled in the first retro_run(),
 * NULL until SCR_LEND_FRAMES after the switch, then that buffer. */
static const struct retro_video_screen_image *vmu_lend_open(void)
{
   if (!vmu_lent)
   {
      vmu_picture();
      vmu_lent = vmu_image.data;
   }
   if (frames_run <= SCR_SWITCH_FRAME + SCR_LEND_FRAMES)
   {
      vmu_image.data = NULL;
      return NULL;
   }
   vmu_image.data = (vmu_held == vmu_image.serial) ? NULL : vmu_lent;
   return &vmu_image;
}

/* After the map: a picture sent and taken is held, one the map left
 * out is not. Each one sent, and each refused map without one, is
 * logged. */
static void vmu_answer(int accepted)
{
   if (!vmu_image.data && accepted)
      return;
   log_cb(RETRO_LOG_INFO, "[video_views] image serial=%u accepted=%d\n",
         vmu_image.serial, accepted);
   if (accepted && !(scr_left_out & (1u << 2)))
      vmu_held = vmu_image.serial;
}

/* image_restart's switch: a maximum the driver cannot take in place. */
static void raise_max(void)
{
   struct retro_system_av_info av;
   max_raised = true;
   retro_get_system_av_info(&av);
   environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
}

/* The screens video_views_test_screens adds to @in, the ds map, under
 * @status. In the rules mode this frame's case, whose name it returns. */
static const char *screens_add(struct retro_video_views *in,
      unsigned status)
{
   const char *name = "full";
   if (screens_kind != SCREENS_RULES)
   {
      unsigned flags = scr_modes[screens_mode].flags;
      unsigned show  = scr_modes[screens_mode].show;
      unsigned state = scr_modes[screens_mode].state;
      unsigned turn  = scr_modes[screens_mode].turn;
      unsigned top   = 0;
      bool image     = scr_modes[screens_mode].image;
      bool over;
      /* retro_run() has counted this frame. */
      if (     (scr_modes[screens_mode].late != state
               || scr_modes[screens_mode].null
               || scr_modes[screens_mode].restart
               || turn == TURN_EARLY)
            && frames_run > SCR_SWITCH_FRAME)
      {
         state = scr_modes[screens_mode].late;
         if (scr_modes[screens_mode].null)
         {
            show  = scr_modes[screens_mode].null_show;
            flags = scr_modes[screens_mode].null_flags;
         }
         if (!screens_switched)
         {
            log_cb(RETRO_LOG_INFO, "[video_views] screens switched\n");
            if (scr_modes[screens_mode].restart)
               raise_max();
         }
         screens_switched = true;
      }
      if (scr_modes[screens_mode].gap)
      {
         static const char *const lines[] = {
            "[video_views] screen 1 gone\n",
            "[video_views] screen 1 shown again\n",
            "[video_views] screen 1 settled\n" };
         static const char *const sharp_lines[] = { NULL,
            "[video_views] screens SHARP\n",
            "[video_views] screen 1 settled\n" };
         unsigned steps[3];
         unsigned i;
         unsigned gap             = scr_modes[screens_mode].gap;
         const char *const *say   = (gap == SCR_GAP_SHARP)
            ? sharp_lines : lines;
         steps[0] = SCR_GAP_FROM;
         steps[1] = (gap == SCR_GAP_CHURN) ? SCR_CHURN_TO : SCR_GAP_TO;
         steps[2] = steps[1] + SCR_GAP_SETTLED;
         if (gap == SCR_GAP_SHARP)
         {
            if (frames_run > SCR_GAP_TO)
            {
               top    = RETRO_VIDEO_SCREEN_FLAG_SHARP;
               flags |= RETRO_VIDEO_SCREEN_FLAG_SHARP;
            }
         }
         else if (frames_run > SCR_GAP_FROM && frames_run <= steps[1])
         {
            if (gap == SCR_GAP_BLANK)
               state = RETRO_VIDEO_SCREEN_STATE_BLANK;
            else if (   gap == SCR_GAP_HIDE
                     || !(((frames_run - SCR_GAP_FROM - 1)
                           / SCR_CHURN_PERIOD) & 1))
               show  = RETRO_VIDEO_SCREEN_SHOW_HIDDEN;
            if (     gap == SCR_GAP_CHURN
                  && (((frames_run - SCR_GAP_FROM - 1)
                        / SCR_CHURN_SHARP) & 1))
               top   = RETRO_VIDEO_SCREEN_FLAG_SHARP;
         }
         for (i = 0; i < 3; i++)
            if (frames_run > steps[i] && !(screens_gap_logged & (1u << i)))
            {
               if (say[i])
                  log_cb(RETRO_LOG_INFO, "%s", say[i]);
               screens_gap_logged |= 1u << i;
            }
      }
      if (turn)
      {
         unsigned rotation = (turn == TURN_EARLY && screens_switched)
            ? 0 : 1;
         if (rotation != scr_rotation)
            environ_cb(RETRO_ENVIRONMENT_SET_ROTATION, &rotation);
         scr_rotation = rotation;
      }
      over = (show == RETRO_VIDEO_SCREEN_SHOW_OVER);
      scr_screens[0]  = mkscreen("Top", top, 0,
            scr_modes[screens_mode].both ? show : 0,
            0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
      scr_screens[image ? 2 : 1] = mkscreen(image ? "VMU" : "Bottom",
            flags, state, show, 0,
            over ? 0.25f : scr_modes[screens_mode].size,
            over ? RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT : 0,
            scr_modes[screens_mode].opacity, 0, 0, 0, 0);
      in->flags      |= RETRO_VIDEO_VIEWS_FLAG_SCREENS;
      in->screens     = scr_screens;
      in->num_screens = 2;
      scr_left_out         = SCR_LEFT_OUT_NONE;
      in->screens_left_out = &scr_left_out;
      switch (scr_modes[screens_mode].place)
      {
         case PLACE_EMPHASIS:
            scr_screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
            break;
         case PLACE_FLIP:
            if (frames_run <= SCR_FLIP_FROM)
               scr_screens[1].flags |= RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
            else if (!(((frames_run - SCR_FLIP_FROM - 1)
                        / SCR_FLIP_PERIOD) & 1))
               scr_screens[0].flags |= RETRO_VIDEO_SCREEN_FLAG_EMPHASIS;
            if (frames_run == SCR_FLIP_SEEN)
               log_cb(RETRO_LOG_INFO,
                     "[video_views] emphasis has moved for %u frames\n",
                     frames_run - SCR_FLIP_FROM);
            break;
         case PLACE_ORDER:
            scr_screens[0].order = 2;
            scr_screens[1].order = 1;
            break;
         case PLACE_PAIR:
         case PLACE_THREE:
            if (!ds_three())
               break;
            scr_screens[2]  = mkscreen("Third", 0,
                  RETRO_VIDEO_SCREEN_STATE_ACTIVE,
                  RETRO_VIDEO_SCREEN_SHOW_SHOWN,
                  0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
            if (scr_modes[screens_mode].place == PLACE_PAIR)
               scr_screens[2].swap_with = 1;
            in->num_screens = 3;
            break;
         default:
            break;
      }
      if (image)
      {
         bool upright = scr_modes[screens_mode].upright_base;
         bool base    = upright || scr_modes[screens_mode].shown_base;
         scr_screens[1] = mkscreen("Bottom",
               upright ? RETRO_VIDEO_SCREEN_FLAG_UPRIGHT : 0,
               RETRO_VIDEO_SCREEN_STATE_ACTIVE,
               base ? RETRO_VIDEO_SCREEN_SHOW_SHOWN
                    : RETRO_VIDEO_SCREEN_SHOW_HIDDEN,
               0, 0.0f, 0, 0.0f, 0, 0, 0, 0);
         if (base)
            scr_screens[2].base = 1;
         if (     vmu_flip
               && vmu_sharp != (((frames_run / SCR_IMAGE_FLIP) & 1) != 0))
         {
            vmu_sharp = !vmu_sharp;
            log_cb(RETRO_LOG_INFO, "[video_views] VMU SHARP %s\n",
                  vmu_sharp ? "on" : "off");
         }
         if (vmu_late && !vmu_sharp && frames_run > SCR_GAP_TO)
         {
            vmu_sharp = true;
            log_cb(RETRO_LOG_INFO, "[video_views] VMU SHARP on\n");
         }
         if (     vmu_late && !vmu_late_settled
               && frames_run > SCR_GAP_TO + SCR_GAP_SETTLED)
         {
            vmu_late_settled = true;
            log_cb(RETRO_LOG_INFO, "[video_views] VMU SHARP settled\n");
         }
         if (vmu_sharp)
            scr_screens[2].flags |= RETRO_VIDEO_SCREEN_FLAG_SHARP;
         if (scr_modes[screens_mode].lend_open)
         {
            scr_screens[2].image = vmu_lend_open();
            if (!scr_screens[2].image)
               scr_screens[2].state = RETRO_VIDEO_SCREEN_STATE_ABSENT;
         }
         else
            scr_screens[2].image = vmu_picture();
         in->num_screens      = 3;
      }
      else if (gel_sent(status))
         gel_screen(in);
      return NULL;
   }
   if (!screens_next)
   {
      struct retro_video_screen_buffer buf;
      memset(&buf, 0, sizeof(buf));
      buf.screen = 1;
      buf.width  = 48;
      buf.height = 32;
      buf.format = RETRO_PIXEL_FORMAT_XRGB8888;
      log_cb(RETRO_LOG_INFO, "[video_views] screen_buffer=%d\n",
            environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER, &buf)
            ? 1 : 0);
   }
   scr_full(in);
   if (screens_next < sizeof(scr_cases) / sizeof(scr_cases[0]))
   {
      name = scr_cases[screens_next].name;
      scr_cases[screens_next++].change(in);
   }
   return name;
}

/* Each case once; the full map again only when its answer changes. */
static void screens_log(const char *name, int accepted)
{
   if (     name == screens_logged && accepted == screens_logged_accepted
         && scr_left_out == screens_logged_left_out)
      return;
   log_cb(RETRO_LOG_INFO,
         "[video_views] screens case=%s accepted=%d left_out=0x%x\n",
         name, accepted, scr_left_out);
   screens_logged          = name;
   screens_logged_accepted = accepted;
   screens_logged_left_out = scr_left_out;
}

/* A mode's screens_left_out, each time it changes. */
static void left_out_log(void)
{
   if (scr_left_out == screens_logged_left_out)
      return;
   log_cb(RETRO_LOG_INFO, "[video_views] left_out=0x%x\n", scr_left_out);
   screens_logged_left_out = scr_left_out;
}

void retro_run(void)
{
   struct retro_video_view v[RETRO_VIDEO_VIEWS_MAX];
   uint32_t c[RETRO_VIDEO_VIEWS_MAX];
   struct retro_video_views views;
   unsigned i, n, fw, fh, cx, cy;
   int accepted    = 0;
   unsigned status = 0;
   const char *screens_case = NULL;
   bool stereo;
   bool hmd;
   bool vr;

   if (core_fps != 60.0 && !(frames_run % 10))
   {
      struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      log_cb(RETRO_LOG_INFO, "[video_views] frame %u at %lld us\n",
            frames_run,
            (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000);
   }
   if (map_change_left >= 0 && !map_change_left--)
      change_map();
   frames_run++;

   input_poll_cb();
   if (!environ_cb(RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS, &status))
      status = 0;
   if (screens_kind == SCREENS_STACK && stack_kind == STACK_SWITCH)
   {
      if (last_status >= 0 && status != (unsigned)last_status)
         stack_switch_send = 10;
      else if (stack_switch_send)
         stack_switch_send--;
   }
   stereo = (status & RETRO_VIDEO_VIEWS_STATUS_STEREO) != 0;
   hmd    = (status & RETRO_VIDEO_VIEWS_STATUS_HMD) != 0;
   vr     = vr_tracking(hmd);
   if (vr)
   {
      read_vr();
      /* Tracked eyes, or for nopair two screens without any. */
      stereo = (vr_kind != VR_NOPAIR);
   }
   else if (vr_kind == VR_POSES && hmd)
      read_vr();

   eye_w = eye_h = 0;
   if (vr && grid_sized())
   {
      /* No narrower than the frame tag, which would spill over. */
      eye_w = (last_rec_w >= 332 && last_rec_w < grid_cap) ? last_rec_w
         : grid_cap;
      eye_h = (last_rec_h >= 64 && last_rec_h < grid_cap) ? last_rec_h
         : grid_cap;
   }
   frame_size(&fw, &fh);
   if (fw != geo_w || fh != geo_h)
   {
      /* A grid frame is not the size declared at load. */
      if (geo_w || grid_sized())
      {
         struct retro_system_av_info av;
         retro_get_system_av_info(&av);
         environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &av.geometry);
      }
      geo_w = fw;
      geo_h = fh;
   }
   n = build_map(v, c, stereo);
   if (screens_kind == SCREENS_STACK)
      stack_colours(v, c, n, status);
   if (     screens_kind == SCREENS_MODE && scr_modes[screens_mode].gel
         && !gel_sent(status))
      c[0] = gel_multiply(c[0]);
   if (HW_IS_VULKAN(hw_kind))
   {
      if (!vk_ready)
      {
         video_cb(NULL, fw, fh, 0);
         return;
      }
   }
#ifdef _WIN32
   else if (hw_kind == HW_D3D11)
   {
      if (!d3d)
      {
         video_cb(NULL, fw, fh, 0);
         return;
      }
   }
   else if (hw_kind == HW_D3D12)
   {
      if (!d12)
      {
         video_cb(NULL, fw, fh, 0);
         return;
      }
   }
   else if (hw_kind == HW_D3D9)
   {
      if (!d9)
      {
         video_cb(NULL, fw, fh, 0);
         return;
      }
   }
#endif
   else if (hw_kind != HW_OFF)
   {
      if (!gl_ready)
      {
         video_cb(NULL, fw, fh, 0);
         return;
      }
      p_glBindFramebuffer(GL_FRAMEBUFFER,
            (unsigned)hw_render.get_current_framebuffer());
      if (gl_clears())
         p_glEnable(GL_SCISSOR_TEST);
   }
   rect(0, 0, fw, fh, fw, fh, COL_BG);
   for (i = 0; i < n; i++)
   {
      if (     grid_scene && vr && vr_fs_ok
            && (v[i].eye == RETRO_VIDEO_VIEW_EYE_LEFT
               || v[i].eye == RETRO_VIDEO_VIEW_EYE_RIGHT)
            && (hw_kind == HW_OFF || hw_kind >= HW_VULKAN))
         draw_scene(&v[i], fw,
               &vr_fs.eyes[v[i].eye == RETRO_VIDEO_VIEW_EYE_RIGHT],
               vr_kind == VR_STAGE);
      else if (pattern == PATTERN_CHECKER)
         fill_checker(v[i].x, v[i].y, v[i].width, v[i].height, fw);
      else if (pattern == PATTERN_NOISE)
         fill_noise(v[i].x, v[i].y, v[i].width, v[i].height, fw);
      else
         rect(v[i].x, v[i].y, v[i].width, v[i].height, fw, fh, c[i]);
      if (i == 0 && screens_kind == SCREENS_STACK && stack_kind == STACK_STYLES)
         rect(v[i].x, v[i].y + v[i].height / 2, v[i].width / 4,
               v[i].height / 2, fw, fh, 0xDCDCDC);
      if (     i == 0 && screens_kind == SCREENS_STACK
            && stack_kind == STACK_SWITCH
            && !(status & RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY))
         rect(v[i].x + v[i].width / 2, v[i].y, v[i].width / 2,
               v[i].height, fw, fh, 0x323232);
      if (screens_kind == SCREENS_STACK && stack_kind == STACK_GL_EDGE)
      {
         rect(v[i].x, v[i].y, v[i].width, 1, fw, fh,
               i == 0 ? 0xF00000 : 0xF0F000);
         rect(v[i].x, v[i].y + v[i].height - 1, v[i].width, 1, fw, fh,
               i == 0 ? 0x00F000 : 0xF000F0);
      }
      rect(v[i].x, v[i].y, 8, 8, fw, fh, COL_WHITE);
      if (vr && v[i].eye != RETRO_VIDEO_VIEW_EYE_NONE)
         frame_tag(&v[i], fw, fh);
   }

   /* A map changed to none clears the one sent before. */
   if (map_kind != MAP_NONE || map_changed)
   {
      memset(&views, 0, sizeof(views));
      views.views     = v;
      views.num_views = (map_kind == MAP_NONE) ? 0 : n;
      if (vr)
      {
         views.flags           = RETRO_VIDEO_VIEWS_FLAG_TRACKED;
         views.reference_space = (vr_kind == VR_STAGE)
            ? RETRO_VR_REFERENCE_SPACE_STAGE
            : RETRO_VR_REFERENCE_SPACE_LOCAL;
      }
      if (     (screens_kind != SCREENS_OFF && map_kind == MAP_DS)
            || ((screens_kind == SCREENS_MODE || screens_kind == SCREENS_STACK)
                && map_kind == MAP_3DS))
      {
         if (screens_kind == SCREENS_STACK)
            stack_add(&views, status);
         else
            screens_case = screens_add(&views, status);
      }
      accepted        = environ_cb(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS,
            &views) ? 1 : 0;
      if (screens_case)
         screens_log(screens_case, accepted);
      else if (views.num_screens)
      {
         if (screens_kind == SCREENS_STACK)
            stack_answer(status, accepted);
         left_out_log();
         if (screens_kind == SCREENS_MODE && scr_modes[screens_mode].image)
            vmu_answer(accepted);
      }
      if (     (int)hmd != last_hmd
            || views.recommended_view_width != last_rec_w
            || views.recommended_view_height != last_rec_h)
      {
         log_cb(RETRO_LOG_INFO, "[video_views] hmd=%d recommended=%ux%u\n",
               hmd ? 1 : 0, views.recommended_view_width,
               views.recommended_view_height);
         last_hmd   = hmd ? 1 : 0;
         last_rec_w = views.recommended_view_width;
         last_rec_h = views.recommended_view_height;
      }
   }
   if (     ((screens_kind == SCREENS_MODE && scr_modes[screens_mode].gel)
          || (screens_kind == SCREENS_STACK && stack_kind == STACK_SWITCH))
         && (int)status != last_status)
   {
      bool sent = screens_kind == SCREENS_STACK
         ? (status & RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY) != 0
         : gel_sent(status);
      log_cb(RETRO_LOG_INFO, "[video_views] gel sent=%d baked=%d\n",
            sent ? 1 : 0, sent ? 0 : 1);
   }
   log_status(status, accepted, n);

   if (     log_pointer(0, fw, fh, &cx, &cy)
         && cx >= 4 && cx + 5 <= fw && cy >= 4 && cy + 5 <= fh)
   {
      rect(cx - 4, cy, 9, 1, fw, fh, COL_WHITE);
      rect(cx, cy - 4, 1, 9, fw, fh, COL_WHITE);
   }
   log_pointer(1, fw, fh, &cx, &cy);
   log_pads();
   log_lightgun(fw, fh);
   update_rumble();

   if (screens_repeat())
   {
      if (gl_clears())
         p_glDisable(GL_SCISSOR_TEST);
      video_cb(NULL, fw, fh,
            screens_kind == SCREENS_STACK && stack_kind == STACK_SWITCH
            ? fw * sizeof(uint32_t) : 0);
   }
   else if (HW_IS_VULKAN(hw_kind))
   {
      if (vk_send(fw, fh))
         video_cb(RETRO_HW_FRAME_BUFFER_VALID, fw, fh, 0);
      else
         video_cb(NULL, fw, fh, 0);
   }
#ifdef _WIN32
   else if (hw_kind == HW_D3D11)
      video_cb(d3d_send(fw, fh) ? RETRO_HW_FRAME_BUFFER_VALID : NULL,
            fw, fh, 0);
   else if (hw_kind == HW_D3D12)
      video_cb(d12_send(fw, fh) ? RETRO_HW_FRAME_BUFFER_VALID : NULL,
            fw, fh, 0);
   else if (hw_kind == HW_D3D9)
      video_cb(d9_send(fw, fh) ? RETRO_HW_FRAME_BUFFER_VALID : NULL,
            fw, fh, 0);
#endif
   else if (hw_kind != HW_OFF)
   {
      p_glDisable(GL_SCISSOR_TEST);
      if (!gl_clears())
         gl_upload(fw, fh);
      video_cb(RETRO_HW_FRAME_BUFFER_VALID, fw, fh, 0);
   }
   else if (rgb565)
      send_rgb565(fw, fh);
   else if (frame_hdr)
      send_hdr(fw, fh);
   else
      video_cb(frame_buf, fw, fh, fw * sizeof(uint32_t));
}

/* For run-ahead's image cases: the frame count alone. Each instance
 * keeps its own picture serial, as the frontend keeps a store for each.
 * The other modes save nothing. */
static bool saves_state(void)
{
   return (screens_kind == SCREENS_MODE && scr_modes[screens_mode].image)
       || (screens_kind == SCREENS_STACK && stack_kind == STACK_SWITCH);
}

size_t retro_serialize_size(void)
{
   return saves_state() ? sizeof(frames_run) : 0;
}

bool retro_serialize(void *data, size_t size)
{
   if (!saves_state() || size < sizeof(frames_run))
      return false;
   memcpy(data, &frames_run, sizeof(frames_run));
   return true;
}

bool retro_unserialize(const void *data, size_t size)
{
   if (!saves_state() || size < sizeof(frames_run))
      return false;
   memcpy(&frames_run, data, sizeof(frames_run));
   return true;
}

void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   (void)index;
   (void)enabled;
   (void)code;
}

bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   (void)game;
   read_options();
   if (rgb565 && hw_kind == HW_OFF)
      fmt = RETRO_PIXEL_FORMAT_RGB565;
   else
      rgb565 = false;
   if (hdr_fmt != RETRO_PIXEL_FORMAT_XRGB8888 && hw_kind == HW_OFF)
      fmt = hdr_fmt;
   else
      hdr_fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
      return false;
   free(frame_hdr);
   frame_hdr = NULL;
   if (hdr_fmt != RETRO_PIXEL_FORMAT_XRGB8888)
   {
      unsigned k;
      for (k = 0; k < 256; k++)
      {
         double v     = k / 255.0;
         srgb_half[k] = half_of((float)(v <= 0.04045 ? v / 12.92
                  : pow((v + 0.055) / 1.055, 2.4)));
      }
      if (!(frame_hdr = malloc(FRAME_MAX_PIXELS * 4 * sizeof(uint16_t))))
         return false;
   }
   if (!environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble))
      memset(&rumble, 0, sizeof(rumble));
   if (HW_IS_VULKAN(hw_kind))
   {
      memset(&hw_render, 0, sizeof(hw_render));
      hw_render.context_type    = RETRO_HW_CONTEXT_VULKAN;
      hw_render.version_major   = VK_API_VERSION_1_1;
      hw_render.cache_context   = (hw_kind == HW_VULKAN_KEEP);
      hw_render.context_reset   = vk_context_reset;
      hw_render.context_destroy = vk_context_destroy;
      if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
         return false;
   }
#ifdef _WIN32
   else if (hw_kind == HW_D3D11)
   {
      struct retro_hw_render_context_negotiation_interface probe;
      memset(&hw_render, 0, sizeof(hw_render));
      hw_render.context_type    = RETRO_HW_CONTEXT_D3D11;
      hw_render.version_major   = 11;
      hw_render.context_reset   = d3d_context_reset;
      hw_render.context_destroy = d3d_context_destroy;
      if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
         return false;
      probe.interface_type    =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
      probe.interface_version = 0;
      d3d_nego.interface_type =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
      d3d_nego.interface_version =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11_VERSION;
      d3d_nego.max_render_interface_version =
         RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
      if (     environ_cb(
                  RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT,
                  &probe)
            && probe.interface_version >= 1)
         environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
               &d3d_nego);
   }
   else if (hw_kind == HW_D3D12)
   {
      struct retro_hw_render_context_negotiation_interface probe;
      memset(&hw_render, 0, sizeof(hw_render));
      hw_render.context_type    = RETRO_HW_CONTEXT_D3D12;
      hw_render.version_major   = 12;
      hw_render.context_reset   = d12_context_reset;
      hw_render.context_destroy = d12_context_destroy;
      if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
         return false;
      probe.interface_type    =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
      probe.interface_version = 0;
      d12_nego.interface_type =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
      d12_nego.interface_version =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION;
      d12_nego.max_render_interface_version =
         RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
      if (     environ_cb(
                  RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT,
                  &probe)
            && probe.interface_version >= 1)
         environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
               &d12_nego);
   }
   else if (hw_kind == HW_D3D9)
   {
      memset(&hw_render, 0, sizeof(hw_render));
      hw_render.context_type    = RETRO_HW_CONTEXT_D3D9;
      hw_render.version_major   = 9;
      hw_render.context_reset   = d9_context_reset;
      hw_render.context_destroy = d9_context_destroy;
      if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
         return false;
   }
#endif
   else if (hw_kind != HW_OFF)
   {
      memset(&hw_render, 0, sizeof(hw_render));
      hw_render.context_type       = RETRO_HW_CONTEXT_OPENGL_CORE;
      hw_render.version_major      = 3;
      hw_render.version_minor      = 2;
      if (hw_gl_compat)
      {
         hw_render.context_type    = RETRO_HW_CONTEXT_OPENGL;
         hw_render.version_major   = 0;
         hw_render.version_minor   = 0;
      }
      else if (hw_gles3)
      {
         hw_render.context_type    = RETRO_HW_CONTEXT_OPENGLES3;
         hw_render.version_major   = 3;
         hw_render.version_minor   = 0;
      }
      hw_render.context_reset      = context_reset;
      hw_render.context_destroy    = context_destroy;
      hw_render.bottom_left_origin = (hw_kind == HW_GL);
      if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render))
         return false;
   }
   return true;
}

bool retro_load_game_special(unsigned type,
      const struct retro_game_info *info, size_t num)
{
   (void)type;
   (void)info;
   (void)num;
   return false;
}

void retro_unload_game(void)
{
   free(frame_hdr);
   frame_hdr = NULL;
}
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
