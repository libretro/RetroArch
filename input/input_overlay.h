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

#ifndef INPUT_OVERLAY_H__
#define INPUT_OVERLAY_H__

#include <stdint.h>
#include <string.h>
#include <boolean.h>

#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <formats/image.h>
#include <queues/task_queue.h>

#include "input_types.h"
#include "overlay_v2_motion.h"

#define OVERLAY_GET_KEY(state, key) (((state)->keys[(key) / 32] >> ((key) % 32)) & 1)
#define OVERLAY_SET_KEY(state, key) (state)->keys[(key) / 32] |= 1 << ((key) % 32)


#define CUSTOM_BINDS_U32_COUNT ((RARCH_CUSTOM_BIND_LIST_END - 1) / 32 + 1)

#define OVERLAY_MAX_TOUCH 16
#define OVERLAY_LIGHTGUN_TRIG_MAX_DELAY 15

RETRO_BEGIN_DECLS

enum overlay_hitbox
{
   OVERLAY_HITBOX_RADIAL = 0,
   OVERLAY_HITBOX_RECT,
   OVERLAY_HITBOX_NONE
};

enum overlay_type
{
   OVERLAY_TYPE_BUTTONS = 0,
   OVERLAY_TYPE_ANALOG_LEFT,
   OVERLAY_TYPE_ANALOG_RIGHT,
   OVERLAY_TYPE_DPAD_AREA,
   OVERLAY_TYPE_ABXY_AREA,
   OVERLAY_TYPE_KEYBOARD,
   OVERLAY_TYPE_ANALOG_L2,
   OVERLAY_TYPE_ANALOG_R2,
   OVERLAY_TYPE_LAST
};

/* Superset of overlay_type for menu entries */
enum overlay_menu_type
{
   OVERLAY_TYPE_OSK_TOGGLE = OVERLAY_TYPE_LAST
};

enum overlay_status
{
   OVERLAY_STATUS_NONE = 0,
   OVERLAY_STATUS_DEFERRED_CONFIG,
   OVERLAY_STATUS_DEFERRED_LOAD,
   OVERLAY_STATUS_DEFERRED_LOADING_IMAGE,
   OVERLAY_STATUS_DEFERRED_LOADING_IMAGE_PROCESS,
   OVERLAY_STATUS_DEFERRED_LOADING,
   OVERLAY_STATUS_DEFERRED_DONE,
   OVERLAY_STATUS_DEFERRED_ERROR
};

enum overlay_image_transfer_status
{
   OVERLAY_IMAGE_TRANSFER_NONE = 0,
   OVERLAY_IMAGE_TRANSFER_BUSY,
   OVERLAY_IMAGE_TRANSFER_DONE,
   OVERLAY_IMAGE_TRANSFER_DESC_IMAGE_ITERATE,
   OVERLAY_IMAGE_TRANSFER_DESC_ITERATE,
   OVERLAY_IMAGE_TRANSFER_DESC_DONE,
   OVERLAY_IMAGE_TRANSFER_ERROR
};

enum overlay_orientation
{
   OVERLAY_ORIENTATION_NONE = 0,
   OVERLAY_ORIENTATION_LANDSCAPE,
   OVERLAY_ORIENTATION_PORTRAIT
};

static INLINE enum overlay_orientation input_overlay_name_orientation(const char *name)
{
   if (strstr(name, "landscape"))
      return OVERLAY_ORIENTATION_LANDSCAPE;
   if (strstr(name, "portrait"))
      return OVERLAY_ORIENTATION_PORTRAIT;
   return OVERLAY_ORIENTATION_NONE;
}

enum overlay_show_input_type
{
   OVERLAY_SHOW_INPUT_NONE = 0,
   OVERLAY_SHOW_INPUT_TOUCHED,
   OVERLAY_SHOW_INPUT_PHYSICAL,
   OVERLAY_SHOW_INPUT_LAST
};

enum OVERLAY_LOADER_FLAGS
{
   /* Animated images load as stills: no file bytes are kept. */
   OVERLAY_LOADER_NO_ANIM      = (1 << 0),
   OVERLAY_LOADER_IS_OSK       = (1 << 1),
   OVERLAY_LOADER_KEY_LEGENDS  = (1 << 2),
   /* A desc of the pack names the LED its image shows (_led). */
   OVERLAY_LOADER_HAS_LEDS     = (1 << 3),
   /* The pack's images were decoded together before the first
    * overlay was parsed (task_overlay_predecode) */
   OVERLAY_LOADER_PREDECODED   = (1 << 4),
   /* Snapshot the built-in keyboard theme for the asynchronous loader. */
   OVERLAY_LOADER_THEME_SHIFT  = 5,
   OVERLAY_LOADER_BUTTON_SHIFT = 8,
   OVERLAY_LOADER_THEME_MASK   = (3 << OVERLAY_LOADER_THEME_SHIFT)
};

enum INPUT_OVERLAY_FLAGS
{
   INPUT_OVERLAY_ENABLE  = (1 << 0),
   INPUT_OVERLAY_ALIVE   = (1 << 1),
   INPUT_OVERLAY_BLOCKED = (1 << 2),
   INPUT_OVERLAY_IS_OSK  = (1 << 3),
   INPUT_OVERLAY_GAMEPAD_HIDDEN = (1 << 4),
   /* The driver declined the pack's textures (load_textures): pages
    * go through load() until the next enable. */
   INPUT_OVERLAY_TEXTURES_DECLINED = (1 << 5),
   /* The pack names its LED images (overlayN_descM_led): the overlay
    * LED driver shows and hides those, and ledN_map is not used. */
   INPUT_OVERLAY_HAS_LEDS = (1 << 6),
   /* A stylus is in use: the overlay stays loaded but is not drawn,
    * takes no touches and answers no pointer queries, so the pen
    * reaches the core through the input driver. Level-triggered from
    * the run loop. */
   INPUT_OVERLAY_STYLUS_HIDDEN = (1 << 7),
   /* Loaded with animated images off: every image is a still. */
   INPUT_OVERLAY_NO_ANIM = (1 << 8),
   /* Set after composition, since a failed pair falls back to looping. */
   INPUT_OVERLAY_HAS_LOOPS = (1 << 9),
   INPUT_OVERLAY_HAS_PAIRS = (1 << 10),
   /* Every cached image on the active page has alpha_sent[0]. */
   INPUT_OVERLAY_ALPHA_UNIFORM = (1 << 11),
   /* The page's textures are queued for the driver (threaded video):
    * its pixels stay until the driver is known to have taken them. */
   INPUT_OVERLAY_PAGE_QUEUED = (1 << 12)
};

enum OVERLAY_FLAGS
{
   OVERLAY_FULL_SCREEN        = (1 << 0),
   OVERLAY_BLOCK_SCALE        = (1 << 1),
   OVERLAY_BLOCK_X_SEPARATION = (1 << 2),
   OVERLAY_BLOCK_Y_SEPARATION = (1 << 3),
   OVERLAY_AUTO_X_SEPARATION  = (1 << 4),
   OVERLAY_AUTO_Y_SEPARATION  = (1 << 5),
   OVERLAY_HAS_VIEWPORT       = (1 << 6),
   OVERLAY_VIEWPORT_FILL      = (1 << 7),
   /* At least one desc on the page does something when pressed. A
    * page of nothing but "nul" buttons (an LED or decoration overlay)
    * takes no input, so it has no claim on the menu's mouse. */
   OVERLAY_TAKES_INPUT        = (1 << 8),
   /* Slot zero holds the page background when this flag is set. */
   OVERLAY_HAS_BASE_IMAGE     = (1 << 9),
   OVERLAY_SECONDARY_DISPLAY  = (1 << 10),
   OVERLAY_PRIMARY_DISPLAY    = (1 << 11),
   /* Generated controls have no stable legacy LED slot numbers. */
   OVERLAY_HAS_SHAPES         = (1 << 12),
   OVERLAY_HAS_TRAVEL         = (1 << 13)
};

enum OVERLAY_DESC_FLAGS
{
   OVERLAY_DESC_MOVABLE             = (1 << 0),
   /* If true, blocks input from overlapped hitboxes */
   OVERLAY_DESC_EXCLUSIVE           = (1 << 1),
   /* Similar, but only applies after range_mod takes effect */
   OVERLAY_DESC_RANGE_MOD_EXCLUSIVE = (1 << 2),
   /* Only explicit page targets participate in auto-rotation. */
   OVERLAY_DESC_TARGET_PORTRAIT     = (1 << 3),
   OVERLAY_DESC_TARGET_LANDSCAPE    = (1 << 4),
   OVERLAY_DESC_HAS_IMAGE           = (1 << 5),
   OVERLAY_DESC_HORIZONTAL          = (1 << 6),
   OVERLAY_DESC_INVERT              = (1 << 7)
};

enum overlay_lightgun_action
{
   OVERLAY_LIGHTGUN_ACTION_NONE = 0,
   OVERLAY_LIGHTGUN_ACTION_TRIGGER,
   OVERLAY_LIGHTGUN_ACTION_RELOAD,
   OVERLAY_LIGHTGUN_ACTION_AUX_A,
   OVERLAY_LIGHTGUN_ACTION_AUX_B,
   OVERLAY_LIGHTGUN_ACTION_AUX_C,
   OVERLAY_LIGHTGUN_ACTION_START,
   OVERLAY_LIGHTGUN_ACTION_SELECT,
   OVERLAY_LIGHTGUN_ACTION_DPAD_UP,
   OVERLAY_LIGHTGUN_ACTION_DPAD_DOWN,
   OVERLAY_LIGHTGUN_ACTION_DPAD_LEFT,
   OVERLAY_LIGHTGUN_ACTION_DPAD_RIGHT,

   OVERLAY_LIGHTGUN_ACTION_END
};

enum overlay_mouse_button
{
   OVERLAY_MOUSE_BTN_NONE = 0,
   OVERLAY_MOUSE_BTN_LMB,
   OVERLAY_MOUSE_BTN_RMB,
   OVERLAY_MOUSE_BTN_MMB,

   OVERLAY_MOUSE_BTN_END
};

/* Overlay driver acts as a medium between input drivers
 * and video driver.
 *
 * Coordinates are fetched from input driver, and an
 * overlay with pressable actions are displayed on-screen.
 *
 * This interface requires that the video driver has support
 * for the overlay interface.
 */

typedef struct video_overlay_interface
{
   void (*enable)(void *data, bool state);
   bool (*load)(void *data,
         const void *images, unsigned num_images);
   /* Show @num_textures textures video_driver_texture_load() made,
    * in place of load(): the driver takes the same per-image
    * geometry and alpha as for load() but uploads nothing and owns
    * nothing - the textures are the overlay pack's, uploaded once
    * for every page and unloaded by the frontend after enable(false).
    * A page switch is then a pass over indices. Optional; a driver
    * without it takes load() on every switch as before. */
   bool (*load_textures)(void *data,
         const uintptr_t *textures, unsigned num_textures);
   void (*tex_geom)(void *data, unsigned image,
         float x, float y, float w, float h);
   void (*vertex_geom)(void *data, unsigned image,
         float x, float y, float w, float h);
   void (*full_screen)(void *data, bool enable);
   void (*set_alpha)(void *data, unsigned image, float mod);
   /* Optional per-page presentation target. */
   void (*secondary_display)(void *data, bool secondary);
   /* Optional clockwise rotation in radians about a square image's centre. */
   void (*vertex_rotate)(void *data, unsigned image,
         float x, float y, float w, float h, float radians);
   /* Optional per-instance RGB multiplier (0xRRGGBB), independent of alpha. */
   void (*set_tint)(void *data, unsigned image, uint32_t rgb);
} video_overlay_interface_t;

typedef struct overlay_eightway_config
{
   input_bits_t up;
   input_bits_t right;
   input_bits_t down;
   input_bits_t left;

   input_bits_t up_right;
   input_bits_t up_left;
   input_bits_t down_right;
   input_bits_t down_left;

   /* diagonal sensitivity */
   float* slope_high;
   float* slope_low;
} overlay_eightway_config_t;

struct overlay_desc
{
   enum overlay_hitbox hitbox;
   enum overlay_type type;

   unsigned next_index;
   /* Index into the page's own image list (load_images / the page's
    * textures). Every desc with an image gets its own entry, even when
    * several share one file. */
   unsigned image_index;
   /* Index into the pack's unique images (ol->images and the anim_*
    * arrays), which are deduplicated by path. Only meaningful when the
    * desc has an image. */
   unsigned pack_image_index;

   float alpha_mod;
   float range_mod;
   float analog_saturate_pct;
   float steering_origin, stick_origin_y;
   struct overlay_stick_settings stick;
   bool floating_ring;
   bool shaft, grip, grip_pressed, grip_lit;
   uint8_t stick_level, sent_level, gate_state;
   bool gate_changed;
   float range_x, range_y;
   /* Authored image half-extents after visual scaling, in page units. */
   float visual_range_x, visual_range_y;
   float range_x_mod, range_y_mod;
   float mod_x, mod_y, mod_w, mod_h;
   float delta_x, delta_y;
   /* the delta its image was last drawn at: a movable desc's geometry
    * goes to the driver only when it moves */
   float sent_dx, sent_dy;
   float x;
   float y;
   /* These are 'raw' x/y values shifted
    * by a user-configured offset (c.f.
    * OVERLAY_X/Y_SEPARATION). Used to determine
    * correct hitbox locations. By default,
    * will be equal to x/y */
   float x_shift;
   float y_shift;

   /* These values are used only for hitbox
    * detection. A hitbox can be stretched in
    * any direction(s) by its 'reach' values */
   float x_hitbox;
   float y_hitbox;
   float range_x_hitbox, range_y_hitbox;
   float reach_right, reach_left, reach_up, reach_down;

   /* This is a retro_key value for keyboards */
   unsigned retro_key_idx;

   /* This is a bit mask of all input binds to set with this overlay control */
   input_bits_t button_mask;

   overlay_eightway_config_t *eightway_config;

   /* Nonzero if pressed. Lower bits used for pointer indexes */
   uint32_t touch_mask;
   uint32_t old_touch_mask;

   /* The LED (1-based, as ledN_map counts) whose state this desc's
    * image shows under the overlay LED driver; 0 for none. */
   uint8_t led;
   uint8_t flags;
   bool fader; /* Follow the full trigger axis instead of quarter travel. */
   uint8_t detents; /* Equal intervals across full travel, zero for continuous. */
   bool track_light; /* Paired rail immediately precedes this cap. */
   uint8_t last_step;
   uint16_t rotation_range; /* degrees at full steering lock */
};

struct overlay
{
   struct overlay_desc *descs;
   struct overlay_v2_motion *motions;
   struct texture_image *load_images;
   /* The pack's texture handle of each load_images entry, valid while
    * the overlay is enabled on a driver with load_textures; views
    * into input_overlay_t::page_textures. */
   uintptr_t *textures;
   /* The pack's unique image behind each of those handles, alongside
    * them in the same block. */
   uint32_t *texture_images;

   unsigned load_images_size;
   unsigned rotation_target; /* One-based page, zero uses overlay_next switches. */
   unsigned source_dims; /* Base image dimensions for pixel-authored descriptors. */
   unsigned id;

   size_t size;
   size_t pos;

   float mod_x, mod_y, mod_w, mod_h;
   float x, y, w, h;
   float center_x, center_y;
   float aspect_ratio;

   /* Viewport override - normalized coordinates (0.0-1.0) */
   struct
   {
      float x;
      float y;
      float w;
      float h;
   } viewport;

   struct
   {
      float alpha_mod;
      float range_mod;

      bool normalized;
   } config;

   char name[64];

   uint16_t flags;
};

/* A page override takes priority without changing the action of any
 * button. Older presets use the first switch for the other orientation. */
static INLINE bool input_overlay_rotation_destination(const struct overlay *page,
      enum overlay_orientation screen, unsigned *index)
{
   enum overlay_orientation current = input_overlay_name_orientation(page->name);
   unsigned flag = screen == OVERLAY_ORIENTATION_PORTRAIT
         ? OVERLAY_DESC_TARGET_PORTRAIT : OVERLAY_DESC_TARGET_LANDSCAPE;
   size_t i;
   if (current == OVERLAY_ORIENTATION_NONE || current == screen)
      return false;
   if (page->rotation_target)
   {
      *index = page->rotation_target - 1;
      return true;
   }
   for (i = 0; i < page->size; i++)
      if (page->descs[i].flags & flag)
      {
         *index = page->descs[i].next_index;
         return true;
      }
   return false;
}

typedef struct input_overlay_state
{
   uint32_t keys[RETROK_LAST / 32 + 1];
   /* Left X, Left Y, Right X, Right Y */
   int16_t analog[4];
   int16_t triggers[2];
   /* This is a bitmask of (1 << key_bind_id). */
   input_bits_t buttons;

   /* Input pointers from input_state: x, y as VIDEO_POS_PACK */
   uint32_t touch[OVERLAY_MAX_TOUCH];
   int touch_count;
} input_overlay_state_t;

/* Run after touch arbitration. A held fader supplies pressure without
 * inventing a touch or replacing a stronger input on the same trigger. */
static INLINE void input_overlay_hold_fader(input_overlay_state_t *state,
      struct overlay_desc *desc, struct overlay_v2_motion *m,
      float page_w, float page_h, bool blocked)
{
   unsigned axis = desc->type == OVERLAY_TYPE_ANALOG_R2;
   float position;
   if (blocked)
      m->held_travel = 0;
   else if (desc->touch_mask)
      m->held_travel = m->travel;
   m->travel = m->held_travel;
   if (state->triggers[axis] < m->travel)
      state->triggers[axis] = m->travel;
   position = m->travel * (2.0f / 32767.0f) - 1.0f;
   if (desc->flags & OVERLAY_DESC_INVERT)
      position = -position;
   if (desc->flags & OVERLAY_DESC_HORIZONTAL)
      desc->delta_x = position * desc->range_x * page_w;
   else
      desc->delta_y = position * desc->range_y * page_h;
}

/* Add the digital stage to this poll without changing analog pressure
 * or clearing a button contributed by another finger. */
static INLINE bool input_overlay_trigger_click(input_overlay_state_t *state,
      struct overlay_v2_motion *m, enum overlay_type type)
{
   unsigned id = type == OVERLAY_TYPE_ANALOG_R2 ?
         RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2;
   bool clicked = overlay_v2_crossed(m->digital_threshold, m->travel, &m->digital_pressed);
   if (m->digital_pressed)
      BIT256_SET(state->buttons, id);
   return clicked;
}

/* Slide from the bottom of the configured touch area to the top.
 * A captured finger can travel beyond the resting hitbox. */
static INLINE int16_t input_overlay_slide_travel(const struct overlay_desc *desc,
      float y)
{
   float amount;
   if (!(desc->range_y_hitbox > 0.0f))
      return 0;
   amount = (desc->y_hitbox - y) / desc->range_y_hitbox;
   return amount <= -1.0f ? 0 : amount >= 1.0f ? 32767 :
         (int16_t)((amount + 1.0f) * 16383.5f);
}

/* Slide and trigger releases are silent. Preserve simultaneous changes
 * from other controls, including commands in later words. */
static INLINE bool input_overlay_feedback_changed(input_overlay_state_t *now,
      input_overlay_state_t *old, uint32_t released, const input_bits_t *slides)
{
   if (slides)
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(now->buttons.data); i++)
      {
         uint32_t silent = slides->data[i] | (i ? 0 : released);
         if ((now->buttons.data[i] ^ old->buttons.data[i]) & ~silent)
            return true;
      }
      return false;
   }
   if ((now->buttons.data[0] ^ old->buttons.data[0]) & ~released)
      return true;
   return bits_any_different(now->buttons.data + 1, old->buttons.data + 1,
         ARRAY_SIZE(now->buttons.data) - 1);
}

/* Release the page's detents before it goes into the cache. A new
 * contact in the hysteresis band must start from the resting state. */
static INLINE void input_overlay_reset_travel(const struct overlay *page)
{
   size_t i;
   if (!page || !(page->flags & OVERLAY_HAS_TRAVEL))
      return;
   for (i = 0; i < page->size; i++)
   {
      struct overlay_v2_motion *m = &page->motions[i];
      m->digital_pressed = m->latched = m->toggle_down = false;
      m->travel = m->held_travel = 0;
      if (m->toggle)
      {
         m->pressed = m->started = false;
         m->phase_us = 0;
      }
      if (m->depth)
         m->visual_scale = 1.0f;
   }
}

static INLINE int16_t input_overlay_steer(struct overlay_desc *desc,
      float x, bool first_touch)
{
   float travel = desc->range_x * desc->analog_saturate_pct;
   float v;
   if (first_touch)
      desc->steering_origin = x;
   if (!(travel > 0.0f))
      return 0;
   v = (x - desc->steering_origin) / travel;
   if (desc->flags & OVERLAY_DESC_INVERT)
      v = -v;
   if (desc->detents)
      v = overlay_v2_snap_axis(v, desc->detents);
   return v <= -1.0f ? -32767 : v >= 1.0f ? 32767 : (int16_t)(v * 32767.0f);
}

/* A selector resumes from its retained stop on a new drag. */
static INLINE int16_t input_overlay_selector(struct overlay_desc *desc,
      struct overlay_v2_motion *m, float x, bool first)
{
   if (first)
   {
      float offset = desc->range_x * desc->analog_saturate_pct * (m->held_travel / 32767.0f);
      desc->steering_origin = x + ((desc->flags & OVERLAY_DESC_INVERT) ? offset : -offset);
      return m->held_travel;
   }
   return input_overlay_steer(desc, x, false);
}

static INLINE void input_overlay_hold_selector(input_overlay_state_t *state,
      struct overlay_desc *desc, struct overlay_v2_motion *m, float page_w, bool blocked)
{
   unsigned axis = desc->type == OVERLAY_TYPE_ANALOG_RIGHT ? 2 : 0;
   if (blocked)
      m->held_travel = 0;
   else if (desc->touch_mask)
      m->held_travel = m->travel;
   if (!state->analog[axis])
      state->analog[axis] = m->held_travel;
   desc->delta_y = 0;
   desc->delta_x = desc->range_x * page_w * (m->held_travel / 32767.0f);
}

static INLINE float input_overlay_switch_offset(const struct overlay_v2_motion *m,
      const struct overlay_desc *desc, float page_w)
{
   return desc->range_x * page_w * (m->latched ? 0.5f : -0.5f);
}

/* Read real touches before show-inputs adds synthetic highlights. */
static INLINE bool input_overlay_toggle(struct overlay_v2_motion *m,
      struct overlay_desc *desc, float page_w, bool blocked)
{
   bool down = desc->touch_mask != 0;
   bool click = !blocked && down && !m->toggle_down;
   if (blocked)
      m->latched = false;
   else if (click)
      m->latched = !m->latched;
   m->toggle_down = down;
   if (m->toggle == 2)
   {
      desc->delta_x = input_overlay_switch_offset(m, desc, page_w);
      desc->delta_y = 0;
   }
   return click;
}

/* Use the snapped position after arbitration. A new finger establishes
 * the starting stop without producing a spurious crossing. */
static INLINE bool input_overlay_step_changed(struct overlay_desc *desc,
      float page_w, float page_h)
{
   bool horizontal = (desc->flags & OVERLAY_DESC_HORIZONTAL) != 0;
   float range = horizontal ? desc->range_x * page_w : desc->range_y * page_h;
   float offset = horizontal ? desc->delta_x : desc->delta_y;
   unsigned old = desc->last_step;
   if (!(range > 0) || !(offset >= -range && offset <= range))
      return false;
   desc->last_step = (uint8_t)((offset / range + 1.0f) * 0.5f * desc->detents + 0.5f);
   return old != desc->last_step;
}

/* A pedal covers the full range from one end of its track to the other.
 * Clamp beyond the track while the original finger retains capture. */
static INLINE int16_t input_overlay_pedal(const struct overlay_desc *desc,
      float dx, float dy)
{
   bool horizontal = (desc->flags & OVERLAY_DESC_HORIZONTAL) != 0;
   float range = horizontal ? desc->range_x : desc->range_y;
   float v;
   if (!(range > 0.0f))
      return 0;
   v = (horizontal ? dx : dy) / range;
   if (desc->flags & OVERLAY_DESC_INVERT)
      v = -v;
   if (desc->detents)
      v = overlay_v2_snap_axis(v, desc->detents);
   return v <= -1.0f ? 0 : v >= 1.0f ? 32767 : (int16_t)((v + 1.0f) * 16383.5f);
}

typedef struct input_overlay_mouse_state
{
   float scale_x;
   float scale_y;

   uint32_t prev_screen_pos;   /* VIDEO_POS_PACK */

   /* Bits 0-2 used for LMB, RMB, MMB */
   uint8_t click;
   uint8_t hold;
} input_overlay_mouse_state_t;

/* Non-hitbox input state for pointer, mouse, and lightgun */
typedef struct input_overlay_pointer_state
{
   /* Input pointers that missed every hitbox: VIDEO_POS_PACK */
   uint32_t ptr[OVERLAY_MAX_TOUCH];
   unsigned count;

   /* Main pointer, full screen: VIDEO_POS_PACK */
   uint32_t screen_pos;

   struct input_overlay_lightgun_state
   {
      /* Input ID based on pointer count */
      unsigned multitouch_id;
   } lightgun;

   input_overlay_mouse_state_t mouse;

   /* Mask of requested devices
    * to avoid unnecessary polling */
   uint8_t device_mask;
} input_overlay_pointer_state_t;

#define INPUT_OVERLAY_ST(ol) (&(ol)->overlay_states[(ol)->state_cur])

/* Modifier bits follow the six consecutive libretro keys RSHIFT..LALT. */
struct overlay_key_chord
{
   uint8_t down, unused, pending, applied;
};

struct input_overlay
{
   struct overlay *overlays;
   const struct overlay *active;
   char *path;
   struct config_file *editable_conf;
   void *iface_data;
   const video_overlay_interface_t *iface;
   /* This poll's state and the last one's, flipped each poll, so the
    * last is kept without a copy: INPUT_OVERLAY_ST() is this poll's */
   input_overlay_state_t overlay_states[2];
   unsigned state_cur;
   input_overlay_pointer_state_t pointer_state;
   struct texture_image **images;
   /* One block: the pack's texture handle per unique image (the first
    * num_images entries), then each page's handle list in page order,
    * which overlay::textures point into. Built by the enable on a
    * driver with load_textures, unloaded and freed by the disable. */
   uintptr_t *page_textures;
   /* An animated image's file bytes and its APNG stream, one entry per
    * unique image, NULL for the still ones and for a two-frame pair
    * once it is composed. The bytes are kept because the stream decodes
    * from them frame by frame; a still image's bytes and pixels both go
    * once its texture exists. */
   /* Base of the shared allocation for all anim_* arrays. */
   void **anim_data;
   void **anim_stream;
   /* A looping image's playback (gfx_surface_player_t*) into its
    * surface, made on its first tick once the pack is uploaded. */
   void **anim_player;
   /* Set while a looping image's slot holds a frame the driver dropped:
    * it is sent again before the stream moves on. */
   uint8_t *anim_resend;
   /* A gfx_surface per unique image, holding that texture: the same
    * ownership the animated previews use, so an overlay asset and a
    * preview frame reach the GPU through one path. num_images of
    * them, NULL until the pack is uploaded. */
   void **surfaces;

   /* Two-frame APNGs are treated as a pressed/unpressed pair rather
    * than a looping animation. One entry per unique image, allocated
    * with anim_stream. INPUT_OVERLAY_2FRAME_PAIR: a press uploads the
    * frame from anim_2frame_pix where it lies. _ATLAS once both frames
    * are one texture, stacked: a press is then the texture rectangle
    * moved, nothing uploaded. */
   uint8_t *anim_2frame;
   uint8_t *anim_2frame_pressed;
   uint8_t *anim_2frame_cur;
   /* Both frames of each two-frame APNG, composed once at load and
    * stacked as one image (INPUT_OVERLAY_2FRAME_ROWS rows of width):
    * the first frame, its last row again, the second frame's first
    * row, then the second frame - the repeated rows keep one frame's
    * edge from filtering into the other's. NULL for every other image,
    * for an atlas once its texture is in, and for a pair whose upload
    * its surface adopted at a release. */
   uint32_t **anim_2frame_pix;

   /* The alpha last handed to the driver for each image of the active
    * page, and the pass's scratch, alpha_cap entries each in one block
    * (alpha_cap = the most images any page has). An image whose alpha
    * has not changed is not set again. A page load forgets them all:
    * the driver resets its own. NULL when the block could not be had;
    * every alpha is then set every pass. */
   float *alpha_sent;
   float *alpha_want;
   size_t alpha_cap;

   size_t num_images;
   size_t index;
   size_t size;

   /* Freed while a page of its was still queued for the driver: the
    * next pack waiting for none to be (input_overlay_reap). */
   struct input_overlay *parked_next;

   unsigned next_index;

   uint16_t flags;
   bool builtin_keyboard;
   bool one_handed;
   uint8_t keyboard_theme;
   uint8_t button_style;
   uint8_t keyboard_locks;
   unsigned edit_repeat_key;
   int64_t edit_repeat_due;
   struct overlay_key_chord chord;
};

/* Arm only on a fresh, single-key press. A stalled frame may produce
 * one edit, never a burst of missed repeats. */
static INLINE unsigned input_overlay_edit_repeat(struct input_overlay *ol,
      const input_overlay_state_t *now, const input_overlay_state_t *prev,
      bool focus, int64_t usec)
{
   unsigned i, key = 0;
   if (now->touch_count == 1)
   {
      if (OVERLAY_GET_KEY(now, RETROK_BACKSPACE))
         key = RETROK_BACKSPACE;
      else if (focus && OVERLAY_GET_KEY(now, RETROK_LEFT))
         key = RETROK_LEFT;
      else if (focus && OVERLAY_GET_KEY(now, RETROK_RIGHT))
         key = RETROK_RIGHT;
   }
   /* A latched one-handed modifier can accompany a single touch. */
   if (key)
      for (i = 0; i < sizeof(now->keys) / sizeof(now->keys[0]); i++)
         if (now->keys[i] != (i == key / 32 ? 1u << (key % 32) : 0))
         {
            key = 0;
            break;
         }

   if (key && !OVERLAY_GET_KEY(prev, key))
   {
      ol->edit_repeat_key = key;
      ol->edit_repeat_due = usec + 400000;
   }
   else if (key != ol->edit_repeat_key)
      ol->edit_repeat_key = 0;
   else if (key && usec >= ol->edit_repeat_due)
   {
      ol->edit_repeat_due = usec + 60000;
      return key;
   }
   return 0;
}

static INLINE unsigned input_overlay_lock_bit(unsigned key)
{
   switch (key)
   {
      case RETROK_CAPSLOCK:
         return RETROKMOD_CAPSLOCK;
      case RETROK_NUMLOCK:
         return RETROKMOD_NUMLOCK;
      case RETROK_SCROLLOCK:
         return RETROKMOD_SCROLLOCK;
   }
   return 0;
}

/* Lock only on the down edge. Leave the key bits untouched so the
 * core still receives an ordinary press and release for each lock. */
static INLINE void input_overlay_update_locks(struct input_overlay *ol,
      const input_overlay_state_t *state, const input_overlay_state_t *prev)
{
   static const unsigned locks[] = { RETROK_CAPSLOCK, RETROK_NUMLOCK, RETROK_SCROLLOCK };
   unsigned i;
   for (i = 0; i < sizeof(locks) / sizeof(*locks); i++)
   {
      unsigned key = locks[i];
      if (OVERLAY_GET_KEY(state, key) && !OVERLAY_GET_KEY(prev, key))
         ol->keyboard_locks ^= input_overlay_lock_bit(key);
   }
}

static INLINE unsigned input_overlay_modifier_bit(unsigned key)
{
   return key >= RETROK_RSHIFT && key <= RETROK_LALT
         ? 1u << (key - RETROK_RSHIFT) : 0;
}

/* Tap to arm, tap again to cancel. Pending modifiers are purely visual:
 * the core sees them only alongside the next key. A modifier held during
 * a chord must not arm itself on release. */
static INLINE void input_overlay_one_handed(struct overlay_key_chord *chord,
      input_overlay_state_t *state, const input_overlay_state_t *prev)
{
   const unsigned word = RETROK_RSHIFT / 32;
   const unsigned shift = RETROK_RSHIFT % 32;
   const uint32_t mask = ((1u << (RETROK_LALT - RETROK_RSHIFT + 1)) - 1) << shift;
   unsigned down = (state->keys[word] & mask) >> shift;
   unsigned i;
   bool typing = false, continuing = false;
   state->keys[word] &= ~mask;
   for (i = 0; i < sizeof(state->keys) / sizeof(*state->keys); i++)
   {
      if (state->keys[i])
         typing = true;
      if (state->keys[i] & prev->keys[i])
         continuing = true;
   }
   chord->pending ^= chord->unused & ~down;
   chord->unused = typing ? 0 : (chord->unused | (down & ~chord->down)) & down;
   chord->down = down;
   if (!continuing)
      chord->applied = 0;
   if (typing)
   {
      chord->applied |= chord->pending;
      chord->pending = 0;
   }
   /* A real chord keeps its modifier down between letters until lift. */
   state->keys[word] |= (uint32_t)(chord->applied | (down & ~chord->unused)) << shift;
}

static INLINE void input_overlay_key_legend(struct input_overlay *ol,
      const struct overlay_desc *desc, struct overlay_v2_motion *m,
      bool shift, bool force)
{
   bool upper = shift;
   float v;
   if (!m->paired_legend || !ol->iface->tex_geom)
      return;
   if (desc->retro_key_idx >= RETROK_a && desc->retro_key_idx <= RETROK_z
         && (ol->keyboard_locks & RETROKMOD_CAPSLOCK))
      upper = !upper;
   if (!force && upper == m->upper_legend)
      return;
   v = upper ? 0.5f : 0.0f;
   ol->iface->tex_geom(ol->iface_data, desc->image_index, 0, v, 1, 0.5f);
   if (m->preview_index)
      ol->iface->tex_geom(ol->iface_data, m->preview_index, 0, v, 1, 0.5f);
   m->upper_legend = upper;
}

static INLINE bool input_overlay_shift_active(const struct input_overlay *ol,
      const input_overlay_state_t *state)
{
   unsigned shifts = input_overlay_modifier_bit(RETROK_LSHIFT)
         | input_overlay_modifier_bit(RETROK_RSHIFT);
   return OVERLAY_GET_KEY(state, RETROK_LSHIFT)
         || OVERLAY_GET_KEY(state, RETROK_RSHIFT)
         || ((ol->chord.pending | ol->chord.down) & shifts);
}

/* The extra bit for a physical or synthesized key is only a highlight.
 * One-handed modifiers should click on contact, before a chord is sent. */
static INLINE bool input_overlay_key_contact(uint32_t mask)
{
   return (mask & ((1u << OVERLAY_MAX_TOUCH) - 1)) != 0;
}

static INLINE bool input_overlay_key_click(const struct input_overlay *ol,
      const struct overlay_desc *desc)
{
   return !(ol->flags & INPUT_OVERLAY_BLOCKED)
         && input_overlay_key_contact(desc->touch_mask)
         && !input_overlay_key_contact(desc->old_touch_mask);
}

static INLINE bool input_overlay_keyboard_command_click(
      const input_overlay_state_t *now, const input_overlay_state_t *prev)
{
   return (BIT256_GET(now->buttons, RARCH_OVERLAY_NEXT)
         && !BIT256_GET(prev->buttons, RARCH_OVERLAY_NEXT))
      || (BIT256_GET(now->buttons, RARCH_OSK)
         && !BIT256_GET(prev->buttons, RARCH_OSK));
}

/* Keep the preview independent of the key's release animation. Never
 * move a hitbox or cover the touched key if there is no space above. */
static INLINE void input_overlay_key_preview(struct input_overlay *ol,
      const struct overlay_desc *desc, struct overlay_v2_motion *m, bool show)
{
   float w = desc->mod_w * 1.45f;
   float h = desc->mod_h * 1.45f;
   float y = desc->mod_y - h - desc->mod_h * 0.12f;
   float x = desc->mod_x + (desc->mod_w - w) * 0.5f;
   bool visible = show && input_overlay_key_contact(desc->touch_mask)
         && !(ol->flags & INPUT_OVERLAY_BLOCKED)
         && y >= 0 && w <= 1.0f && y + h <= 1.0f;
   if (visible == m->preview_visible || !ol->iface->vertex_geom)
      return;
   if (x < 0)
      x = 0;
   else if (x + w > 1.0f)
      x = 1.0f - w;
   ol->iface->vertex_geom(ol->iface_data, m->preview_index,
         visible ? x : 0, visible ? y : 0, visible ? w : 0, visible ? h : 0);
   m->preview_visible = visible;
}

static INLINE void input_overlay_key_feedback(struct input_overlay *ol,
      struct overlay_desc *desc, struct overlay_v2_motion *m,
      int64_t now, bool show)
{
   bool armed = ol->one_handed && desc->type == OVERLAY_TYPE_KEYBOARD
         && ((ol->chord.pending | ol->chord.applied) & input_overlay_modifier_bit(desc->retro_key_idx));
   bool locked = ol->keyboard_locks && desc->type == OVERLAY_TYPE_KEYBOARD
         && (ol->keyboard_locks & input_overlay_lock_bit(desc->retro_key_idx));
   uint8_t level = overlay_key_level(m, now, show && (locked || armed || desc->touch_mask)
         && !(ol->flags & INPUT_OVERLAY_BLOCKED));
   if (m->preview_index)
      input_overlay_key_preview(ol, desc, m, show);
   if (level == desc->sent_level || !(desc->flags & OVERLAY_DESC_HAS_IMAGE))
      return;
   if (ol->iface->set_tint)
      ol->iface->set_tint(ol->iface_data, desc->image_index, overlay_key_tint(level));
   if (m->duration_ms && ol->iface->vertex_geom)
   {
      /* Sink the top edge into the skirt. The hitbox stays put. */
      float drop = desc->mod_h * (0.10f / 255.0f) * level;
      ol->iface->vertex_geom(ol->iface_data, desc->image_index,
            desc->mod_x, desc->mod_y + drop, desc->mod_w, desc->mod_h - drop);
   }
   desc->sent_level = level;
}

/* Holds general layout information for an
 * overlay (overall scaling + positional
 * offset factors) */
typedef struct
{
   float scale_landscape;
   float aspect_adjust_landscape;
   float x_separation_landscape;
   float y_separation_landscape;
   float x_offset_landscape;
   float y_offset_landscape;
   float scale_portrait;
   float aspect_adjust_portrait;
   float x_separation_portrait;
   float y_separation_portrait;
   float x_offset_portrait;
   float y_offset_portrait;
   float touch_scale;
   bool auto_scale;
} overlay_layout_desc_t;

/* Holds derived overlay layout information
 * for a specific display orientation */
typedef struct
{
   float x_scale;
   float y_scale;
   float x_separation;
   float y_separation;
   float x_offset;
   float y_offset;
} overlay_layout_t;

typedef struct overlay_desc overlay_desc_t;

typedef struct input_overlay input_overlay_t;

/* The file bytes of one animated overlay image, handed from the
 * loader to the pack, which frees them with the image. */
typedef struct
{
   void  *data;
   size_t len;
} overlay_anim_src_t;

struct overlay_loaded_image
{
   struct texture_image *image;
   overlay_anim_src_t anim;
};

typedef struct
{
   char *overlay_path;
   struct config_file *editable_conf;
   struct overlay *overlays;
   struct overlay *active;
   /* One row per unique image. Animation bytes transfer with the texture. */
   struct overlay_loaded_image *image_list;
   size_t image_count;
   size_t size;
   uint16_t overlay_types;
   uint8_t button_style;
   uint8_t flags;
} overlay_task_data_t;

void input_overlay_free_overlay(struct overlay *overlay);

/* The overlay LED driver's entry points: whether it is the LED
 * driver, and a core's LED going on or off. */
void input_overlay_leds_enable(bool enable);
void input_overlay_set_led(int led, bool lit);

/* Whether the LED driver hides image @image of the active page: the
 * image of a desc naming an unlit LED (_led) when the pack names its
 * LED images, else the image of a "nul" desc an unlit LED's @led_map
 * entry points at - a button that does something is never an LED.
 * @led_map is NULL when the overlay LED driver is not in use, and
 * nothing is hidden. Bit n of @lit is LED n + 1. */
bool input_overlay_image_hidden(const input_overlay_t *ol,
      unsigned image, uint32_t lit, const unsigned *led_map);

/* Sets alpha 0 on every image of the active page that
 * input_overlay_image_hidden() would hide. */
void input_overlay_hide_leds(input_overlay_t *ol,
      uint32_t lit, const unsigned *led_map);

/* Every image of the active page to its alpha: @mod, 0 for one the LED
 * driver hides, and with @show_input a pressed desc's
 * alpha_mod * @opacity. Only an image whose alpha differs from the
 * last one handed to the driver is set. */
void input_overlay_alpha_pass(input_overlay_t *ol, float mod,
      bool show_input, float opacity,
      uint32_t lit, const unsigned *led_map);

/* The driver was handed a page: nothing it holds is known any more. */
void input_overlay_alpha_forget(input_overlay_t *ol);

/* Attempts to automatically rotate the specified overlay.
 * Depends upon proper naming conventions in overlay
 * config file. */
void input_overlay_auto_rotate_(
      unsigned output_dims,
      bool input_overlay_enable,
      input_overlay_t *ol);

/* Advance the pack's animated images to the frame due at @now, one
 * per poll on the main thread; a pack with none is untouched. The
 * frames update their textures in place, so the pages' handles stand
 * and nothing is uploaded. */
void input_overlay_animate(input_overlay_t *ol, retro_time_t now);

/* Uploaded images retain their dimensions after the pixels are released.
 * Descriptors cache this test in OVERLAY_DESC_HAS_IMAGE at load time. */
#define OVERLAY_HAS_IMAGE(img) ((img)->width != 0)

/* Unload the pack's textures (see video_overlay_interface::load_textures)
 * and forget the page lists. Safe to call with none uploaded. */
void input_overlay_release_textures(input_overlay_t *ol);

/* Upload every unique image of the pack and build each page's list of
 * handles. True when the pack has its textures, already or as of this
 * call; false when it cannot be uploaded this way, or when the uploads
 * are still with the video thread (input_overlay_promote_textures). */
bool input_overlay_upload_textures(input_overlay_t *ol);

/* Submit the frame in looping animated image @i's slot, or the one a
 * driver dropped there before. False when nothing was taken. */
bool input_overlay_anim_submit(input_overlay_t *ol, size_t i);

#define INPUT_OVERLAY_2FRAME_PAIR  1
#define INPUT_OVERLAY_2FRAME_ATLAS 2
/* The rows of a two-frame APNG's stacked frames, each @h rows tall. */
#define INPUT_OVERLAY_2FRAME_ROWS(h) (2 * (h) + 2)

/* Point the active page's entries of two-frame image @image - every
 * two-frame image when it is (size_t)-1 - at the frame each shows. */
void input_overlay_atlas_frames(input_overlay_t *ol, size_t image);

/* Stops every looping image's playback; the next tick starts each
 * again from where its stream stands. */
void input_overlay_anim_stop(input_overlay_t *ol);

/* Whether the pack can still be shown: it has its textures, or the
 * pixels to make them from. */
bool input_overlay_has_source(const input_overlay_t *ol);

/* Free the pixels surfaces adopted while a page was queued for the
 * driver, once none is: false while one still is. Main thread. */
bool input_overlay_retired_free(void);

/* Free what waited for the pages queued for the driver - surfaces'
 * pixels, packs freed meanwhile - once none is. Main thread. */
void input_overlay_reap(void);

/* What the driver holds after input_overlay_load_page(). */
enum input_overlay_page
{
   /* Nothing of this page: the pack had nothing to show it from, or
    * the driver could not load it. Whatever the driver held before -
    * no page, or an older one with fewer images - is what the per-image
    * setters (set_alpha, vertex_geom, tex_geom) would now write to,
    * with this page's indices: the caller leaves them alone. */
   INPUT_OVERLAY_PAGE_NONE = 0,
   INPUT_OVERLAY_PAGE_PIXELS,    /* through load()          */
   INPUT_OVERLAY_PAGE_TEXTURES   /* through load_textures() */
};

/* Hand the active page to the driver: as textures when the driver
 * takes them, as pixels through load() otherwise. */
enum input_overlay_page input_overlay_load_page(input_overlay_t *ol);

/* Under threaded video the pack's uploads finish after the page was
 * shown through load(). Once per poll: when the last handle is in,
 * the active page is handed to the driver again as textures and the
 * pixels go. True on the poll that happens, and the caller applies
 * the page's alpha and geometry again, as after any load; false, at
 * the cost of a few tests, on every other. */
bool input_overlay_promote_textures(input_overlay_t *ol);

/* Unload the textures of the active and the cached pack ahead of the
 * video driver's teardown; they are uploaded again at the next enable
 * on whatever driver comes up. */
void input_overlay_video_teardown(void);

void input_overlay_load_active(input_overlay_t *ol, float opacity);

/**
 * input_overlay_next_move_touch_masks
 * @ol : Overlay handle.
 * 
 * Finds similar descs in the next overlay (i.e. same location and type)
 * and moves touch masks from active overlay to next.
 */
void input_overlay_next_move_touch_masks(input_overlay_t *ol);

/**
 * input_overlay_set_scale_factor:
 * @ol                    : Overlay handle.
 * @layout_desc           : Scale + offset factors.
 * @output_dims           : Output size, packed with VIDEO_SCALE_PACK.
 *
 * Scales the overlay and applies any aspect ratio/
 * offset factors.
 **/
void input_overlay_set_scale_factor(
      input_overlay_t *ol, const overlay_layout_desc_t *layout_desc,
      unsigned output_dims);

/**
 * input_overlay_set_alpha_mod:
 * @ol                    : Overlay handle.
 * @mod                   : New modulating factor to apply.
 *
 * Sets a modulating factor for alpha channel. Default is 1.0.
 * The alpha factor is applied for all overlays.
 **/
void input_overlay_set_alpha_mod(input_overlay_t *ol, float mod);

/**
 * input_overlay_set_eightway_diagonal_sensitivity:
 *
 * Gets the slope limits defining each eightway type's diagonal zones.
 */
void input_overlay_set_eightway_diagonal_sensitivity(void);

RETRO_END_DECLS

#endif
