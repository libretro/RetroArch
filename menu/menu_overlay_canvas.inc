/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../configuration.h"
#include "../input/overlay_editor.h"
#include "../input/overlay_button_marks.h"

#define CANVAS_STYLE_MARKS (OVERLAY_BUTTONS_AUTO * ARRAY_SIZE(overlay_button_marks))
#include "../input/common/overlay_contact.h"
#include "../input/overlay_v2_art.h"
#include "../input/overlay_v2_motion.h"
#include <queues/retro_triple_buffer.h>
#include <array/rhmap.h>

enum overlay_canvas_shortcut
{
   CANVAS_COPY = 1 << 0,
   CANVAS_PASTE = 1 << 1,
   CANVAS_UNDO = 1 << 2,
   CANVAS_REDO = 1 << 3,
   CANVAS_TRACE = 1 << 4,
   CANVAS_ROTATE = 1 << 5,
   CANVAS_BACKGROUND = 1 << 6,
   CANVAS_COPY_STYLE = 1 << 7,
   CANVAS_PASTE_STYLE = 1 << 8
};

static const char *const canvas_shapes[] = {OVERLAY_EDITOR_SHAPES};
#define CANVAS_SHAPE_COUNT ARRAY_SIZE(canvas_shapes)
static const uint32_t canvas_palette[] = {OVERLAY_EDITOR_PALETTE};
/* Shapes use seven columns in landscape and four in portrait. Other galleries share a 3x3 grid. */
typedef char canvas_gallery_size_check[(CANVAS_SHAPE_COUNT == 28 &&
      OVERLAY_FINISH_COUNT == 9 && OVERLAY_GRADIENT_COUNT == 9 && ARRAY_SIZE(canvas_palette) == 9) ? 1 : -1];

struct canvas_sprite
{
   /* Resource owner is the first row referencing this artwork on this page. */
   unsigned owner;
   /* Snapshot input geometry once on entering Lab, including custom reach. */
   float lab_box[4];
   struct overlay_lab_binding lab_binding;
   bool lab_radial, lab_down;
   unsigned test_key, test_edit;
   /* The zeroed sprite array doubles as a chained artwork index during
    * preparation. Sizing starts only after the last lookup on this page. */
   union
   {
      struct { unsigned head, next; } lookup;
      struct { unsigned w, h; } size;
   } plan;
   /* Circular list of controls sharing the original artwork. */
   unsigned next_copy;
   struct canvas_preview *preview, *last_ready, *draft;
   struct canvas_preview *styled;
   unsigned style_mark;
   struct canvas_bank *pending_bank;
   struct texture_image *external;
   bool software_menu, restyled;
   struct overlay_v2_motion motion;
   gfx_surface_t *surface;
   struct texture_image raster;
};

#define CANVAS_GROUP_ART 32
#define CANVAS_GROUP_FULL ((1u << OVERLAY_EDITOR_GROUP_SLOTS) - 1)
enum canvas_grip { GRIP_NONE, GRIP_TURN, GRIP_SIZE, GRIP_X, GRIP_Y, GRIP_COUNT };
struct canvas_group_box
{
   float l, t, r, b;
   float first_x, first_y, last_x, last_y;
   unsigned mask;
   enum canvas_grip active;
};

/* Producer-only layer order. Folded groups retain the selected member. */
struct canvas_layer_index
{
   unsigned parent, count, folded, id, checked;
};

struct canvas_bank
{
   struct overlay_binding_edit *edits;
   unsigned char *binding_flags;
   struct canvas_layer_index *layer_index;
   struct overlay_arrange_preview *alignment;
   struct canvas_group_box group;
   struct canvas_preview *group_art[CANVAS_GROUP_ART];
   /* Producer-only references: the edit session and its published frames. */
   unsigned refs, count, prepared, geometry_revision;
   unsigned view_w, view_h, next_preview, button_style, preview_style;
   /* Translation changes frame bounds but leaves the raster budget valid. */
   bool planned;
   bool refresh;
   bool empty_box;
   unsigned marked_count;
   /* Recent restyled sprite indices plus one. No ownership of textures. */
   unsigned recent_styles[8], next_style;
   bool *marked, *modified;
   struct canvas_sprite *sprites;
   /* At most one button is tested at a time. */
   struct canvas_preview *rim, *cap;
   unsigned test_index; /* Selected index plus one, zero invalidates the pair. */
   bool software;
   unsigned layout_style, layout_ready;
   struct canvas_preview *marks[CANVAS_STYLE_MARKS];
   struct canvas_preview *tiles[CANVAS_SHAPE_COUNT];
   struct canvas_preview *finishes[OVERLAY_FINISH_COUNT];
   struct overlay_v2_style slots[3];
   bool draft;
   unsigned draft_next;
   uint32_t draft_value;
   enum msg_hash_enums draft_property;
};

struct canvas_control
{
   struct canvas_preview *preview;
   bool marked, hidden, repeat;
   unsigned char binding_flags;
   struct overlay_arrange_preview offset;
   float bounds[4]; /* Visual footprint. */
   float scale, opacity;
   uint32_t tint;
   uintptr_t texture;
   const struct texture_image *software;
};

/* Producer-only references keep rasters alive across published frames. */
struct canvas_preview
{
   unsigned refs, width, height;
   gfx_surface_t *surface;
   struct texture_image image;
};

static void overlay_canvas_preview_release(struct canvas_preview *p)
{
   if (p && !--p->refs)
   {
      gfx_surface_free(p->surface);
      image_texture_free(&p->image);
      free(p);
   }
}

#define CANVAS_PAGE_ROWS 5
#define CANVAS_TOOL_ROWS 24
enum canvas_group_menu
{
   CANVAS_GROUP_NONE = 0,
   CANVAS_GROUP_LIST,
   CANVAS_GROUP_ACTION,
   CANVAS_GROUP_CONFIRM
};

struct canvas_context
{
   enum msg_hash_enums tools[CANVAS_TOOL_ROWS];
   unsigned tool_count, binding_first;
   bool adding;
   unsigned travel, depth, threshold, digital, detents;
   float pedal_x, pedal_y, toggle_dx;
   bool toggle_on;
   enum msg_hash_enums quick_test;
   bool stick_test, stick_drag, stick_shaft, grip_pressed, paired;
   uint8_t gate_state;
   char grip_label[4];
   bool stick_right, pad_active;
   struct overlay_stick_return spring;
   struct overlay_stick_settings stick;
   float stick_saturation, stick_x, stick_y, stick_dx, stick_dy;
   float stick_origin_x, stick_origin_y;
   float stick_base_x, stick_base_y, stick_out_x, stick_out_y;
   unsigned stick_parent;
   bool latched, digital_pressed, testing_travel, hold_position, track_light;
   bool bindings, multi, style, decrement, gallery, colors, gradients, finishes;
   bool saving_style, browsing_styles;
   unsigned style_slot;
   uint8_t label_slot;
   unsigned tile;
   bool custom;
   unsigned channel;
   uint32_t color, original_color;
   bool hsv;
   float hue, saturation, brightness;
   char current_binding[48];
   bool can_fit, fit_portrait, can_pair;
   enum canvas_group_menu group_menu;
   unsigned group_slot, group_mask;
   bool builtin_groups;
   enum msg_hash_enums group_operation;
   bool page_cards;
   bool pages, new_page, confirm_page, can_link, linked, transfer;
   enum msg_hash_enums picker;
   unsigned destination;
   unsigned page_first, page_count, page_current;
   unsigned rotation_rows[CANVAS_PAGE_ROWS];
   bool can_rotate, clear_pair;
   float x, y;
   unsigned focus;
   uint32_t anchor;
   bool at_pointer, open, target, trace, shape, preview, confirm_discard, history, redo, discard;
#ifdef HAVE_RQR
   bool qr_options;
#endif
};

struct canvas_panel
{
   int x, y, w, row;
   bool group_grid;
   unsigned count;
};

#ifdef HAVE_RQR
#include "menu_qr.h"
enum canvas_qr_mode { CANVAS_QR_NONE, CANVAS_QR_SHARE, CANVAS_QR_IMPORT, CANVAS_QR_CONFIRM };
struct canvas_qr_view
{
   enum canvas_qr_mode mode;
   unsigned focus;
   unsigned first, total;
   bool page;
   char name[64];
   overlay_qr_binding_t rows[5];
};
#endif

/* Pan offsets are measured in visible viewport widths and heights. */
struct canvas_camera
{
   float scale, x, y;
};

#define CANVAS_LAYER_ROWS 6
struct canvas_layers
{
   bool open, left;
   unsigned first, action, row, total, target;
   unsigned ids[CANVAS_LAYER_ROWS], members[CANVAS_LAYER_ROWS];
   bool folded[CANVAS_LAYER_ROWS], tracking, dragging;
   int start_y;
   retro_time_t scroll_time;
   char names[CANVAS_LAYER_ROWS][96];
   bool locked[CANVAS_LAYER_ROWS];
   unsigned checks[CANVAS_LAYER_ROWS], selected_count;
   bool all_hidden, all_locked, naming_group;
   bool searching, isolate;
   unsigned filter;
   char query[96];
};

struct canvas_repeat
{
   struct overlay_repeat_offset offsets[OVERLAY_REPEAT_MAX];
   unsigned copies, mode, direction, gap, focus, members, columns;
   float left, right, top, bottom, aspect;
   unsigned sequence, saved_copies, saved_mode, saved_columns, saved_direction;
   bool fits, can_sequence;
   struct overlay_repeat_sequence custom;
   unsigned cell, slot;
   bool editing, confirm, occupied;
   bool picking, pick_tabs;
   bool direct, combine, footer, changed;
   unsigned batch_count, batch_pos, batch_done, batch_active;
   unsigned duplicates, unassigned, modified;
   unsigned batch_filter;
   bool issue_target, no_match, reviewing, testing;
   unsigned review_pos, review_tool, tested, testable;
   unsigned button_style;
   unsigned guide_next;
   char display_binding[96];
   unsigned live_count;
   struct overlay_binding_edit live[3];
   bool guided, mismatch, correcting;
   unsigned conflict_options, conflict_pos;
   char conflict_label[256];
   char batch_label[192];
   unsigned tool, selected_mask, held_mask;
   retro_time_t test_until, capture_until;
   unsigned capture_mask, capture_key;
   bool capture_ready, capture_invalid;
   unsigned seconds;
   char binding[96];
   unsigned pick_tab, pick_key;
};

struct canvas_gap
{
   float a, b, c, d, cross;
};

#define CANVAS_REVIEW_ROWS 6
struct canvas_review_row
{
   char name[96], before[96], after[96];
   unsigned flags;
};

struct canvas_frame
{
   struct canvas_review_row review[CANVAS_REVIEW_ROWS];
   struct canvas_gap gaps[2];
   struct canvas_repeat repeat;
   struct canvas_layers layers;
   struct canvas_camera camera;
   bool navigating, pinching, map_settings;
   unsigned style_focus, style_current, style_auto;
   enum msg_hash_enums style_scope;
   bool original_art;
   unsigned map_size, map_corner, map_focus;
   struct canvas_group_box group;
   struct canvas_context context, twin;
   unsigned twin_index;
#ifdef HAVE_RQR
   struct canvas_qr_view qr;
#endif
   struct canvas_bank *bank;
   struct canvas_control *controls;
   struct canvas_control comparison, rim, cap;
   struct canvas_control group_art[CANVAS_GROUP_ART];
   struct canvas_control marks[CANVAS_STYLE_MARKS];
   struct canvas_control tiles[CANVAS_SHAPE_COUNT];
   bool apply;
   unsigned capacity, count, selected, geometry_revision;
   float hitbox[4]; /* Only the selected control displays its input area. */
   float aspect;
   float box[4];
   bool pressed, light, game, marquee, multi, lab, trial, toolbar_labels;
   unsigned lab_stick, trial_page, trial_pages;
   bool paired_page;
   char test_binding[48];
   bool show_grid, snap_bar;
   unsigned align_tool;
   bool align_valid;
   unsigned snap_focus, snap_mode, grid_divisions, snap_radius;
   float guide_x, guide_y;
};

static struct
{
   struct canvas_context context, twin;
   unsigned twin_index;
#ifdef HAVE_RQR
   struct canvas_qr_view qr;
#endif
   bool lab, second_down, trial;
   unsigned lab_stick;
   unsigned orientation;
   bool paired_page;
   uint32_t second_pos;
   float last_grip_x[2], last_grip_y[2];
   struct canvas_preview *comparison;
   char *candidate;
#ifdef HAVE_RQR
   struct editor_clip_control *pending_qr;
#endif
   bool apply;
   retro_time_t tap_time;
   unsigned tap_index, snap, snap_focus;
   struct canvas_layers layers;
   bool snap_bar;
   unsigned align_tool;
   bool align_valid, align_drag;
   struct canvas_camera camera;
   bool navigating, panning, map_drag, pinching;
   unsigned pinch_dims;
   float pinch_distance, pinch_scale, pinch_x, pinch_y;
   int pan_x, pan_y;
   bool map_settings, pan_tap;
   enum msg_hash_enums style_scope;
   unsigned style_focus; /* One-based, zero closes the selector. */
   unsigned map_focus;
   retro_time_t pan_start, pan_last;
   int pan_start_x, pan_start_y, pan_last_x, pan_last_y;
   /* Own the style across page switches and edits of the source button. */
   struct overlay_v2_style copied_style;
   uint32_t tap_pos;
   float guide_x, guide_y;
   retro_time_t touch_start;
   uint32_t touch_pos;
   bool touching, right_held, gesture, choosing, renaming, renaming_group;
   unsigned press_dims;
   bool marquee;
   enum canvas_grip grip;
   int grip_x, grip_y, grip_step;
   float grip_width, grip_height, grip_scale;
   float box[4];
   unsigned *selection;
   struct canvas_bank *bank;
   uint32_t last_pos;
   float origin_x, origin_y;
   float cx, cy, w, h;
   float snap_x, snap_y;
   struct canvas_gap gaps[2];
   bool snap_selection;
   struct canvas_repeat repeat, repeat_backup;
   bool pressed, dragging, resizing, test_press, tap_parent, light, game, game_available, delete_held;
} overlay_canvas;

bool menu_overlay_canvas_key(bool down, unsigned code, bool command, bool shift)
{
   struct menu_state *menu = menu_state_get_ptr();
   unsigned bit;
   if (overlay_canvas.repeat.capture_until && down)
      return true;
   switch (code)
   {
      case RETROK_c: bit = CANVAS_COPY; break;
      case RETROK_v: bit = CANVAS_PASTE; break;
#ifdef HAVE_RPNG
      case RETROK_z: bit = CANVAS_UNDO; break;
      case RETROK_y: bit = CANVAS_REDO; break;
      case RETROK_t: bit = CANVAS_TRACE; break;
      case RETROK_r: bit = CANVAS_ROTATE; break;
      case RETROK_b: bit = CANVAS_BACKGROUND; break;
#endif
      default: return false;
   }
   if (!down)
   {
      menu->overlay_clip_held &= ~bit;
      return false;
   }
   if ((shift && bit != CANVAS_COPY && bit != CANVAS_PASTE) ||
         !command || !overlay_canvas.selection || overlay_canvas.renaming)
      return false;
   /* Track physical C/V independently of Shift release and auto-repeat. */
   if (!(menu->overlay_clip_held & bit))
      menu->overlay_clip_keys |= shift
            ? (bit == CANVAS_COPY ? CANVAS_COPY_STYLE : CANVAS_PASTE_STYLE) : bit;
   menu->overlay_clip_held |= bit;
   return true;
}

static struct canvas_frame canvas_frames[3];
static retro_triple_buffer_t canvas_exchange;

/* The producer formats labels only when the panel changes. Each frame
 * borrows one immutable set by index. With one more set than frames,
 * there is always a free slot, even while the consumer holds a frame. */
struct canvas_page_card
{
   float aspect;
   unsigned count;
   float bounds[64][4];
};

struct canvas_labels
{
   struct canvas_page_card cards[2];
   struct overlay_group_preview groups[OVERLAY_EDITOR_GROUP_SLOTS];
   uint8_t art_index[OVERLAY_EDITOR_GROUP_SLOTS][32];
   char rows[CANVAS_TOOL_ROWS - 1][80];
};
static struct canvas_labels canvas_labels_pool[ARRAY_SIZE(canvas_frames) + 1];

static struct canvas_labels *overlay_canvas_begin_labels(struct canvas_context *ctx)
{
   unsigned i, used = 0;
   for (i = 0; i < ARRAY_SIZE(canvas_frames); i++)
      used |= 1u << canvas_frames[i].context.label_slot;
   for (i = 0; used & (1u << i); i++) {}
   ctx->label_slot = (uint8_t)i;
   return &canvas_labels_pool[i];
}

/* Bit 0 allows a draw. Bit 1 lends the published frames to the single
 * display consumer until it returns, including during a close. */
static retro_atomic_int_t canvas_visible;
static bool canvas_initialized;

bool menu_overlay_canvas_visible(void)
{
   return (retro_atomic_load_acquire_int(&canvas_visible) & 1) != 0;
}

static void overlay_canvas_clear_drafts(struct canvas_bank *bank)
{
   unsigned i;
   if (!bank->draft)
      return;
   for (i = 0; i < bank->count; i++)
   {
      overlay_canvas_preview_release(bank->sprites[i].draft);
      bank->sprites[i].draft = NULL;
   }
   bank->draft = false;
   bank->refresh = true;
}

static void overlay_canvas_release(struct canvas_bank *bank)
{
   unsigned i;
   if (!bank || --bank->refs)
      return;
   for (i = 0; i < bank->prepared; i++)
   {
      struct texture_image *external = bank->sprites[i].external;
      overlay_canvas_preview_release(bank->sprites[i].styled);
      overlay_canvas_preview_release(bank->sprites[i].preview);
      overlay_canvas_preview_release(bank->sprites[i].last_ready);
      gfx_surface_free(bank->sprites[i].surface);
      image_texture_free(&bank->sprites[i].raster);
      if (external)
      {
         image_texture_free(external);
         free(external);
      }
   }
   for (i = 0; i < CANVAS_SHAPE_COUNT; i++)
      overlay_canvas_preview_release(bank->tiles[i]);
   for (i = 0; i < CANVAS_STYLE_MARKS; i++)
      overlay_canvas_preview_release(bank->marks[i]);
   for (i = 0; i < OVERLAY_FINISH_COUNT; i++)
      overlay_canvas_preview_release(bank->finishes[i]);
   overlay_canvas_clear_drafts(bank);
   for (i = 0; i < CANVAS_GROUP_ART; i++)
      overlay_canvas_preview_release(bank->group_art[i]);
   overlay_canvas_preview_release(bank->rim);
   overlay_canvas_preview_release(bank->cap);
   free(bank->alignment);
   free(bank->binding_flags);
   free(bank->edits);
   free(bank->layer_index);
   free(bank->marked);
   free(bank->sprites);
   free(bank);
}

static void overlay_canvas_stop_drag(void)
{
   if (overlay_canvas.gesture)
      overlay_editor_end_gesture();
   overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
   overlay_canvas.snap_selection = false;
   memset(overlay_canvas.gaps, 0, sizeof(overlay_canvas.gaps));
   overlay_canvas.grip = GRIP_NONE;
   overlay_canvas.gesture = false;
   overlay_canvas.dragging = false;
   overlay_canvas.touching = false;
}

static void overlay_canvas_end_comparison(void)
{
   overlay_canvas_preview_release(overlay_canvas.comparison);
   overlay_canvas.comparison = NULL;
   free(overlay_canvas.candidate);
   overlay_canvas.candidate = NULL;
   overlay_canvas.choosing = false;
}

#ifdef HAVE_RQR
static void overlay_canvas_qr_end(void)
{
   if (overlay_canvas.qr.mode == CANVAS_QR_SHARE ||
         overlay_canvas.qr.mode == CANVAS_QR_IMPORT)
      menu_qr_close();
   overlay_editor_qr_free(overlay_canvas.pending_qr);
   overlay_canvas.pending_qr = NULL;
   memset(&overlay_canvas.qr, 0, sizeof(overlay_canvas.qr));
   overlay_canvas.choosing = false;
}
#endif

static void overlay_canvas_capture_end(struct canvas_repeat *r)
{
   if (r->capture_until)
   {
      r->capture_until = 0;
      input_driver_set_keyboard_mapping_blocked(false);
   }
}

static void overlay_canvas_close(void)
{
   if (overlay_canvas.selection)
      input_overlay_editor_suspend(false);
   retro_atomic_fetch_and_int(&canvas_visible, ~1);
   overlay_canvas_stop_drag();
   overlay_canvas_capture_end(&overlay_canvas.repeat);
   overlay_canvas.style_focus = 0;
   overlay_canvas.repeat.testing = false;
   overlay_canvas.repeat.batch_count = 0;
   overlay_canvas.repeat.direct = false;
   overlay_canvas.repeat.copies = 0;
   overlay_canvas.align_tool = 0;
   overlay_canvas.align_drag = false;
   overlay_canvas.layers.open = false;
   overlay_canvas.snap_bar = false;
   overlay_canvas.navigating = overlay_canvas.panning = false;
   overlay_canvas.map_drag = overlay_canvas.pinching = false;
   overlay_canvas.map_settings = overlay_canvas.pan_tap = false;
   overlay_canvas.pan_last = 0;
   overlay_canvas.tap_time = 0;
   overlay_canvas.context.open = false;
   overlay_canvas.renaming = overlay_canvas.renaming_group = false;
#ifdef HAVE_RQR
   overlay_canvas_qr_end();
#endif
   overlay_canvas_end_comparison();
   overlay_canvas.marquee = false;
   if (overlay_canvas.lab)
   {
      memset(&overlay_canvas.context, 0, sizeof(overlay_canvas.context));
      memset(&overlay_canvas.twin, 0, sizeof(overlay_canvas.twin));
      overlay_canvas.trial = false;
   }
   overlay_canvas.lab = false;
   overlay_canvas.selection = NULL;
   overlay_canvas_release(overlay_canvas.bank);
   overlay_canvas.bank = NULL;
}

static void overlay_canvas_retire(void)
{
   unsigned i;
   if (!canvas_initialized || retro_atomic_load_acquire_int(&canvas_visible))
      return;
   for (i = 0; i < ARRAY_SIZE(canvas_frames); i++)
   {
      unsigned j;
      for (j = 0; j < canvas_frames[i].count; j++)
         overlay_canvas_preview_release(canvas_frames[i].controls[j].preview);
      for (j = 0; j < CANVAS_GROUP_ART; j++)
         overlay_canvas_preview_release(canvas_frames[i].group_art[j].preview);
      overlay_canvas_preview_release(canvas_frames[i].comparison.preview);
      overlay_canvas_preview_release(canvas_frames[i].rim.preview);
      overlay_canvas_preview_release(canvas_frames[i].cap.preview);
      overlay_canvas_release(canvas_frames[i].bank);
      free(canvas_frames[i].controls);
   }
   memset(canvas_frames, 0, sizeof(canvas_frames));
   canvas_initialized = false;
}

static void overlay_canvas_free(void)
{
   overlay_canvas_close();
   overlay_canvas_retire();
}

static void overlay_canvas_publish_preview(struct canvas_control *c,
      struct canvas_preview *p, struct canvas_bank *bank)
{
   if (c->preview != p)
   {
      overlay_canvas_preview_release(c->preview);
      c->preview = p;
      if (p)
         p->refs++;
   }
   if (!p)
      return;
   if (p->image.pixels)
      c->software = &p->image;
   if (GFX_SURFACE_HANDLE(p->surface))
      c->texture = GFX_SURFACE_HANDLE(p->surface);
   if (p->surface && p->surface->inflight)
      bank->refresh = true;
}

/* Retain the last drawable raster across asynchronous resizes. The
 * native texture can still contain the shape from before a style edit.
 * Transfer the sprite reference, leaving published frames untouched. */
static void overlay_canvas_invalidate_preview(struct canvas_sprite *sprite)
{
   struct canvas_preview *p = sprite->preview;
   if (p && (p->image.pixels || GFX_SURFACE_HANDLE(p->surface)))
   {
      overlay_canvas_preview_release(sprite->last_ready);
      sprite->last_ready = p;
   }
   else
      overlay_canvas_preview_release(p);
   sprite->preview = NULL;
}

static void overlay_canvas_test_layers(struct canvas_bank *bank,
      struct canvas_frame *frame);

static bool overlay_canvas_twin_active(void)
{
   return overlay_canvas.bank && (overlay_canvas.context.open || overlay_canvas.lab) &&
         overlay_canvas.context.stick_test && overlay_canvas.twin.stick_test;
}

static bool overlay_canvas_camera_enabled(void)
{
   return overlay_canvas.selection && !overlay_canvas.lab && !overlay_canvas.trial &&
         !overlay_canvas.style_focus && !overlay_canvas.repeat.batch_count &&
         !overlay_canvas.repeat.direct && !overlay_canvas.repeat.copies && !overlay_canvas.align_tool && !overlay_canvas.layers.open && !overlay_canvas.snap_bar && !overlay_canvas.map_settings && !overlay_canvas.context.open &&
         !overlay_canvas.renaming && !overlay_canvas.comparison &&
#ifdef HAVE_RQR
         !overlay_canvas.qr.mode &&
#endif
         !overlay_canvas.choosing;
}

static bool overlay_canvas_two_touches(void)
{
   return overlay_canvas.lab || overlay_canvas.repeat.testing || overlay_canvas_twin_active() ||
         (overlay_canvas.repeat.direct && overlay_canvas.repeat.test_until) ||
         overlay_canvas_camera_enabled();
}

static void overlay_canvas_stick_art(struct canvas_context *ctx, unsigned index)
{
   const char *art = overlay_editor_art(index);
   ctx->spring.x = ctx->spring.y = 0;
   ctx->stick_right = overlay_editor_stick_right(index);
   ctx->pad_active = false;
   ctx->grip_pressed = false;
   ctx->grip_label[0] = 0;
   if (art && !strncmp(art, "@shape/stick-handle", 19))
   {
      char buf[16];
      snprintf(ctx->grip_label, sizeof(ctx->grip_label), "%.3s",
            overlay_editor_value(index, OVERLAY_EDIT_GRIP_BUTTON, buf, sizeof(buf)));
   }
   ctx->stick_shaft = art && (!strncmp(art, "@shape/stick-handle", 19) ||
         !strncmp(art, "@shape/stick-ball", 17));
}

/* Pair with the closest other handle, even after moving or copying a group. */
static void overlay_canvas_pair_grip(struct canvas_context *ctx, unsigned index)
{
   struct canvas_context *other = &overlay_canvas.twin;
   float best = 0;
   unsigned j;
   ctx->paired = false;
   memset(other, 0, sizeof(*other));
   if (!ctx->grip_label[0])
      return;
   for (j = 0; j < overlay_canvas.bank->count; j++)
   {
      float x, y, w, h, dist;
      if (j == index || strncmp(overlay_editor_art(j), "@shape/stick-handle", 19) ||
            !overlay_editor_can_adjust(j, OVERLAY_EDIT_STICK_DEADZONE) ||
            !overlay_editor_bounds(j, false, &x, &y, &w, &h))
         continue;
      dist = (x-ctx->x)*(x-ctx->x) + (y-ctx->y)*(y-ctx->y);
      if (!other->stick_test || dist < best)
      {
         other->stick_test = true;
         other->x = x;
         other->y = y;
         best = dist;
         overlay_canvas.twin_index = j;
      }
   }
   if (other->stick_test)
   {
      ctx->paired = true;
      j = overlay_canvas.twin_index;
      overlay_editor_stick(j, &other->stick, &other->stick_saturation);
      overlay_canvas_stick_art(other, j);
      other->stick_parent = overlay_editor_group_parent(j);
   }
}

static unsigned overlay_canvas_gallery_count(const struct canvas_context *ctx)
{
   return ctx->colors || ctx->gradients || ctx->finishes
         ? ARRAY_SIZE(canvas_palette) : CANVAS_SHAPE_COUNT;
}

static bool overlay_canvas_travel_panel(const struct canvas_context *ctx)
{
   return ctx->tool_count && (ctx->tools[0] == MSG_OVERLAY_EDIT_DEPTH ||
         ctx->tools[0] == MSG_OVERLAY_EDIT_TEST_TRAVEL);
}

static unsigned overlay_canvas_map_size(void)
{
   unsigned size = config_get_ptr()->uints.input_overlay_editor_map_size;
   return size == 0 || size == 15 || size == 30 ? size : 20;
}

static unsigned overlay_canvas_map_corner(void)
{
   unsigned corner = config_get_ptr()->uints.input_overlay_editor_map_corner;
   return corner < 4 ? corner : 0;
}

static unsigned overlay_canvas_divisions(void)
{
   unsigned n = config_get_ptr()->uints.input_overlay_editor_grid_divisions;
   return n == 10 || n == 40 ? n : 20;
}

static unsigned overlay_canvas_radius(void)
{
   unsigned n = config_get_ptr()->uints.input_overlay_editor_snap_radius;
   return n == 3 || n == 12 ? n : 6;
}

static float overlay_canvas_grid_point(float position)
{
   float n = (float)overlay_canvas_divisions();
   return roundf(position * n) / n;
}

static void overlay_canvas_review_snapshot(struct canvas_frame *frame);

/* The input poll already resolves the menu pad family. Keep keyboard
 * and touch navigation from changing the controller being illustrated. */
static unsigned overlay_canvas_auto_style(const struct menu_state *menu)
{
   if (menu->legend_pad >= MAX_USERS || menu->legend_profile != menu->legend_pad+1)
      return OVERLAY_BUTTONS_RETROPAD;
   switch (menu->legend_family)
   {
      case MENU_BUTTONS_XBOX:
         return OVERLAY_BUTTONS_XBOX;
      case MENU_BUTTONS_PLAYSTATION:
         return OVERLAY_BUTTONS_PLAYSTATION;
      case MENU_BUTTONS_NINTENDO:
         return OVERLAY_BUTTONS_NINTENDO;
      default:
         return OVERLAY_BUTTONS_RETROPAD;
   }
}

static unsigned overlay_canvas_configured_style(void)
{
   unsigned style = config_get_ptr()->uints.input_overlay_editor_button_style;
   return style < OVERLAY_BUTTONS_LAST ? style : OVERLAY_BUTTONS_RETROPAD;
}

static unsigned overlay_canvas_button_style(const struct menu_state *menu)
{
   unsigned page = overlay_editor_page_style();
   unsigned layout = page ? page : overlay_editor_layout_style();
   unsigned style = layout ? layout - 1 : overlay_canvas_configured_style();
   return style == OVERLAY_BUTTONS_AUTO ? overlay_canvas_auto_style(menu) : style;
}

static struct canvas_preview *overlay_canvas_make_preview(const char *art,
      unsigned w, unsigned h, bool software);

/* The published frame retains the bank. Borrow immutable marks just as
 * for the shape gallery, building the focused row first over several ticks. */
static void overlay_canvas_publish_marks(struct canvas_bank *bank,
      struct canvas_frame *frame)
{
   unsigned first = frame->style_focus - 1;
   unsigned i, budget = 4;
   if (first == OVERLAY_BUTTONS_AUTO)
      first = frame->style_auto;
   for (i = 0; i < CANVAS_STYLE_MARKS; i++)
   {
      unsigned n = (first * ARRAY_SIZE(overlay_button_marks) + i) % CANVAS_STYLE_MARKS;
      unsigned j = n % ARRAY_SIZE(overlay_button_marks);
      unsigned style = n / ARRAY_SIZE(overlay_button_marks);
      struct canvas_control *tile = &frame->marks[n];
      struct canvas_preview *p = bank->marks[n];
      if (!p && budget)
      {
         budget--;
         p = bank->marks[n] = overlay_canvas_make_preview(
               overlay_button_marks[j].ref[style], 96, 96, bank->software);
      }
      tile->opacity = 1.0f;
      tile->software = p && p->image.pixels ? &p->image : NULL;
      tile->texture = p ? GFX_SURFACE_HANDLE(p->surface) : 0;
      if ((!p && !budget) || (p && p->surface && p->surface->inflight))
         bank->refresh = true;
   }
}

/* Reuse the comparison marks for plain controls. Custom finishes need
 * their own raster. Frame references keep those alive across focus changes. */
static void overlay_canvas_style_layout(struct canvas_bank *bank,
      unsigned style, unsigned selected, unsigned inherited)
{
   unsigned i, budget = 3;
   /* Keep a preview of original artwork distinct from closing the picker. */
   unsigned key = overlay_canvas.style_focus
         ? 1 + style + inherited * (OVERLAY_BUTTONS_AUTO + 1) : 0;
   if (bank->layout_style != key)
   {
      for (i = 0; i < bank->layout_ready; i++)
      {
         overlay_canvas_preview_release(bank->sprites[i].styled);
         bank->sprites[i].styled = NULL;
         bank->sprites[i].style_mark = 0;
      }
      bank->layout_ready = 0;
      bank->layout_style = key;
   }
   if (!key)
      return;
   while (bank->layout_ready < bank->prepared && budget)
   {
      unsigned index = bank->layout_ready;
      const char *paint = overlay_button_paint(overlay_editor_art(index));
      unsigned effective = style;
      if (overlay_canvas.style_scope != MSG_OVERLAY_EDIT_CONTROL_STYLE || index != selected)
      {
         unsigned specific = overlay_editor_control_style(index);
         if (specific)
            effective = specific;
         else if (overlay_canvas.style_scope == MSG_OVERLAY_EDIT_CONTROL_STYLE)
            effective = inherited;
      }
      if (effective && paint)
      {
         char binding[96];
         overlay_editor_value(index, OVERLAY_EDIT_BINDING, binding, sizeof(binding));
         for (i = 0; i < ARRAY_SIZE(overlay_button_marks); i++)
         {
            struct canvas_preview *p;
            if (strcmp(binding, overlay_button_marks[i].binding))
               continue;
            if (!*paint)
            {
               bank->sprites[index].style_mark =
                     (effective - 1) * ARRAY_SIZE(overlay_button_marks) + i + 1;
               break;
            }
            else
            {
               char ref[256];
               int n = snprintf(ref, sizeof(ref), "%s%s",
                     overlay_button_marks[i].ref[effective - 1], paint);
               if (n <= 0 || (size_t)n >= sizeof(ref))
                  break;
               p = overlay_canvas_make_preview(ref, 128, 128, bank->software);
               budget--;
            }
            bank->sprites[index].styled = p;
            break;
         }
      }
      bank->layout_ready++;
   }
   if (bank->layout_ready < bank->prepared)
      bank->refresh = true;
}

static void overlay_canvas_publish(void)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_frame *frame = (struct canvas_frame*)
         retro_triple_buffer_back(&canvas_exchange);
   unsigned i;
   int64_t now;
   bool geometry_changed;
   unsigned selected;
   if (!bank->refresh)
      return;
   now = cpu_features_get_time_usec();
   bank->refresh = bank->prepared < bank->count;
   geometry_changed = frame->bank != bank ||
      frame->geometry_revision != bank->geometry_revision;
   if (bank->count > frame->capacity)
   {
      struct canvas_control *controls = (struct canvas_control*)realloc(
            frame->controls, bank->count * sizeof(*controls));
      if (!controls)
         return;
      frame->controls = controls;
      frame->capacity = bank->count;
   }
   /* Commit the bank identity only after its control storage is ready. */
   if (frame->bank != bank)
   {
      overlay_canvas_release(frame->bank);
      frame->bank = bank;
      bank->refs++;
   }
   for (i = bank->count; i < frame->count; i++)
      overlay_canvas_preview_release(frame->controls[i].preview);
   for (i = frame->count; i < bank->count; i++)
      frame->controls[i].preview = NULL;
   frame->geometry_revision = bank->geometry_revision;
   frame->aspect = overlay_editor_aspect();
   frame->context = overlay_canvas.context;
   if (frame->context.open && frame->context.adding &&
         frame->context.group_menu == CANVAS_GROUP_LIST)
      for (i = 0; i < CANVAS_GROUP_ART; i++)
      {
         struct canvas_control *art = &frame->group_art[i];
         art->opacity = 1;
         art->texture = 0;
         art->software = NULL;
         overlay_canvas_publish_preview(art, bank->group_art[i], bank);
      }
   frame->twin_index = bank->count;
   if (overlay_canvas_twin_active())
   {
      frame->twin_index = overlay_canvas.twin_index;
      frame->twin = overlay_canvas.twin;
   }
   /* The frame already retains the entire bank. Borrow the immutable
    * gallery images and snapshot only completed texture handles. */
   if (frame->context.open && frame->context.gallery && !frame->context.colors && !frame->context.gradients)
      for (i = 0; i < overlay_canvas_gallery_count(&frame->context); i++)
      {
         const struct canvas_preview *p = frame->context.finishes ? bank->finishes[i] : bank->tiles[i];
         struct canvas_control *tile = &frame->tiles[i];
         tile->opacity = 1.0f;
         tile->software = p && p->image.pixels ? &p->image : NULL;
         tile->texture = p ? GFX_SURFACE_HANDLE(p->surface) : 0;
         if (p && p->surface && p->surface->inflight)
            bank->refresh = true;
      }
#ifdef HAVE_RQR
   if (overlay_canvas.qr.mode == CANVAS_QR_CONFIRM)
      frame->qr = overlay_canvas.qr;
   else
   {
      frame->qr.mode = overlay_canvas.qr.mode;
      frame->qr.focus = overlay_canvas.qr.focus;
      frame->qr.page = overlay_canvas.qr.page;
   }
#endif
   frame->apply = overlay_canvas.apply;
   frame->comparison.texture = 0;
   frame->comparison.software = NULL;
   frame->comparison.opacity = 1.0f;
   overlay_canvas_publish_preview(&frame->comparison, overlay_canvas.comparison, bank);
   frame->paired_page = overlay_canvas.paired_page;
   frame->trial = overlay_canvas.trial;
   frame->lab_stick = overlay_canvas.lab_stick;
   if (frame->trial)
   {
      frame->trial_page = overlay_editor_page_index();
      frame->trial_pages = overlay_editor_page_count();
   }
   frame->lab = overlay_canvas.lab || overlay_canvas.repeat.testing;
   frame->light = overlay_canvas.light;
   frame->game = overlay_canvas.game && overlay_canvas.game_available && !frame->trial;
   frame->toolbar_labels = config_get_ptr()->bools.input_overlay_editor_labels;
   frame->count = bank->count;
   selected = (frame->lab || bank->empty_box) ? bank->count : *overlay_canvas.selection;
   if (overlay_canvas.test_press && selected < bank->count)
   {
      if (!frame->pressed || geometry_changed || frame->selected != selected)
      {
         frame->test_binding[0] = 0;
         overlay_editor_value(selected, OVERLAY_EDIT_BINDING,
               frame->test_binding, sizeof(frame->test_binding));
      }
   }
   else
      frame->test_binding[0] = 0;
   frame->pressed = overlay_canvas.test_press;
   if (selected < bank->count && (geometry_changed || frame->selected != selected))
   {
      float *v = frame->hitbox;
      if (!overlay_editor_hitbox(selected, v, v+1, v+2, v+3))
         memset(v, 0, sizeof(frame->hitbox));
   }
   frame->selected = selected;
   frame->multi = bank->marked_count > 1;
   frame->camera = overlay_canvas.camera;
   if (frame->lab || frame->trial || overlay_canvas.repeat.batch_count)
   {
      frame->camera.scale = 1;
      frame->camera.x = frame->camera.y = 0;
   }
   frame->style_focus = overlay_canvas.style_focus;
   if (frame->style_focus)
   {
      unsigned global = overlay_canvas_configured_style();
      unsigned layout = overlay_editor_layout_style();
      bool page = overlay_canvas.style_scope == MSG_OVERLAY_EDIT_PAGE_STYLE;
      bool control = overlay_canvas.style_scope == MSG_OVERLAY_EDIT_CONTROL_STYLE;
      bool local = control || page || overlay_canvas.style_scope == MSG_OVERLAY_EDIT_LAYOUT_STYLE;
      unsigned current = control ? overlay_editor_control_style(selected)
            : page ? overlay_editor_page_style() : layout;
      unsigned parent = control ? overlay_editor_page_style() : 0;
      unsigned inherited;
      if (!parent && (control || page))
         parent = layout;
      inherited = parent ? parent - 1 : global;
      frame->style_scope = overlay_canvas.style_scope;
      frame->style_current = local
            ? (current ? current - 1 : OVERLAY_BUTTONS_AUTO) : global;
      bank->preview_style = overlay_canvas_auto_style(menu_state_get_ptr());
      frame->style_auto = local && inherited != OVERLAY_BUTTONS_AUTO
            ? inherited : bank->preview_style;
      frame->original_art = local && !parent &&
            !config_get_ptr()->bools.input_overlay_use_editor_button_style;
      overlay_canvas_publish_marks(bank, frame);
      overlay_canvas_style_layout(bank, frame->style_focus == OVERLAY_BUTTONS_AUTO + 1
            ? (frame->original_art ? 0 : frame->style_auto + 1) : frame->style_focus,
            selected, frame->original_art ? 0 : frame->style_auto + 1);
   }
   else if (bank->layout_style)
      overlay_canvas_style_layout(bank, 0, 0, 0);
   frame->map_settings = overlay_canvas.map_settings;
   frame->map_size = overlay_canvas_map_size();
   frame->map_corner = overlay_canvas_map_corner();
   frame->map_focus = overlay_canvas.map_focus;
   frame->navigating = overlay_canvas.navigating;
   frame->pinching = overlay_canvas.pinching;
   frame->layers.open = overlay_canvas.layers.open;
   if (frame->layers.open)
      frame->layers = overlay_canvas.layers;
   frame->repeat.copies = 0;
   frame->repeat.direct = false;
   frame->repeat.batch_count = 0;
   if (overlay_canvas.repeat.copies || overlay_canvas.repeat.direct || overlay_canvas.repeat.batch_count)
      frame->repeat = overlay_canvas.repeat;
   bank->button_style = overlay_canvas_button_style(menu_state_get_ptr());
   frame->repeat.button_style = bank->button_style;
   if (frame->repeat.batch_count && frame->repeat.reviewing)
      overlay_canvas_review_snapshot(frame);
   frame->align_tool = overlay_canvas.align_tool;
   frame->align_valid = frame->align_tool && overlay_canvas.align_valid;
   frame->snap_bar = overlay_canvas.snap_bar;
   frame->snap_focus = overlay_canvas.snap_focus;
   frame->snap_mode = overlay_canvas.snap;
   frame->grid_divisions = overlay_canvas_divisions();
   frame->snap_radius = overlay_canvas_radius();
   frame->show_grid = overlay_canvas.snap == 2 && !frame->lab &&
         !frame->trial && !frame->context.open;
   memcpy(frame->gaps, overlay_canvas.gaps, sizeof(frame->gaps));
   frame->guide_x = overlay_canvas.guide_x * frame->camera.scale - frame->camera.x;
   frame->guide_y = overlay_canvas.guide_y * frame->camera.scale - frame->camera.y;
   frame->marquee = overlay_canvas.marquee;
   if (frame->marquee)
      for (i = 0; i < 4; i++)
      {
         float pos = overlay_canvas.box[i] * frame->camera.scale -
               (i % 2 ? frame->camera.y : frame->camera.x);
         frame->box[i] = MAX(0.0f, MIN(1.0f, pos));
      }
   for (i = 0; i < frame->count; i++)
   {
      struct canvas_control *c = &frame->controls[i];
      c->binding_flags = frame->repeat.batch_count ? bank->binding_flags[i] : 0;
      c->marked = !frame->lab && !frame->repeat.batch_count && bank->marked[i];
      c->repeat = frame->repeat.copies && bank->modified[i];
      if (frame->align_valid)
         c->offset = bank->alignment[i];
      c->scale = c->opacity = 1.0f;
      c->tint = 0;
      c->texture = 0;
      c->software = NULL;
      if (i < bank->prepared)
      {
         const struct canvas_sprite *sprite = &bank->sprites[bank->sprites[i].owner];
         struct overlay_v2_motion *motion = &bank->sprites[i].motion;
         if (frame->context.open && frame->context.toggle_on && i == frame->selected)
            c->scale = 1.0f - frame->context.depth * 0.01f;
         else if (frame->context.open && frame->context.tool_count &&
               overlay_canvas_travel_panel(&frame->context) && i == frame->selected)
            c->scale = 1.0f - frame->context.travel * frame->context.depth * 0.0001f;
         else if (!overlay_canvas.comparison && motion->duration_ms)
         {
            overlay_v2_motion_sample(motion, now, frame->lab
                  ? bank->sprites[i].lab_down : frame->pressed && i == frame->selected);
            if (motion->loop || (motion->pressed && motion->phase_us < motion->duration_ms * 1000)
                  || (!motion->pressed && motion->phase_us))
               bank->refresh = true;
            c->scale = motion->visual_scale;
            c->opacity = motion->visual_opacity;
            if (motion->rainbow)
               c->tint = overlay_v2_rainbow_rgb(motion->phase_us, motion->duration_ms);
         }
         if (sprite->surface && sprite->surface->inflight)
            bank->refresh = true;
         c->texture = GFX_SURFACE_HANDLE(sprite->surface);
         c->software = sprite->external ? sprite->external
               : sprite->raster.pixels ? &sprite->raster : NULL;
      }
      {
         struct canvas_sprite *sprite = &bank->sprites[i];
         struct canvas_preview *p = sprite->preview;
         if (sprite->last_ready)
         {
            if (p && (p->image.pixels || GFX_SURFACE_HANDLE(p->surface)))
            {
               overlay_canvas_preview_release(sprite->last_ready);
               sprite->last_ready = NULL;
            }
            else
            {
               if (p && p->surface && p->surface->inflight)
                  bank->refresh = true;
               p = sprite->last_ready;
            }
         }
         if (frame->context.open && sprite->draft)
         {
            if (sprite->draft->image.pixels || GFX_SURFACE_HANDLE(sprite->draft->surface))
               p = sprite->draft;
            else if (sprite->draft->surface && sprite->draft->surface->inflight)
               bank->refresh = true;
         }
         if (frame->style_focus && (sprite->styled || sprite->style_mark))
         {
            struct canvas_preview *styled = sprite->style_mark
                  ? bank->marks[sprite->style_mark - 1] : sprite->styled;
            if (styled && (styled->image.pixels || GFX_SURFACE_HANDLE(styled->surface)))
            {
               p = styled;
               c->texture = 0;
               c->software = NULL;
            }
            else if (styled && styled->surface && styled->surface->inflight)
               bank->refresh = true;
         }
         overlay_canvas_publish_preview(c, p, bank);
      }
      if (frame->lab && bank->sprites[i].lab_down)
      {
         /* Static artwork also needs a visible press indication. */
         if (!c->tint)
            c->tint = 0x48ffdf;
         if (!bank->sprites[i].motion.duration_ms)
            c->scale = 0.94f;
      }
      if (geometry_changed)
      {
         float *v = c->bounds;
         c->hidden = overlay_editor_hidden(i);
         if (!overlay_editor_bounds(i, true, v, v+1, v+2, v+3))
            memset(v, 0, sizeof(c->bounds));
         else
            v[0] += overlay_editor_switch_offset(i);
      }
   }
   /* Publish the same selection envelope used for pointer picking. */
   memset(&bank->group, 0, sizeof(bank->group));
   if (frame->multi && !frame->lab && !frame->trial && !frame->marquee &&
         !frame->context.open)
   {
      struct canvas_group_box *g = &bank->group;
      float cx = 0, cy = 0;
      for (i = 0; i < frame->count; i++)
      {
         const float *v = frame->controls[i].bounds;
         if (!bank->marked[i])
            continue;
         if (overlay_editor_locked(i))
         {
            g->mask = 0;
            break;
         }
         if (!g->mask)
         {
            cx = v[0];
            cy = v[1];
            g->first_x = g->last_x = cx;
            g->first_y = g->last_y = cy;
            g->l = g->r = cx;
            g->t = g->b = cy;
            g->mask = 1u << GRIP_SIZE;
         }
         if (fabsf(cx - v[0]) > 0.00001f)
            g->mask |= (1u << GRIP_X) | (1u << GRIP_TURN);
         if (fabsf(cy - v[1]) > 0.00001f)
            g->mask |= (1u << GRIP_Y) | (1u << GRIP_TURN);
         g->first_x = MIN(g->first_x, v[0]);
         g->last_x = MAX(g->last_x, v[0]);
         g->first_y = MIN(g->first_y, v[1]);
         g->last_y = MAX(g->last_y, v[1]);
         g->l = MIN(g->l, v[0] - v[2]);
         g->r = MAX(g->r, v[0] + v[2]);
         g->t = MIN(g->t, v[1] - v[3]);
         g->b = MAX(g->b, v[1] + v[3]);
      }
      g->active = overlay_canvas.grip;
   }
   frame->group = bank->group;
   if (frame->context.open && frame->context.tool_count && frame->context.track_light &&
         selected && selected < frame->count &&
         (overlay_canvas_travel_panel(&frame->context) ||
          frame->context.tools[0] == MSG_OVERLAY_EDIT_ANALOG_OUTPUT))
      frame->controls[selected - 1].tint = overlay_v2_track_tint(
            overlay_canvas_travel_panel(&frame->context) && frame->context.testing_travel
            ? frame->context.travel * 0.02f - 1.0f : 0.0f);
   if (frame->twin_index < frame->count && frame->twin.stick.reactive)
   {
      uint32_t rgb = frame->controls[frame->twin_index].tint;
      frame->controls[frame->twin_index].tint = overlay_stick_tint(rgb ? rgb : 0xffffffu,
            overlay_stick_level(frame->twin.stick.gate,
               frame->twin.stick_out_x, frame->twin.stick_out_y));
   }
   if (frame->lab)
      selected = frame->lab_stick;
   if (frame->context.stick_test && frame->context.stick.reactive &&
         selected < frame->count)
   {
      uint32_t rgb = frame->controls[selected].tint;
      frame->controls[selected].tint = overlay_stick_tint(rgb ? rgb : 0xffffffu,
            overlay_stick_level(frame->context.stick.gate,
               frame->context.stick_out_x, frame->context.stick_out_y));
   }
   overlay_canvas_test_layers(bank, frame);
   retro_triple_buffer_publish(&canvas_exchange);
   retro_atomic_fetch_or_int(&canvas_visible, 1);
}

/* The task holds one bank reference until its main-thread callback;
 * closing an editor before decode completes only retires the result. */
static void overlay_canvas_image_ready(retro_task_t *task, void *data,
      void *userdata, const char *error)
{
   struct texture_image *image = (struct texture_image*)data;
   struct canvas_sprite *sprite = (struct canvas_sprite*)userdata;
   struct canvas_bank *bank = sprite->pending_bank;
   if (bank == overlay_canvas.bank && image && !error)
   {
      bank->refresh = true;
      if (sprite->software_menu)
      {
         sprite->external = image;
         image = NULL;
      }
      else
         gfx_surface_take_image(gfx_surface_still(&sprite->surface,
               TEXTURE_FILTER_LINEAR), image);
   }
   if (image)
   {
      image_texture_free(image);
      free(image);
   }
   sprite->pending_bank = NULL;
   overlay_canvas_release(bank);
}

/* Grow the visible page's preview on the producer thread, at most one
 * new raster per iterate. The display callback only borrows prepared art. */
static void overlay_canvas_prepare(bool software)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   bank->software = software;
   while (bank->prepared < bank->count)
   {
      unsigned i = bank->prepared++, slot, bucket;
      struct canvas_sprite *sprite = &bank->sprites[i];
      const char *art = overlay_editor_art(i);
      unsigned trigger;
      bank->refresh = true;
      overlay_editor_animation(i, &trigger, &sprite->motion.duration_ms,
            &sprite->motion.scale, &sprite->motion.opacity);
      sprite->motion.loop = trigger >= 2;
      sprite->motion.rainbow = trigger == 3;
      if (!trigger)
         sprite->motion.duration_ms = 0;
      sprite->owner = sprite->next_copy = i;
      if (!*art)
         continue;
      /* Store indices plus one, never pointers into editable config
       * strings. A hash match alone cannot establish artwork identity. */
      bucket = rhmap_hash_string(art) % bank->count;
      sprite->plan.lookup.next = bank->sprites[bucket].plan.lookup.head;
      bank->sprites[bucket].plan.lookup.head = i + 1;
      for (slot = sprite->plan.lookup.next; slot;
            slot = bank->sprites[slot - 1].plan.lookup.next)
      {
         struct canvas_sprite *other = &bank->sprites[slot - 1];
         if (other->restyled || strcmp(art, overlay_editor_art(slot - 1)))
            continue;
         sprite->owner = other->owner;
         sprite->next_copy = other->next_copy;
         other->next_copy = i;
         break;
      }
      if (slot)
         continue;
      if (strncmp(art, "@shape/", 7))
      {
         char path[PATH_MAX_LENGTH];
#ifdef HAVE_RPNG
         sprite->raster.supports_rgba = !software && gfx_surface_wants_rgba();
         if (overlay_editor_preview(art, &sprite->raster))
         {
            if (!software && !gfx_surface_take_image(gfx_surface_still(
                     &sprite->surface, TEXTURE_FILTER_LINEAR), &sprite->raster))
               image_texture_free(&sprite->raster);
         }
         else
#endif
         if (overlay_editor_image_path(i, path, sizeof(path)))
         {
            sprite->software_menu = software;
            sprite->pending_bank = bank;
            bank->refs++;
            if (!task_push_image_load(path, !software && gfx_surface_wants_rgba(),
                     0, 0, overlay_canvas_image_ready, sprite))
            {
               sprite->pending_bank = NULL;
               overlay_canvas_release(bank);
            }
         }
      }
      else
      {
         struct texture_image *img = &sprite->raster;
         img->supports_rgba = !software && gfx_surface_wants_rgba();
         if (input_overlay_v2_render_art(img, art + 7))
         {
            if (!software && !gfx_surface_take_image(gfx_surface_still(
                     &sprite->surface, TEXTURE_FILTER_LINEAR), img))
               image_texture_free(img);
         }
      }
      break;
   }
}

#ifdef HAVE_RQR
static void overlay_canvas_qr_open(enum msg_hash_enums choice);
#endif
static void overlay_canvas_lab_init(struct canvas_bank *bank)
{
   unsigned j;
   for (j = 0; j < bank->count; j++)
   {
      struct canvas_sprite *sprite = &bank->sprites[j];
      overlay_editor_lab_binding(j, &sprite->lab_binding);
      if (!overlay_editor_lab_box(j, sprite->lab_box, &sprite->lab_radial))
         sprite->lab_box[2] = 0;
   }
}

/* Test and Try Layout share input visualization. Only Try Layout
 * owns the document and page navigation. */
static void overlay_canvas_test_init(struct canvas_bank *bank)
{
   unsigned j;
   overlay_canvas.lab_stick = bank->count;
   memset(&overlay_canvas.context, 0, sizeof(overlay_canvas.context));
   memset(&overlay_canvas.twin, 0, sizeof(overlay_canvas.twin));
   overlay_canvas_lab_init(bank);
   for (j = 0; j < bank->count; j++)
   {
      struct canvas_context *ctx = overlay_canvas.context.stick_test
            ? &overlay_canvas.twin : &overlay_canvas.context;
      float w, h;
      if (!overlay_editor_can_adjust(j, OVERLAY_EDIT_STICK_DEADZONE)
            || !overlay_editor_bounds(j, false, &ctx->x, &ctx->y, &w, &h))
         continue;
      overlay_editor_stick(j, &ctx->stick, &ctx->stick_saturation);
      overlay_canvas_stick_art(ctx, j);
      ctx->stick_parent = overlay_editor_group_parent(j);
      ctx->stick_test = true;
      if (ctx == &overlay_canvas.twin)
      {
         overlay_canvas.twin_index = j;
         break;
      }
      overlay_canvas.lab_stick = j;
   }
}

bool menu_overlay_canvas_open(unsigned *selection)
{
   unsigned count = overlay_editor_count();
   struct canvas_bank *bank;
   unsigned action = menu_state_get_ptr()->overlay_canvas_action;
   menu_state_get_ptr()->overlay_canvas_action = 0;
   menu_state_get_ptr()->overlay_clip_keys = 0;
   /* Reopening after a manual page selection must not snap back to the
    * window orientation until the window actually rotates. */
   if (!overlay_canvas.selection)
   {
      overlay_canvas.camera.scale = 1;
      overlay_canvas.camera.x = overlay_canvas.camera.y = 0;
      overlay_canvas.orientation = 0;
      overlay_canvas.game = false;
   }
   overlay_canvas_close();
   if (count && SIZE_MAX / count < sizeof(struct canvas_control))
      return false;
   bank = (struct canvas_bank*)calloc(1, sizeof(*bank));
   if (!bank)
      return false;
   bank->refs = 1;
   if (count)
   {
      bank->sprites = (struct canvas_sprite*)calloc(count, sizeof(*bank->sprites));
      /* Share one allocation for the selection and per-edit scratch mask. */
      bank->marked = (bool*)calloc(count, 2 * sizeof(*bank->marked));
      if (!bank->sprites || !bank->marked)
      {
         free(bank->marked);
         free(bank->sprites);
         free(bank);
         return false;
      }
      bank->modified = bank->marked + count;
   }
   else
      bank->empty_box = true;
   bank->count = count;
   bank->refresh = true;
   if (!canvas_initialized)
   {
      retro_triple_buffer_init(&canvas_exchange, canvas_frames, canvas_frames + 1,
            canvas_frames + 2);
      canvas_initialized = true;
   }
   input_overlay_editor_suspend(true);
   overlay_canvas.bank = bank;
   overlay_canvas.selection = selection;
   overlay_canvas.paired_page = overlay_editor_rotation_partner() < overlay_editor_page_count();
   if (action == MSG_OZONE_LAYOUT_TRY)
   {
      overlay_canvas.trial = overlay_canvas.lab = true;
      overlay_canvas_test_init(bank);
   }
#ifdef HAVE_RQR
   else if ((action == MSG_OVERLAY_QR_IMPORT || action == MSG_OVERLAY_QR_SHARE_PAGE)
         && config_get_ptr()->bools.qr_code_enable)
      overlay_canvas_qr_open((enum msg_hash_enums)action);
#endif
   overlay_canvas.delete_held = true;
   overlay_canvas.test_press = false;
   overlay_canvas.dragging = false;
   overlay_canvas.pressed = true;
   overlay_canvas_publish();
   return true;
}

/* Both pointer and drawing paths use this page rectangle; opening a
 * portrait page on a landscape monitor preserves circular controls. */
struct canvas_view
{
   int x, y, w, h, bar;
};

static int overlay_canvas_bar(int height)
{
   return MAX(18, height / 12);
}

static void overlay_canvas_view(unsigned dims, float aspect, struct canvas_view *view)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   view->bar = overlay_canvas_bar(h);
   h = MAX(0, h - view->bar);
   view->w = w;
   view->h = h;
   if (aspect > 0 && w > 0 && h > 0)
   {
      if ((float)w / h > aspect)
         view->w = MAX(1, (int)(h * aspect + 0.5f));
      else
         view->h = MAX(1, (int)(w / aspect + 0.5f));
   }
   view->x = (w - view->w) / 2;
   view->y = view->bar + (h - view->h) / 2;
}

static void overlay_canvas_unproject(float *x, float *y)
{
   const struct canvas_camera *cam = &overlay_canvas.camera;
   if (cam->scale > 1)
   {
      *x = (*x + cam->x) / cam->scale;
      *y = (*y + cam->y) / cam->scale;
   }
}

static struct canvas_group_box overlay_canvas_screen_group(
      const struct canvas_group_box *group, const struct canvas_camera *cam)
{
   struct canvas_group_box g = *group;
   g.l = g.l * cam->scale - cam->x;
   g.r = g.r * cam->scale - cam->x;
   g.t = g.t * cam->scale - cam->y;
   g.b = g.b * cam->scale - cam->y;
   if (g.r < 0 || g.b < 0 || g.l > 1 || g.t > 1)
      g.mask = 0;
   return g;
}

struct canvas_handles
{
   int x[GRIP_COUNT], y[GRIP_COUNT], l, t, radius;
};

static bool overlay_canvas_handles(const struct canvas_view *v,
      const struct canvas_group_box *g, struct canvas_handles *p)
{
   int r = MAX(9, v->bar / 3);
   int right, bottom;
   if (!g->mask || v->w < 9*r || v->h < 9*r)
      return false;
   p->radius = r;
   right = MIN(v->x + v->w - r - 1, v->x + (int)(g->r * (v->w-1)) + r);
   bottom = MIN(v->y + v->h - r - 1, v->y + (int)(g->b * (v->h-1)) + r);
   right = MAX(right, v->x + 7*r);
   bottom = MAX(bottom, v->y + 7*r);
   p->l = MAX(v->x, MIN(right - 6*r, v->x + (int)(g->l * (v->w-1)) - r));
   p->t = MAX(v->y + r, MIN(bottom - 6*r, v->y + (int)(g->t * (v->h-1)) - r));
   p->x[GRIP_TURN] = p->x[GRIP_X] = p->x[GRIP_SIZE] = right;
   p->y[GRIP_TURN] = p->t;
   p->y[GRIP_SIZE] = p->y[GRIP_Y] = bottom;
   p->x[GRIP_Y] = (p->l + right) / 2;
   p->y[GRIP_X] = (p->t + bottom) / 2;
   return true;
}

static struct canvas_preview *overlay_canvas_make_layer(const char *art,
      unsigned w, unsigned h, bool software, enum overlay_art_layer layer)
{
   struct canvas_preview *p = (struct canvas_preview*)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   p->refs = 1;
   p->width = w;
   p->height = h;
   p->image.supports_rgba = !software && gfx_surface_wants_rgba();
   if (input_overlay_v2_render_layer(&p->image, art + 7, w, h, layer)
         && !software && !gfx_surface_take_image(gfx_surface_still(
            &p->surface, TEXTURE_FILTER_LINEAR), &p->image))
      image_texture_free(&p->image);
   return p;
}

static struct canvas_preview *overlay_canvas_make_preview(const char *art,
      unsigned w, unsigned h, bool software)
{
   return overlay_canvas_make_layer(art, w, h, software, OVERLAY_ART_WHOLE);
}

static void overlay_canvas_test_layers(struct canvas_bank *bank,
      struct canvas_frame *frame)
{
   unsigned i = frame->selected;
   bool split = false;
   if (i < bank->prepared && !bank->draft && frame->controls[i].scale < 1 &&
         !bank->sprites[i].motion.loop)
   {
      if (bank->test_index != i + 1)
      {
         unsigned depth, threshold, digital;
         const char *art = overlay_editor_art(i);
         overlay_canvas_preview_release(bank->rim);
         overlay_canvas_preview_release(bank->cap);
         bank->rim = bank->cap = NULL;
         bank->test_index = i + 1;
         overlay_editor_feel(i, &depth, &threshold, &digital);
         if (depth && !digital && input_overlay_v2_has_rim(art))
         {
            bank->rim = overlay_canvas_make_layer(art, 192, 192, bank->software, OVERLAY_ART_RIM);
            bank->cap = overlay_canvas_make_layer(art, 192, 192, bank->software, OVERLAY_ART_CAP);
         }
      }
      split = bank->rim && bank->cap;
   }
   frame->rim.texture = frame->cap.texture = 0;
   frame->rim.software = frame->cap.software = NULL;
   frame->cap.tint = split ? overlay_v2_cap_tint(frame->controls[i].scale) : 0;
   frame->rim.opacity = frame->cap.opacity = 1;
   overlay_canvas_publish_preview(&frame->rim, split ? bank->rim : NULL, bank);
   overlay_canvas_publish_preview(&frame->cap, split ? bank->cap : NULL, bank);
}

static bool overlay_canvas_preview_matches(const struct canvas_preview *p,
      unsigned w, unsigned h)
{
   return p && p->width == w && p->height == h &&
         (p->image.pixels || GFX_SURFACE_HANDLE(p->surface) ||
          (p->surface && p->surface->inflight));
}

/* A style edit breaks the native owner relationship. Look up a bounded
 * number of live sprites, so a later edit cannot leave a stale raster
 * pointer or borrowed manifest string in the bank. */
static struct canvas_preview *overlay_canvas_recent_style(struct canvas_bank *bank,
      const char *art, unsigned w, unsigned h)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(bank->recent_styles); i++)
   {
      unsigned slot = bank->recent_styles[i];
      struct canvas_preview *p;
      if (!slot)
         break;
      p = bank->sprites[slot - 1].preview;
      if (overlay_canvas_preview_matches(p, w, h) &&
            !strcmp(art, overlay_editor_art(slot - 1)))
         return p;
   }
   return NULL;
}

/* Remember a second holder when possible, so editing the original
 * does not hide a shared preview. A large group need not fill the cache. */
static void overlay_canvas_remember_style(struct canvas_bank *bank,
      unsigned index, const struct canvas_preview *preview)
{
   unsigned j, holders = 0;
   for (j = 0; j < ARRAY_SIZE(bank->recent_styles); j++)
   {
      unsigned slot = bank->recent_styles[j];
      if (!slot)
         break;
      if (slot == index + 1)
         return;
      if (bank->sprites[slot - 1].preview == preview && ++holders == 2)
         return;
   }
   bank->recent_styles[bank->next_style] = index + 1;
   bank->next_style = (bank->next_style + 1) % ARRAY_SIZE(bank->recent_styles);
}

/* Allocate four megapixels across the visible page, independent of focus.
 * Changed rasters are prepared one per iterate and lent to published frames. */
static void overlay_canvas_resize_preview(const struct canvas_view *view,
      bool software)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned i;
   struct canvas_view scaled;
   if (bank->prepared != bank->count)
      return;
   /* Re-rasterize procedural artwork within the usual page budget.
    * Panning alone leaves the planned dimensions unchanged. */
   if (!overlay_canvas.lab && overlay_canvas.camera.scale > 1)
   {
      scaled = *view;
      scaled.w = (int)(view->w * overlay_canvas.camera.scale);
      scaled.h = (int)(view->h * overlay_canvas.camera.scale);
      view = &scaled;
   }
   if (bank->view_w != (unsigned)view->w || bank->view_h != (unsigned)view->h
         || !bank->planned)
   {
      double total = 0, scale;
      for (i = 0; i < bank->count; i++)
      {
         struct canvas_sprite *sprite = &bank->sprites[i];
         const char *art = overlay_editor_art(i);
         float cx, cy, rw, rh;
         sprite->plan.size.w = sprite->plan.size.h = 0;
         if (!strncmp(art, "@shape/", 7)
               && overlay_editor_bounds(i, true, &cx, &cy, &rw, &rh)
               && rw > 0 && rh > 0)
         {
            unsigned w = ((unsigned)MIN(1024.0f, 2 * rw * view->w + 0.999f) + 31) & ~31u;
            unsigned h = ((unsigned)MIN(1024.0f, 2 * rh * view->h + 0.999f) + 31) & ~31u;
            /* Quantize only the longer axis for capsules. Rounding both
             * axes independently stretches the ends on small buttons. */
            if (!strncmp(art, "@shape/capsule", 14))
            {
               double x = (double)rw * view->w, y = (double)rh * view->h;
               if (x > y)
                  h = MAX(1u, (unsigned)(w * y / x + 0.5));
               else if (y > x)
                  w = MAX(1u, (unsigned)(h * x / y + 0.5));
            }
            sprite->plan.size.w = w;
            sprite->plan.size.h = h;
            total += w * h;
         }
      }
      scale = total > 4194304 ? sqrt(4194304 / total) : 1;
      for (i = 0; i < bank->count; i++)
      {
         struct canvas_sprite *sprite = &bank->sprites[i];
         sprite->plan.size.w = (unsigned)(sprite->plan.size.w * scale);
         sprite->plan.size.h = (unsigned)(sprite->plan.size.h * scale);
      }
      bank->view_w = view->w;
      bank->view_h = view->h;
      bank->next_preview = 0;
      bank->planned = true;
   }
   while (bank->next_preview < bank->count)
   {
      unsigned index = bank->next_preview++;
      struct canvas_sprite *sprite = &bank->sprites[index];
      struct canvas_preview *p = sprite->preview;
      unsigned w = sprite->plan.size.w, h = sprite->plan.size.h;
      const char *art;
      bool reused;
      const struct canvas_sprite *owner = &bank->sprites[sprite->owner];
      /* Published frames already use the native art without a preview.
       * Keep the planned size in the page budget when dropping a copy. */
      if (!sprite->restyled && (software
            ? owner->raster.pixels && owner->raster.width == w && owner->raster.height == h
            : owner->surface && owner->surface->handle
               && owner->surface->dims == VIDEO_SCALE_PACK(w, h)))
         w = h = 0;
      if (p && p->width == w && p->height == h)
         continue;
      if (!w || !h)
      {
         if (p || sprite->last_ready)
         {
            overlay_canvas_preview_release(p);
            overlay_canvas_preview_release(sprite->last_ready);
            sprite->preview = sprite->last_ready = NULL;
            bank->refresh = true;
         }
         continue;
      }
      /* A later sibling may still have the requested size after a
       * resize. Borrow before releasing our previous preview. */
      art = NULL;
      p = NULL;
      if (sprite->restyled)
      {
         art = overlay_editor_art(index);
         p = overlay_canvas_recent_style(bank, art, w, h);
      }
      else
      {
         unsigned j;
         for (j = sprite->next_copy; j != index; j = bank->sprites[j].next_copy)
         {
            const struct canvas_sprite *other = &bank->sprites[j];
            if (!other->restyled && overlay_canvas_preview_matches(other->preview, w, h))
            {
               p = other->preview;
               break;
            }
         }
      }
      reused = p != NULL;
      if (reused)
         p->refs++;
      else
      {
         if (!art)
            art = overlay_editor_art(index);
         p = overlay_canvas_make_preview(art, w, h, software);
         if (!p)
            return;
      }
      overlay_canvas_invalidate_preview(sprite);
      sprite->preview = p;
      if (sprite->restyled)
         overlay_canvas_remember_style(bank, index, p);
      bank->refresh = true;
      if (!reused)
         break;
   }
}

static void overlay_canvas_unmark(struct canvas_bank *bank)
{
   bank->empty_box = false;
   if (bank->marked_count)
   {
      memset(bank->marked, 0, bank->count * sizeof(*bank->marked));
      bank->marked_count = 0;
      bank->refresh = true;
   }
}

static void overlay_canvas_mark_box(struct canvas_bank *bank, float x, float y)
{
   unsigned i;
   float *b = overlay_canvas.box;
   x = MAX(0.0f, MIN(1.0f, x));
   y = MAX(0.0f, MIN(1.0f, y));
   b[0] = MIN(overlay_canvas.origin_x, x);
   b[1] = MIN(overlay_canvas.origin_y, y);
   b[2] = MAX(overlay_canvas.origin_x, x);
   b[3] = MAX(overlay_canvas.origin_y, y);
   bank->marked_count = 0;
   for (i = 0; i < bank->count; i++)
   {
      float cx, cy, rw, rh;
      bank->marked[i] = *overlay_editor_art(i)
         && overlay_editor_bounds(i, true, &cx, &cy, &rw, &rh)
         && rw > 0 && rh > 0 && cy+rh >= b[1] && cy-rh <= b[3];
      if (bank->marked[i])
      {
         cx += overlay_editor_switch_offset(i);
         bank->marked[i] = cx+rw >= b[0] && cx-rw <= b[2];
      }
      if (bank->marked[i])
      {
         if (!bank->marked_count)
            *overlay_canvas.selection = i;
         bank->marked_count++;
      }
   }
   bank->empty_box = bank->marked_count == 0;
   bank->refresh = true;
}

static void overlay_canvas_inserted(struct menu_state *menu_st,
      unsigned pasted, bool replace)
{
   unsigned *selection = overlay_canvas.selection;
   *selection = pasted;
   if (menu_overlay_canvas_open(selection))
   {
      struct canvas_bank *bank = overlay_canvas.bank;
      if (!replace && bank->count - pasted > 1)
      {
         unsigned j;
         for (j = pasted; j < bank->count; j++)
            bank->marked[j] = true;
         bank->marked_count = bank->count - pasted;
         bank->refresh = true;
         overlay_canvas_publish();
      }
   }
   menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

#ifdef HAVE_RPNG
static bool overlay_canvas_import(struct menu_state *menu_st,
      const struct canvas_view *view, float x, float y,
      const struct menu_file_drop *drop)
{
   struct texture_image *images;
   unsigned i, count = drop ? (unsigned)drop->count : 1;
   unsigned selection = *overlay_canvas.selection;
   const char *path = drop ? drop->data : NULL;
   char *file = NULL;
   bool replace = false, ok = false;
   size_t remaining = 32u * 1024 * 1024;
   if (!count || (drop && (drop->count > OVERLAY_IMPORT_MAX
               || !drop->data || (drop->image_size && count != 1)))
         || view->w <= 0 || view->h <= 0 || overlay_editor_busy())
      return false;
   if (!(images = (struct texture_image*)calloc(count, sizeof(*images))))
      return false;
   if (!drop)
      path = file = frontend_clipboard_get_file();
   for (i = 0; i < count; i++)
   {
      struct texture_image *img = &images[i];
      image_texture_request_t request = {0};
      if (drop && drop->image_size)
      {
         enum image_type_enum type = menu_drop_image_type(path, drop->image_size);
         if (type == IMAGE_TYPE_NONE || !image_texture_load_buffer_request(img,
                  type, path, drop->image_size, &request, NULL, NULL))
            goto done;
      }
      else if (path)
      {
         if (image_texture_get_type(path) == IMAGE_TYPE_NONE
               || !image_texture_load_request(img, path, &request, NULL, NULL))
            goto done;
         path += strlen(path) + 1;
      }
      else
      {
         struct clipboard_image clip = {0};
         unsigned j;
         if (!frontend_clipboard_get_image(&clip))
            goto done;
         img->pixels = clip.pixels;
         img->width  = clip.width;
         img->height = clip.height;
         /* The unused XRGB byte in native bitmaps is not alpha. */
         if (!clip.has_alpha)
            for (j = 0; j < img->width * img->height; j++)
               img->pixels[j] |= 0xff000000;
      }
      if (!img->pixels || !img->height || !img->width
            || img->width > remaining / img->height)
         goto done;
      remaining -= img->width * img->height;
   }
   /* A deliberate drop on the selected control changes its artwork only.
    * Paste and multiple files always create independent controls. */
   if (drop && drop->x >= 0 && drop->y >= 0 && count == 1
         && !overlay_canvas.bank->empty_box && !overlay_canvas.bank->marked_count)
   {
      float cx, cy, w, h;
      replace = overlay_editor_bounds(selection, true, &cx, &cy, &w, &h)
            && fabsf(cx - x) <= w && fabsf(cy - y) <= h;
   }
   overlay_canvas_stop_drag();
   ok = overlay_editor_import(images, count, x, y, view->w, view->h,
         replace, &selection);
   if (ok)
      overlay_canvas_inserted(menu_st, selection, replace);
done:
   free(file);
   for (i = 0; i < count; i++)
      image_texture_free(&images[i]);
   free(images);
   return ok;
}

#ifdef RETRO_ATOMIC_HAS_PTR
static void overlay_canvas_drop(struct menu_state *menu_st,
      const struct menu_file_drop *drop)
{
   unsigned window = video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
   unsigned dims = menu_st->driver_ctx->set_texture
         ? disp_get_ptr()->framebuf_dims : window;
   struct canvas_view view;
   float x = 0.5f, y = 0.5f;
   overlay_canvas_view(dims, overlay_editor_aspect(), &view);
#ifdef HAVE_RQR
   if (overlay_canvas.qr.mode)
      return;
#endif
   if (overlay_canvas.trial || overlay_canvas.comparison || view.w <= 0 || view.h <= 0
         || !VIDEO_SCALE_W(window) || !VIDEO_SCALE_H(window))
      return;
   if (drop->x >= 0 && drop->y >= 0)
   {
      x = ((float)drop->x * VIDEO_SCALE_W(dims) / VIDEO_SCALE_W(window) - view.x) / view.w;
      y = ((float)drop->y * VIDEO_SCALE_H(dims) / VIDEO_SCALE_H(window) - view.y) / view.h;
      if (x < 0 || y < 0 || x > 1 || y > 1)
         return;
   }
   if (!overlay_canvas.lab)
      overlay_canvas_unproject(&x, &y);
   if (!overlay_canvas_import(menu_st, &view, x, y, drop))
   {
      const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_ERROR);
      runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}
#endif
#endif

static bool overlay_canvas_pick(float x, float y, float *cx, float *cy,
      float *rw, float *rh)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned j, pass;
   /* Prefer visible artwork over input-only controls. */
   for (pass = 0; pass < 2; pass++)
      for (j = bank->count; j > 0; j--)
      {
         if (overlay_editor_hidden(j - 1) ||
               (!pass && !*overlay_editor_art(j - 1))
               || !overlay_editor_bounds(j - 1, true, cx, cy, rw, rh)
               || fabsf(x - (*cx + overlay_editor_switch_offset(j - 1))) > *rw || fabsf(y - *cy) > *rh)
            continue;
         if (!bank->marked[j - 1])
            overlay_canvas_unmark(bank);
         overlay_canvas.tap_parent = *overlay_canvas.selection == j - 1
            && bank->marked_count < 2;
         *overlay_canvas.selection = j - 1;
         bank->refresh = true;
         return true;
      }
   return false;
}

static unsigned overlay_canvas_page_rows(const struct canvas_context *ctx)
{
   return MIN(CANVAS_PAGE_ROWS, ctx->page_count - ctx->page_first);
}

/* Omit the source from the destination picker. */
static unsigned overlay_canvas_page_at(const struct canvas_context *ctx, unsigned row)
{
   unsigned page = ctx->page_first + row;
   if (ctx->picker == MSG_OVERLAY_EDIT_PAIR_WITH)
      return ctx->rotation_rows[row];
   return page + (ctx->picker != MSG_UNKNOWN && page >= ctx->page_current);
}

/* Snapshot on opening Pages. The render thread never selects a page or
 * reads the editable document. Keep thumbnails in the frame's label slot. */
static bool overlay_canvas_page_cards(const struct canvas_context *ctx)
{
   return ctx->pages && ctx->page_cards && !ctx->new_page && !ctx->transfer
         && ctx->picker == MSG_UNKNOWN;
}

static void overlay_canvas_pages(struct canvas_context *ctx, unsigned first)
{
   unsigned i;
   struct canvas_labels *labels = overlay_canvas_begin_labels(ctx);
   ctx->pages = true;
   ctx->page_current = overlay_editor_page_index();
   ctx->page_count = overlay_editor_page_count() - (ctx->picker != MSG_UNKNOWN);
   if (ctx->picker == MSG_OVERLAY_EDIT_PAIR_WITH)
   {
      unsigned count = 0;
      for (i = 0; i < overlay_editor_page_count(); i++)
      {
         if (!overlay_editor_rotation_candidate(i))
            continue;
         if (count >= first && count - first < CANVAS_PAGE_ROWS)
            ctx->rotation_rows[count - first] = i;
         count++;
      }
      ctx->page_count = count;
   }
   else if (ctx->picker == MSG_UNKNOWN)
   {
      ctx->clear_pair = overlay_editor_has_rotation_override();
      ctx->can_rotate = ctx->clear_pair;
      for (i = 0; !ctx->can_rotate && i < ctx->page_count; i++)
         ctx->can_rotate = overlay_editor_rotation_candidate(i);
   }
   ctx->page_cards = ctx->picker == MSG_UNKNOWN &&
         (ctx->page_count == 2 || (ctx->page_count == 1 && overlay_editor_count()));
   if (ctx->page_cards)
   {
      for (i = 0; i < ctx->page_count; i++)
      {
         struct canvas_page_card *card = &labels->cards[i];
         unsigned j, count;
         if (!overlay_editor_select_page(i))
         {
            ctx->page_cards = false;
            break;
         }
         card->aspect = overlay_editor_aspect();
         count = overlay_editor_count();
         card->count = 0;
         for (j = 0; j < MIN(count, ARRAY_SIZE(card->bounds)); j++)
         {
            float *b = card->bounds[card->count];
            if (overlay_editor_bounds(j, true, b, b+1, b+2, b+3)
                  && b[0] >= 0 && b[0] <= 1 && b[1] >= 0 && b[1] <= 1
                  && b[2] > 0 && b[2] <= 1 && b[3] > 0 && b[3] <= 1)
               card->count++;
         }
      }
      overlay_editor_select_page(ctx->page_current);
      ctx->fit_portrait = overlay_editor_aspect() >= 1.0f;
   }
   ctx->page_first = first;
   ctx->focus = 0;
   for (i = 0; i < overlay_canvas_page_rows(ctx); i++)
   {
      unsigned page = overlay_canvas_page_at(ctx, i);
      bool active = (ctx->picker == MSG_OVERLAY_EDIT_LINK_TO ||
            ctx->picker == MSG_OVERLAY_EDIT_PAIR_WITH) ? page == ctx->destination
            : ctx->picker == MSG_UNKNOWN && page == ctx->page_current;
      const char *name = overlay_editor_page_label(page);
      snprintf(labels->rows[i], sizeof(labels->rows[i]),
            "%s%s%s%u  %s", active ? "> " : "",
            ctx->picker != MSG_UNKNOWN ? msg_hash_to_str(ctx->picker) : "",
            ctx->picker != MSG_UNKNOWN ? " " : "", page + 1,
            *name ? name : msg_hash_to_str(MSG_OVERLAY_EDIT_PAGE));
      if (active)
         ctx->focus = i;
   }
}

static const struct
{
   enum overlay_editor_control kind;
   enum msg_hash_enums label;
} canvas_builtin_groups[OVERLAY_EDITOR_GROUP_SLOTS] = {
   { OVERLAY_EDITOR_DPAD, MSG_OVERLAY_EDIT_ADD_DPAD },
   { OVERLAY_EDITOR_FACE_DIAMOND, MSG_OVERLAY_EDIT_FACE_DIAMOND },
   { OVERLAY_EDITOR_SHOULDERS, MSG_OVERLAY_EDIT_SHOULDERS },
   { OVERLAY_EDITOR_ARCADE_FOUR, MSG_OVERLAY_EDIT_ARCADE_FOUR },
   { OVERLAY_EDITOR_ARCADE_SIX, MSG_OVERLAY_EDIT_ARCADE_SIX },
   { OVERLAY_EDITOR_ARCADE_EIGHT, MSG_OVERLAY_EDIT_ARCADE_EIGHT },
   { OVERLAY_EDITOR_STICK_LEFT, MSG_OVERLAY_EDIT_ADD_STICK_LEFT },
   { OVERLAY_EDITOR_STICK_RIGHT, MSG_OVERLAY_EDIT_ADD_STICK_RIGHT },
   { OVERLAY_EDITOR_TWINS, MSG_OVERLAY_EDIT_ADD_TWINS }
};

static const enum msg_hash_enums canvas_add_controls[] = {
   MSG_OVERLAY_EDIT_ADD_STICK_LEFT, MSG_OVERLAY_EDIT_ADD_STICK_RIGHT,
   MSG_OVERLAY_EDIT_ADD_KNOB, MSG_OVERLAY_EDIT_ADD_FADER_H,
   MSG_OVERLAY_EDIT_ADD_FADER_V, MSG_OVERLAY_EDIT_ADD_LED,
   MSG_OVERLAY_EDIT_ADD_SWITCH, MSG_OVERLAY_EDIT_ADD_LATCH,
   MSG_OVERLAY_EDIT_ADD_SELECTOR, MSG_OVERLAY_EDIT_ADD_DPAD,
   MSG_OVERLAY_EDIT_ADD_ARCADE_STICK, MSG_OVERLAY_EDIT_ADD_TWINS,
   MSG_OVERLAY_EDIT_ADD, MSG_OVERLAY_EDIT_BUILTIN_GROUPS, MSG_OVERLAY_EDIT_GROUPS,
   MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL
};

static void overlay_canvas_panel(unsigned dims, const struct canvas_context *ctx,
      struct canvas_panel *panel)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   bool sheet = h > w && !ctx->at_pointer;
   int bar = overlay_canvas_bar(h);
   bool cards = overlay_canvas_page_cards(ctx);
   int rows = 6 + (ctx->trace || ctx->shape) + (ctx->target ? 3 : 0) + ctx->history
         + (ctx->target && ctx->preview) + ctx->discard;
   int height;
#ifdef HAVE_RQR
   if (config_get_ptr()->bools.qr_code_enable)
      rows++;
#endif
   if (ctx->pages)
      rows = ctx->new_page ? 3u + ctx->can_fit + ctx->can_pair
            : ctx->transfer ? 3 : overlay_canvas_page_rows(ctx) + 1
            + (ctx->page_count > CANVAS_PAGE_ROWS)
            + (ctx->picker == MSG_OVERLAY_EDIT_PAIR_WITH && ctx->clear_pair)
            + (ctx->picker != MSG_UNKNOWN ? 0 : 3 + ctx->can_rotate + (ctx->page_count > 1) * (1 + ctx->target)
                  + ctx->can_link + 2 * ctx->linked);
   panel->group_grid = ctx->adding && ctx->group_menu == CANVAS_GROUP_LIST;
   if (ctx->adding)
      rows = ctx->group_menu == CANVAS_GROUP_LIST ? OVERLAY_EDITOR_GROUP_SLOTS + 1
            : ctx->group_menu == CANVAS_GROUP_CONFIRM ? 2
            : ctx->group_menu == CANVAS_GROUP_ACTION ? 2 +
                  ((ctx->group_mask & (1u << ctx->group_slot)) ? 3 + ctx->target + (ctx->group_mask != CANVAS_GROUP_FULL) : 0)
            : (int)ARRAY_SIZE(canvas_add_controls);
   if (ctx->tool_count)
      rows = ctx->tool_count;
   /* Two logical choices share four rows. Reserve the same space during
    * removal confirmation so Cancel stays under the original touch. */
   if (cards)
      rows += 4 - ctx->page_count;
   /* Keep finger-sized rows on small screens without scaling the
    * whitespace to a fixed fraction of a desktop or TV display. */
   panel->row = MAX(44, sheet ? w / 9 : MIN(w, h) / 20);
   panel->row = MIN(panel->row, (h - bar) / rows);
   height = panel->row * rows;
   panel->w = sheet ? w : MIN(w, MAX(240, MIN(w, h) / 3));
   if (cards || panel->group_grid)
      panel->w = MIN(w, MAX(panel->w, panel->row * 14));
   if (panel->group_grid)
   {
      panel->x = (w - panel->w) / 2;
      panel->y = bar + (h - bar - height) / 2;
      panel->count = rows;
      return;
   }
   if (ctx->stick_test)
   {
      /* Keep the plot clear of the stick, including pointer-opened menus. */
      panel->row = MIN(MAX(44, MIN(w, h) / 16), MIN(w / 5, (h - bar) / 6));
      panel->row = MIN(panel->row, w >= h ? w / 10 : (h - bar) / 12);
      if (ctx->paired)
      {
         panel->row = MIN(panel->row, MIN(w / 16, (h - bar) / 16));
         panel->w = 10 * panel->row;
         panel->count = 6;
         panel->x = (w - panel->w) / 2;
         panel->y = bar;
         return;
      }
      panel->w = 5 * panel->row;
      panel->count = 6;
      panel->x = ctx->x > 0.5f ? 0 : w - panel->w;
      panel->y = ctx->y > 0.5f ? bar : h - 6 * panel->row;
      return;
   }
   if (ctx->at_pointer)
   {
      int x = VIDEO_POS_X(ctx->anchor);
      int y = VIDEO_POS_Y(ctx->anchor);
      int gap = MAX(4, panel->row / 8);
      if (x + gap + panel->w > w)
         x -= panel->w + gap;
      else
         x += gap;
      panel->x = MAX(0, MIN(x, w - panel->w));
      panel->y = MAX(bar, MIN(y - panel->row / 2, h - height));
   }
   else
   {
      panel->x = sheet ? 0 : MIN(w - panel->w, 7 * w / 8 - panel->w / 2);
      panel->y = sheet ? h - height : bar;
   }
   /* Put the live shape controls opposite the selected button. */
   if (ctx->browsing_styles || (ctx->tool_count && (ctx->tools[0] == MSG_OVERLAY_EDIT_GROW ||
         (ctx->style && ctx->tools[0] == MSG_OVERLAY_EDIT_SHAPE))))
   {
      if (sheet && ctx->y > 0.5f)
         panel->y = bar;
      else if (!sheet)
      {
         panel->w = MIN(w, MAX(panel->w, panel->row * 9));
         panel->x = ctx->x > 0.5f ? 0 : w - panel->w;
      }
   }
   /* Keep Cancel under the original Discard row even near an edge. */
   panel->count = ctx->confirm_discard || ctx->confirm_page ? 2 : rows - (cards ? 2 : 0);
#ifdef HAVE_RQR
   if (ctx->qr_options)
   {
      panel->count = ctx->target ? 4 : 3;
      panel->y += height - panel->count * panel->row;
   }
#endif
   if (ctx->confirm_discard || ctx->confirm_page)
      panel->y += height - (ctx->confirm_page ? 3 : 2) * panel->row;
}

static enum msg_hash_enums overlay_canvas_choice(const struct canvas_context *ctx, unsigned focus)
{
   static const enum msg_hash_enums choices[] = {
      MSG_OVERLAY_EDIT_COPY, MSG_OVERLAY_EDIT_REMOVE,
      MSG_OVERLAY_EDIT_ADD, MSG_OVERLAY_EDIT_ADD_CONTROL, MSG_OVERLAY_EDIT_PASTE,
      MSG_OVERLAY_EDIT_UNDO,
      MSG_OVERLAY_EDIT_SAVE, MSG_OVERLAY_EDIT_SAVE_COPY,
      MSG_OVERLAY_EDIT_TEST, MSG_OVERLAY_EDIT_PAGES, MSG_OVERLAY_EDIT_DISCARD
   };
   if (ctx->adding)
   {
      enum msg_hash_enums cancel = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
      if (ctx->group_menu == CANVAS_GROUP_LIST)
         return focus >= OVERLAY_EDITOR_GROUP_SLOTS ? cancel :
               ctx->builtin_groups ? MSG_OVERLAY_EDIT_GROUP_INSERT :
               (ctx->group_mask & (1u << focus)) ? MSG_OVERLAY_EDIT_GROUP_SLOT : MSG_OVERLAY_EDIT_GROUP_EMPTY;
      if (ctx->group_menu == CANVAS_GROUP_CONFIRM)
         return focus ? cancel : ctx->group_operation == MSG_OVERLAY_EDIT_GROUP_DELETE
               ? MSG_OVERLAY_EDIT_GROUP_DELETE_CONFIRM : MSG_OVERLAY_EDIT_GROUP_CONFIRM;
      if (ctx->group_menu == CANVAS_GROUP_ACTION)
      {
         if (!(ctx->group_mask & (1u << ctx->group_slot)))
            return focus ? cancel : MSG_OVERLAY_EDIT_GROUP_SAVE;
         if (!focus)
            return MSG_OVERLAY_EDIT_GROUP_INSERT;
         if (focus == 1)
            return MSG_OVERLAY_EDIT_GROUP_RENAME;
         if (ctx->group_mask == CANVAS_GROUP_FULL)
            focus++;
         if (focus == 2)
            return MSG_OVERLAY_EDIT_GROUP_DUPLICATE;
         if (focus == 3)
            return MSG_OVERLAY_EDIT_GROUP_MOVE;
         if (focus == 4)
            return MSG_OVERLAY_EDIT_GROUP_DELETE;
         return focus == 5 && ctx->target ? MSG_OVERLAY_EDIT_GROUP_REPLACE : cancel;
      }
      return canvas_add_controls[focus];
   }
   if (ctx->tool_count)
      return ctx->tools[focus];
   if (ctx->pages)
   {
      unsigned entries = overlay_canvas_page_rows(ctx);
      if (ctx->transfer)
         return !focus ? MSG_OVERLAY_EDIT_COPY_PAGE : focus == 1
               ? MSG_OVERLAY_EDIT_MOVE_PAGE : MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
      if (ctx->new_page)
      {
         if (focus < 2)
            return focus ? MSG_OVERLAY_EDIT_NEW_PORTRAIT : MSG_OVERLAY_EDIT_NEW_LANDSCAPE;
         if (ctx->can_fit && focus == 2)
            return ctx->fit_portrait ? MSG_OVERLAY_EDIT_FIT_PORTRAIT : MSG_OVERLAY_EDIT_FIT_LANDSCAPE;
         if (ctx->can_pair && focus == 2u + ctx->can_fit)
            return MSG_OVERLAY_EDIT_DUPLICATE_PAIR;
         return MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
      }
      if (ctx->confirm_page)
         return focus ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL : MSG_OVERLAY_EDIT_CONFIRM_PAGE;
      if (focus < entries)
         return ctx->picker != MSG_UNKNOWN ? ctx->picker : MSG_OVERLAY_EDIT_PAGE;
      if (overlay_canvas_page_cards(ctx) && entries == 1)
      {
         if (focus == 1)
            return ctx->fit_portrait ? MSG_OVERLAY_EDIT_FIT_PORTRAIT : MSG_OVERLAY_EDIT_FIT_LANDSCAPE;
         focus--;
      }
      focus -= entries;
      if (ctx->page_count > CANVAS_PAGE_ROWS)
      {
         if (!focus)
            return MSG_OVERLAY_EDIT_MORE_PAGES;
         focus--;
      }
      if (ctx->picker == MSG_OVERLAY_EDIT_PAIR_WITH && ctx->clear_pair && !focus)
         return MSG_OVERLAY_EDIT_CLEAR_PAIR;
      if (ctx->picker != MSG_UNKNOWN)
         return MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
      if (ctx->can_rotate && !focus--)
         return MSG_OVERLAY_EDIT_ROTATION;
      if (ctx->target && ctx->page_count > 1 && !focus--)
         return MSG_OVERLAY_EDIT_TRANSFER;
      if (ctx->can_link && !focus--)
         return MSG_OVERLAY_EDIT_LINK_PAGE;
      if (ctx->linked)
      {
         if (!focus--)
            return MSG_OVERLAY_EDIT_FOLLOW_PAGE;
         if (!focus--)
            return MSG_OVERLAY_EDIT_UNLINK_PAGE;
      }
      if (!focus--)
         return MSG_OVERLAY_EDIT_NEW_PAGE;
      if (!focus--)
         return MSG_OVERLAY_EDIT_RENAME_PAGE;
      if (!focus)
         return MSG_OVERLAY_EDIT_DUPLICATE_PAGE;
      if (focus == 1 && ctx->page_count > 1)
         return MSG_OVERLAY_EDIT_REMOVE_PAGE;
      return MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
   }
#ifdef HAVE_RQR
   if (ctx->qr_options)
   {
      if (!ctx->target)
         focus++;
      return !focus ? MSG_OVERLAY_QR_SHARE : focus == 1 ? MSG_OVERLAY_QR_SHARE_PAGE
            : focus == 2 ? MSG_OVERLAY_QR_IMPORT : MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
   }
#endif
   if (ctx->confirm_discard)
      return focus ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL : MSG_OVERLAY_EDIT_DISCARD;
   if ((ctx->trace || ctx->shape) && focus)
   {
      if (focus == 1)
         return ctx->shape ? MSG_OVERLAY_EDIT_SHAPE : MSG_OVERLAY_EDIT_TRACE;
      focus--;
   }
   if (!ctx->target)
      focus += 2;
   if (focus >= 5 && !ctx->history)
      focus++;
#ifdef HAVE_RQR
   if (config_get_ptr()->bools.qr_code_enable)
   {
      if (focus == 8)
         return MSG_OVERLAY_QR_OPTIONS;
      if (focus > 8)
         focus--;
   }
#endif
   if (focus >= 8 && (!ctx->target || !ctx->preview))
      focus++;
   if (focus >= 9 && ctx->target)
   {
      if (focus == 9)
         return ctx->multi ? MSG_OVERLAY_EDIT_ARRANGE : MSG_OVERLAY_EDIT_TOOLS;
      focus--;
   }
   if (ctx->redo && choices[focus] == MSG_OVERLAY_EDIT_UNDO)
      return MSG_OVERLAY_EDIT_REDO;
   return choices[focus];
}

/* Shared layout for drawing and hit testing. The bottom strip cancels
 * without changing the button or consuming an undo step. */
static void overlay_canvas_place_picker(unsigned dims, struct canvas_panel *p,
      const struct canvas_context *ctx, int rows)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int top = overlay_canvas_bar(h);
   int gap = MAX(0, MIN(p->row / 4, (w - p->w) / 2));
   p->x = (w - p->w) / 2;
   p->y = top + (h - top - rows * p->row) / 2;
   if (h > w)
      p->y = ctx->y > 0.5f ? top : h - rows * p->row;
   else
      p->x = ctx->x > 0.5f ? gap : w - p->w - gap;
}

static unsigned overlay_canvas_gallery_layout(unsigned dims, struct canvas_panel *p,
      const struct canvas_context *ctx)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int top = overlay_canvas_bar(h);
   unsigned cols = overlay_canvas_gallery_count(ctx) == CANVAS_SHAPE_COUNT
         ? (w > h ? 7 : 4) : 3;
   p->count = overlay_canvas_gallery_count(ctx) / cols;
   p->row = MAX(1, MIN(w / (int)cols, (h - top) / (int)(p->count + 1)));
   p->row = MIN(p->row, MAX(84, MIN(w,h) / 5));
   p->w = p->row * cols;
   overlay_canvas_place_picker(dims, p, ctx, p->count + 1);
   return cols;
}

static int overlay_canvas_tile_side(const struct canvas_panel *p)
{
   return MAX(1, p->row * 2 / 3);
}

/* Rasterize once at display size. Bound the bank's retained
 * textures on very large displays and keep small previews legible. */
static unsigned overlay_canvas_shape_resolution(unsigned dims,
      const struct canvas_context *ctx)
{
   struct canvas_panel panel;
   overlay_canvas_gallery_layout(dims, &panel, ctx);
   return MIN(384, MAX(96, overlay_canvas_tile_side(&panel)));
}

/* Keep the exact RGBA draft when switching views. Remember hue on
 * grey and saturation on black so either slider can be set first. */
static void overlay_canvas_color_sync(struct canvas_context *c)
{
   int r = c->color >> 24, g = (c->color >> 16) & 255, b = (c->color >> 8) & 255;
   int high = MAX(r, MAX(g, b));
   int range = high - MIN(r, MIN(g, b));
   c->brightness = high / 255.0f;
   if (high)
      c->saturation = (float)range / high;
   if (range)
   {
      float sector = high == r ? (float)(g - b) / range :
            high == g ? 2 + (float)(b - r) / range : 4 + (float)(r - g) / range;
      c->hue = 60 * (sector < 0 ? sector + 6 : sector);
   }
}

static uint32_t overlay_canvas_hsv_rgb(float hue, float saturation, float brightness)
{
   float sector = hue / 60;
   unsigned i = (unsigned)sector;
   float fraction = sector - i;
   unsigned high = (unsigned)(255 * brightness + 0.5f);
   unsigned low = (unsigned)(255 * brightness * (1 - saturation) + 0.5f);
   unsigned mid = (unsigned)(255 * brightness *
         (1 - saturation * ((i & 1) ? fraction : 1 - fraction)) + 0.5f);
   switch (i)
   {
      case 0: return (high << 16) | (mid << 8) | low;
      case 1: return (mid << 16) | (high << 8) | low;
      case 2: return (low << 16) | (high << 8) | mid;
      case 3: return (low << 16) | (mid << 8) | high;
      case 4: return (mid << 16) | (low << 8) | high;
      default: return (high << 16) | (low << 8) | mid;
   }
}

static unsigned overlay_canvas_color_value(const struct canvas_context *c, unsigned i)
{
   if (!c->hsv || i == 3)
      return (c->color >> (24 - 8 * i)) & 255;
   if (i == 0)
      return (unsigned)(c->hue + 0.5f) % 360;
   return (unsigned)((i == 1 ? c->saturation : c->brightness) * 100 + 0.5f);
}

static int overlay_canvas_color_max(const struct canvas_context *c, unsigned i)
{
   return !c->hsv || i == 3 ? 255 : i == 0 ? 359 : 100;
}

static void overlay_canvas_color_set(struct canvas_context *c, unsigned i, unsigned value)
{
   if (!c->hsv || i == 3)
   {
      unsigned shift = 24 - 8 * i;
      c->color = (c->color & ~(255u << shift)) | (value << shift);
      if (i != 3)
         overlay_canvas_color_sync(c);
      return;
   }
   if (!i)
      c->hue = (float)value;
   else if (i == 1)
      c->saturation = value / 100.0f;
   else
      c->brightness = value / 100.0f;
   c->color = (overlay_canvas_hsv_rgb(c->hue, c->saturation, c->brightness) << 8)
         | (c->color & 255);
}

/* A draft belongs to the picker. Only Apply writes to the editor. */
static void overlay_canvas_color_layout(unsigned dims, struct canvas_panel *p,
      const struct canvas_context *ctx)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int top = overlay_canvas_bar(h);
   p->row = MAX(1, MIN((h - top) / 6, MAX(44, MIN(w,h) / 9)));
   p->w = MIN(w, p->row * 7);
   overlay_canvas_place_picker(dims, p, ctx, 6);
}

static enum msg_hash_enums overlay_canvas_color_input(unsigned dims,
      enum menu_action action, bool down, bool dismiss, bool hover, int px, int py)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_panel p;
   unsigned hit = 7;
   bool accept = action == MENU_ACTION_OK;
   overlay_canvas_color_layout(dims, &p, ctx);
   if (px >= p.x && px < p.x + p.w / 3 && py >= p.y && py < p.y + p.row)
      hit = 6;
   else if (px >= p.x && px < p.x + p.w && py >= p.y + p.row && py < p.y + 6 * p.row)
   {
      hit = (py - p.y) / p.row - 1;
      if (hit == 4 && px >= p.x + p.w / 2)
         hit = 5;
   }
   if (down && !overlay_canvas.pressed)
   {
      overlay_canvas.choosing = hit < 7;
      if (hit < 7)
         ctx->channel = hit;
      else if (px < p.x || px >= p.x + p.w || py < p.y || py >= p.y + 6 * p.row)
         dismiss = true;
   }
   if (overlay_canvas.choosing)
   {
      if (!down)
      {
         accept = ctx->channel >= 4 && ctx->channel == hit;
         overlay_canvas.choosing = false;
      }
   }
   else if (action == MENU_ACTION_UP)
      ctx->channel = ctx->channel == 6 ? 4 : ctx->channel >= 4 ? 3 :
            ctx->channel ? ctx->channel - 1 : 6;
   else if (action == MENU_ACTION_DOWN)
      ctx->channel = ctx->channel == 6 ? 0 : ctx->channel >= 4 ? 6 : ctx->channel + 1;
   else if (hover && !down && hit < 7 && action == MENU_ACTION_NOOP)
      ctx->channel = hit;

   if (ctx->channel == 6)
   {
      if (accept || action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         ctx->hsv = !ctx->hsv;
      accept = false;
   }
   else if (ctx->channel < 4)
   {
      int limit = overlay_canvas_color_max(ctx, ctx->channel);
      int old = overlay_canvas_color_value(ctx, ctx->channel);
      int value = old;
      if (overlay_canvas.choosing)
      {
         int left = p.x + p.w / 4, span = MAX(1, p.w - p.w / 4 - p.w / 16 - 1);
         value = (MAX(0, MIN(span, px - left)) * limit + span / 2) / span;
      }
      else if (action == MENU_ACTION_LEFT)
         value = value ? value - 1 : limit == 359 ? limit : 0;
      else if (action == MENU_ACTION_RIGHT)
         value = value < limit ? value + 1 : limit == 359 ? 0 : limit;
      if (value != old)
         overlay_canvas_color_set(ctx, ctx->channel, value);
      if (accept)
      {
         ctx->channel = 4;
         accept = false;
      }
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      ctx->channel = ctx->channel == 4 ? 5 : 4;

   if (down || overlay_canvas.pressed || action != MENU_ACTION_NOOP || hover || dismiss)
      overlay_canvas.bank->refresh = true;
   overlay_canvas.pressed = down;
   if (dismiss || (accept && ctx->channel == 5))
   {
      overlay_canvas.choosing = false;
      ctx->custom = false;
      ctx->color = ctx->original_color;
      return MSG_UNKNOWN;
   }
   return accept ? ctx->tools[ctx->focus] : MSG_UNKNOWN;
}

static enum msg_hash_enums overlay_canvas_gallery_input(unsigned dims,
      enum menu_action action, bool down, bool dismiss, bool hover, int px, int py)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_panel p;
   unsigned cols = overlay_canvas_gallery_layout(dims, &p, ctx);
   unsigned count = overlay_canvas_gallery_count(ctx);
   unsigned cancel = count + (ctx->colors ? 1 : 0);
   unsigned hit = cancel + 1;
   bool accept = action == MENU_ACTION_OK;
   if (ctx->custom)
      return overlay_canvas_color_input(dims, action, down, dismiss, hover, px, py);
   if (px >= p.x && px < p.x + p.w && py >= p.y &&
         py < p.y + (int)(p.count + 1) * p.row)
   {
      unsigned row = (py - p.y) / p.row;
      hit = row == p.count ? (ctx->colors && px < p.x + p.w / 2 ? count : cancel)
            : row * cols + (px - p.x) / p.row;
   }
   if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      if (ctx->colors && ctx->tile >= count)
         ctx->tile = ctx->tile == cancel ? count : cancel;
      else
         ctx->tile = (ctx->tile + (action == MENU_ACTION_LEFT ? count - 1 : 1)) % count;
   }
   else if (action == MENU_ACTION_UP)
      ctx->tile = ctx->tile < cols ? count : ctx->tile - cols;
   else if (action == MENU_ACTION_DOWN)
      ctx->tile = ctx->tile >= count ? 0 : MIN(ctx->tile + cols, count);
   else if (down && !overlay_canvas.pressed)
   {
      dismiss |= hit > cancel;
      overlay_canvas.choosing = !dismiss;
      if (!dismiss)
         ctx->tile = hit;
   }
   else if (overlay_canvas.choosing && !down)
   {
      accept = hit == ctx->tile;
      overlay_canvas.choosing = false;
   }
   else if (hover && !down && hit <= cancel)
      ctx->tile = hit;
   overlay_canvas.pressed = down;
   if (action != MENU_ACTION_NOOP || hover || down || dismiss || accept)
      overlay_canvas.bank->refresh = true;
   if (!dismiss && accept && ctx->colors && ctx->tile == count)
   {
      ctx->custom = true;
      ctx->original_color = ctx->color;
      ctx->hsv = false;
      ctx->hue = ctx->saturation = 0;
      overlay_canvas_color_sync(ctx);
      ctx->channel = 0;
      return MSG_UNKNOWN;
   }
   if (dismiss || (accept && ctx->tile == cancel))
   {
      overlay_canvas.choosing = false;
      ctx->gallery = false;
      return MSG_UNKNOWN;
   }
   return accept ? ctx->tools[ctx->focus] : MSG_UNKNOWN;
}

static unsigned overlay_canvas_panel_hit(const struct canvas_panel *panel,
      bool cards, int x, int y)
{
   unsigned row = (y - panel->y) / panel->row;
   if (panel->group_grid && row < OVERLAY_EDITOR_GROUP_SLOTS)
      return row / 3 * 3 + (x - panel->x) * 3 / panel->w;
   if (!cards)
      return row;
   return row < 4 ? (unsigned)(x >= panel->x + panel->w / 2) : row - 2;
}

static void overlay_canvas_groups(struct canvas_context *ctx, unsigned focus)
{
   struct canvas_labels *labels = overlay_canvas_begin_labels(ctx);
   struct canvas_bank *bank = overlay_canvas.bank;
   const char *names[CANVAS_GROUP_ART];
   unsigned slot, used = 0;
   ctx->group_menu = CANVAS_GROUP_LIST;
   ctx->group_operation = MSG_UNKNOWN;
   ctx->group_mask = 0;
   for (slot = 0; slot < CANVAS_GROUP_ART; slot++)
   {
      overlay_canvas_preview_release(bank->group_art[slot]);
      bank->group_art[slot] = NULL;
   }
   memset(labels->art_index, CANVAS_GROUP_ART, sizeof(labels->art_index));
   for (slot = 0; slot < OVERLAY_EDITOR_GROUP_SLOTS; slot++)
   {
      struct overlay_group_preview *group = &labels->groups[slot];
      unsigned j;
      if (!(ctx->builtin_groups
               ? overlay_editor_builtin_preview(canvas_builtin_groups[slot].kind, group)
               : overlay_editor_group_preview(slot, group)))
         continue;
      ctx->group_mask |= 1u << slot;
      /* Repeated buttons share a raster. Never load arbitrary image
       * paths while browsing or allocate an unbounded texture set. */
      for (j = 0; j < group->count; j++)
      {
         unsigned k;
         if (!*group->art[j])
            continue;
         for (k = 0; k < used; k++)
            if (!strcmp(group->art[j], names[k]))
               break;
         if (k == CANVAS_GROUP_ART)
            continue;
         if (k == used)
         {
            names[used++] = group->art[j];
            bank->group_art[k] = overlay_canvas_make_preview(group->art[j],
                  64, 64, menu_state_get_ptr()->driver_ctx->set_texture != NULL);
         }
         labels->art_index[slot][j] = (uint8_t)k;
      }
   }
   ctx->focus = focus;
}

static enum msg_hash_enums overlay_canvas_choose(unsigned dims, enum menu_action action,
      bool down, bool right, bool hover, int px, int py)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_panel panel;
   bool cards = overlay_canvas_page_cards(ctx) && !ctx->confirm_page;
   bool accept = action == MENU_ACTION_OK;
   bool dismiss = right || action == MENU_ACTION_CANCEL || action == MENU_ACTION_SEARCH;
   if (ctx->gallery)
      return overlay_canvas_gallery_input(dims, action, down, dismiss, hover, px, py);
   overlay_canvas_panel(dims, ctx, &panel);
   if (panel.group_grid)
   {
      unsigned f = ctx->focus, cancel = OVERLAY_EDITOR_GROUP_SLOTS;
      if (action == MENU_ACTION_UP)
         ctx->focus = f == cancel ? cancel - 3 : f < 3 ? cancel : f - 3;
      else if (action == MENU_ACTION_DOWN)
         ctx->focus = f == cancel ? 0 : MIN(f + 3, cancel);
      else if (f < cancel && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT))
         ctx->focus = f / 3 * 3 + (f + (action == MENU_ACTION_RIGHT ? 1 : 2)) % 3;
   }
   else if (action == MENU_ACTION_UP)
      ctx->focus = (ctx->focus + panel.count - 1) % panel.count;
   else if (action == MENU_ACTION_DOWN)
      ctx->focus = (ctx->focus + 1) % panel.count;
   if (cards && ctx->focus < 2 && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT))
      ctx->focus = action == MENU_ACTION_RIGHT;
   if (hover && !down && !overlay_canvas.pressed && px >= panel.x
         && px < panel.x + panel.w && py >= panel.y
         && py < panel.y + ((int)panel.count + (cards ? 2 : 0)) * panel.row)
   {
      ctx->focus = overlay_canvas_panel_hit(&panel, cards, px, py);
      overlay_canvas.bank->refresh = true;
   }
   if (down && !overlay_canvas.pressed)
   {
      if (px < panel.x || px >= panel.x + panel.w || py < panel.y
            || py >= panel.y + ((int)panel.count + (cards ? 2 : 0)) * panel.row)
         dismiss = true;
      else
      {
         ctx->focus = overlay_canvas_panel_hit(&panel, cards, px, py);
         ctx->decrement = px < panel.x + panel.w / 2;
         overlay_canvas.choosing = true;
      }
   }
   /* Scrubbing is preview-only. Capture the row until lift, including
    * drags past the ends, without changing the preset or its undo stack. */
   if (!dismiss && ctx->tool_count &&
         ctx->tools[ctx->focus] == MSG_OVERLAY_EDIT_TEST_TRAVEL &&
         (overlay_canvas.choosing || accept || action == MENU_ACTION_LEFT ||
          action == MENU_ACTION_RIGHT))
   {
      unsigned value = ctx->travel;
      if (overlay_canvas.choosing)
      {
         int offset = MAX(0, MIN(px - panel.x, panel.w));
         value = down ? (unsigned)((offset * 100 + panel.w / 2) / MAX(1, panel.w)) :
               ctx->hold_position ? ctx->travel : 0;
      }
      else if (action == MENU_ACTION_LEFT)
         value = value > 5 ? value - 5 : 0;
      else if (action == MENU_ACTION_RIGHT)
         value = MIN(value + 5, 100u);
      else
         value = value ? 0 : 100;
      if (ctx->detents)
      {
         unsigned step = (ctx->travel * ctx->detents + 50) / 100;
         if (action == MENU_ACTION_LEFT && step)
            step--;
         else if (action == MENU_ACTION_RIGHT && step < ctx->detents)
            step++;
         else
            step = (value * ctx->detents + 50) / 100;
         value = (step * 100 + ctx->detents / 2) / ctx->detents;
      }
      {
         int16_t travel = (int16_t)(value * 32767 / 100);
         bool tick = overlay_v2_crossed(ctx->threshold, travel, &ctx->latched);
         if (overlay_v2_crossed(ctx->digital, travel, &ctx->digital_pressed) || tick ||
               (ctx->detents && value != ctx->travel && (down || !overlay_canvas.choosing)))
            input_driver_keypress_vibrate();
      }
      ctx->testing_travel = ctx->hold_position || (overlay_canvas.choosing ? down : value != 0);
      ctx->travel = value;
      overlay_canvas.choosing = down;
      overlay_canvas.pressed = down;
      overlay_canvas.bank->refresh = true;
      return MSG_UNKNOWN;
   }
   if (overlay_canvas.choosing)
   {
      if (down && (px < panel.x || px >= panel.x + panel.w || py < panel.y
               || !panel.row || overlay_canvas_panel_hit(&panel, cards, px, py) != ctx->focus))
         overlay_canvas.choosing = false;
      else if (!down)
         accept = true;
   }
   overlay_canvas.pressed = down;
   if (action != MENU_ACTION_NOOP || down || dismiss || accept)
      overlay_canvas.bank->refresh = true;
   /* Preview the two stable states without editing or sending game input. */
   if (!dismiss && ctx->tool_count && ctx->tools[ctx->focus] == MSG_OVERLAY_EDIT_TEST_TOGGLE &&
         (accept || action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT))
   {
      bool on = accept ? !ctx->toggle_on : action == MENU_ACTION_RIGHT;
      if (on != ctx->toggle_on)
         input_driver_keypress_vibrate();
      ctx->toggle_on = on;
      overlay_canvas.choosing = false;
      return MSG_UNKNOWN;
   }
   if (dismiss || accept)
      ctx->toggle_on = false;
   if (ctx->style && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         && ctx->focus + 1 < panel.count && ctx->tools[ctx->focus] != MSG_OVERLAY_EDIT_MATCH_TOUCH)
      accept = true;
   if (dismiss || accept)
   {
      enum msg_hash_enums choice = overlay_canvas_choice(ctx, ctx->focus);
      overlay_canvas.choosing = false;
#ifdef HAVE_RQR
      if (!dismiss && choice == MSG_OVERLAY_QR_OPTIONS)
      {
         ctx->qr_options = true;
         ctx->focus = 0;
         return MSG_UNKNOWN;
      }
#endif
      if (!dismiss && choice == MSG_OVERLAY_EDIT_TEST_STICK)
      {
         float rw, rh;
         overlay_editor_bounds(*overlay_canvas.selection, false, &ctx->x, &ctx->y, &rw, &rh);
         ctx->stick_test = true;
         overlay_canvas_stick_art(ctx, *overlay_canvas.selection);
         overlay_canvas_pair_grip(ctx, *overlay_canvas.selection);
         ctx->stick_parent = overlay_editor_group_parent(*overlay_canvas.selection);
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_GROUPS || choice == MSG_OVERLAY_EDIT_BUILTIN_GROUPS))
      {
         ctx->builtin_groups = choice == MSG_OVERLAY_EDIT_BUILTIN_GROUPS;
         overlay_canvas_groups(ctx, 0);
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_GROUP_DUPLICATE ||
            choice == MSG_OVERLAY_EDIT_GROUP_MOVE))
      {
         unsigned slot;
         ctx->group_menu = CANVAS_GROUP_LIST;
         ctx->group_operation = choice;
         ctx->focus = ctx->group_slot;
         for (slot = 0; slot < OVERLAY_EDITOR_GROUP_SLOTS; slot++)
            if (!(ctx->group_mask & (1u << slot)))
            {
               ctx->focus = slot;
               break;
            }
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_GROUP_DELETE_CONFIRM ||
            (panel.group_grid && ctx->group_operation != MSG_UNKNOWN &&
             ctx->focus < OVERLAY_EDITOR_GROUP_SLOTS)))
      {
         bool remove = choice == MSG_OVERLAY_EDIT_GROUP_DELETE_CONFIRM;
         bool copy = ctx->group_operation == MSG_OVERLAY_EDIT_GROUP_DUPLICATE;
         unsigned dst = remove ? ctx->group_slot : ctx->focus;
         if (!remove && (dst == ctx->group_slot || (copy && (ctx->group_mask & (1u << dst)))))
            return MSG_UNKNOWN;
         if (!(remove ? overlay_editor_delete_group(dst) :
                  overlay_editor_transfer_group(ctx->group_slot, dst, copy)))
         {
            const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_GROUP_DESTINATION);
            runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
         overlay_canvas_groups(ctx, dst);
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_GROUP_SLOT ||
               (choice == MSG_OVERLAY_EDIT_GROUP_EMPTY && ctx->target)))
      {
         ctx->group_slot = ctx->focus;
         ctx->group_menu = CANVAS_GROUP_ACTION;
         ctx->focus = 0;
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_GROUP_REPLACE ||
            choice == MSG_OVERLAY_EDIT_GROUP_DELETE))
      {
         ctx->group_operation = choice;
         ctx->group_menu = CANVAS_GROUP_CONFIRM;
         ctx->focus = 1;
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_ADD_CONTROL)
      {
         ctx->adding = true;
         ctx->focus = 0;
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_TRANSFER)
      {
         ctx->transfer = true;
         ctx->focus = 0;
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_COPY_PAGE || choice == MSG_OVERLAY_EDIT_MOVE_PAGE))
      {
         ctx->transfer = false;
         ctx->picker = choice == MSG_OVERLAY_EDIT_COPY_PAGE
               ? MSG_OVERLAY_EDIT_COPY_TO : MSG_OVERLAY_EDIT_MOVE_TO;
         overlay_canvas_pages(ctx, 0);
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_ROTATION)
      {
         unsigned row = 0, page;
         ctx->picker = MSG_OVERLAY_EDIT_PAIR_WITH;
         ctx->destination = overlay_editor_rotation_partner();
         if (ctx->destination < overlay_editor_page_count())
            for (page = 0; page < ctx->destination; page++)
               row += overlay_editor_rotation_candidate(page);
         overlay_canvas_pages(ctx, row / CANVAS_PAGE_ROWS * CANVAS_PAGE_ROWS);
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_NEW_PAGE)
      {
         ctx->new_page = true;
         ctx->can_fit = overlay_editor_count() > 0;
         ctx->fit_portrait = overlay_editor_aspect() >= 1.0f;
         ctx->can_pair = overlay_editor_rotation_partner() < overlay_editor_page_count();
         ctx->focus = VIDEO_SCALE_H(dims) > VIDEO_SCALE_W(dims);
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_LINK_PAGE)
      {
         unsigned row = ctx->linked ? ctx->destination - (ctx->destination > ctx->page_current) : 0;
         ctx->picker = MSG_OVERLAY_EDIT_LINK_TO;
         overlay_canvas_pages(ctx, row / CANVAS_PAGE_ROWS * CANVAS_PAGE_ROWS);
         return MSG_UNKNOWN;
      }
      if (!dismiss && (choice == MSG_OVERLAY_EDIT_PAGES || choice == MSG_OVERLAY_EDIT_MORE_PAGES))
      {
         unsigned first = ctx->pages ? ctx->page_first + CANVAS_PAGE_ROWS :
               overlay_editor_page_index() / CANVAS_PAGE_ROWS * CANVAS_PAGE_ROWS;
         overlay_canvas_pages(ctx, !ctx->pages || first < ctx->page_count ? first : 0);
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_REMOVE_PAGE)
      {
         if (overlay_editor_page_linked())
         {
            const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_PAGE_LINKED);
            runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
            return MSG_UNKNOWN;
         }
         ctx->confirm_page = true;
         ctx->focus = 1;
         return MSG_UNKNOWN;
      }
      if (!dismiss && choice == MSG_OVERLAY_EDIT_DISCARD && !ctx->confirm_discard)
      {
         /* Keep Cancel under the original bottom row in portrait. */
         ctx->confirm_discard = true;
         ctx->focus = 1;
         return MSG_UNKNOWN;
      }
      ctx->browsing_styles = false;
      ctx->open = false;
      if (!dismiss && choice != MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL &&
            choice != MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK)
         return choice;
   }
   return MSG_UNKNOWN;
}

#include "menu_overlay_save.h"

static void overlay_canvas_save(bool copy)
{
   const char *msg;
   bool ok;
   copy = copy || overlay_editor_draft();
   ok = !copy && overlay_editor_save();
   if (copy && menu_overlay_save_as())
   {
      overlay_canvas.renaming = true;
      retro_atomic_fetch_and_int(&canvas_visible, ~1);
      return;
   }
   msg = msg_hash_to_str(ok
         ? MSG_OVERLAY_EDIT_SAVING : MSG_OVERLAY_EDIT_ERROR);
   runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static int overlay_canvas_compare_bar(unsigned dims)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   /* Leave room for both images on low-resolution software menus. */
   return MAX(1, MIN(MAX(44, overlay_canvas_bar(h)), MIN(w / 7, h / 6)));
}

#ifdef HAVE_RPNG
static bool overlay_canvas_compare(unsigned index, const struct canvas_view *view,
      bool software)
{
   float x, y, rw, rh, scale;
   unsigned w, h;
   struct canvas_preview *p;
   char *candidate;
   if (!overlay_editor_bounds(index, true, &x, &y, &rw, &rh)
         || rw <= 0 || rh <= 0)
      return false;
   candidate = overlay_editor_trace_candidate(index);
   if (!candidate)
      return false;
   rw *= view->w;
   rh *= view->h;
   scale = MIN(1024.0f, MAX(view->w, view->h)) / MAX(rw, rh);
   w = MAX(1u, (unsigned)(rw * scale));
   h = MAX(1u, (unsigned)(rh * scale));
   p = overlay_canvas_make_preview(candidate, w, h, software);
   if (!p || (!p->image.pixels && !GFX_SURFACE_HANDLE(p->surface)
            && !(p->surface && p->surface->inflight)))
   {
      overlay_canvas_preview_release(p);
      free(candidate);
      return false;
   }
   overlay_canvas_stop_drag();
   overlay_canvas.candidate = candidate;
   overlay_canvas.comparison = p;
   overlay_canvas.apply = true;
   overlay_canvas.choosing = false;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
   return true;
}
#endif

#ifdef HAVE_RQR
#include "menu_overlay_qr.inc"
#endif

static void overlay_canvas_rename_done(void *userdata, const char *name)
{
   if (overlay_canvas.renaming && overlay_canvas.layers.searching)
   {
      if (name && name != overlay_canvas.layers.query)
         snprintf(overlay_canvas.layers.query, sizeof(overlay_canvas.layers.query), "%s", name);
   }
   else if (overlay_canvas.renaming && overlay_canvas.layers.open && name)
   {
      unsigned index = *overlay_canvas.selection;
      bool group = overlay_canvas.layers.naming_group;
      if (group ? overlay_editor_name_layer_group(index, name) :
            overlay_editor_rename_layer(index, name))
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      else if (*name && strcmp(name, group ? overlay_editor_layer_group_name(index) :
               overlay_editor_name(index)))
      {
         const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_LAYER_INVALID);
         runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
   }
   else if (overlay_canvas.renaming && name && *name)
   {
      struct canvas_context *ctx = &overlay_canvas.context;
      if (overlay_canvas.renaming_group)
      {
         if (!overlay_editor_rename_group(ctx->group_slot, name))
         {
            const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_GROUP_BAD_NAME);
            runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
      }
      else if (overlay_editor_rename_page(name))
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      else
      {
         const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_INVALID_PAGE_NAME);
         runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
   }
   menu_input_dialog_end();
}

/* Each target keeps its own legend, dimensions and unedited properties. */
static void overlay_canvas_draft_control(struct canvas_bank *bank,
      unsigned index, bool slot, bool software)
{
   enum msg_hash_enums prop = bank->draft_property;
   uint32_t value = bank->draft_value;
   struct overlay_v2_style style;
   char ref[96];
   if (!input_overlay_v2_style_parse(overlay_editor_art(index), &style))
      return;
   if (slot)
      input_overlay_v2_style_apply(&style, &bank->slots[value],
            overlay_editor_can_adjust(index, OVERLAY_EDIT_STROKE_WIDTH));
   else if (prop == MSG_OVERLAY_EDIT_FILL)
      style.fill = value;
   else if (prop == MSG_OVERLAY_EDIT_STROKE)
      style.stroke = value;
   else if (prop == MSG_OVERLAY_EDIT_FINISH)
      style.finish = value;
   else if (prop == MSG_OVERLAY_EDIT_GRADIENT)
      style.gradient = value;
   else if (prop == MSG_OVERLAY_EDIT_SHAPE && value < CANVAS_SHAPE_COUNT)
      snprintf(style.kind, sizeof(style.kind), "%s", canvas_shapes[value]);
   else
      return;
   if (input_overlay_v2_style_format(&style, ref, sizeof(ref)))
   {
      unsigned w = bank->planned ? bank->sprites[index].plan.size.w : 0;
      unsigned h = bank->planned ? bank->sprites[index].plan.size.h : 0;
      unsigned side = MAX(w, h);
      if (!w || !h)
         w = h = 128;
      else if (side > 192)
      {
         w = MAX(1u, w * 192 / side);
         h = MAX(1u, h * 192 / side);
      }
      bank->sprites[index].draft = overlay_canvas_make_preview(ref, w, h, software);
      bank->refresh = true;
   }
}

static void overlay_canvas_preview_choice(bool software)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_bank *bank = overlay_canvas.bank;
   enum msg_hash_enums prop;
   unsigned budget = 4;
   uint32_t value;
   unsigned index = *overlay_canvas.selection;
   bool slot = ctx->open && ctx->browsing_styles && ctx->focus + 1 < ctx->tool_count;
   if (!slot && (!ctx->gallery || (!ctx->custom && ctx->tile >= overlay_canvas_gallery_count(ctx))))
   {
      overlay_canvas_clear_drafts(bank);
      return;
   }
   prop = ctx->tools[ctx->focus];
   value = slot ? prop - MSG_OVERLAY_EDIT_SLOT_1 : ctx->custom ? ctx->color :
         ctx->colors ? canvas_palette[ctx->tile] : ctx->tile;
   if (!bank->draft || bank->draft_property != prop || bank->draft_value != value)
   {
      struct canvas_preview *active = bank->sprites[index].draft;
      /* Coalesce slider changes while a texture upload is pending. */
      if (active && active->surface && active->surface->inflight)
         return;
      overlay_canvas_clear_drafts(bank);
      bank->draft = true;
      bank->draft_property = prop;
      bank->draft_value = value;
      bank->draft_next = ctx->multi ? 0 : bank->count;
      overlay_canvas_draft_control(bank, index, slot, software);
      budget--;
   }
   /* Prioritize the active button and bound raster work for large selections.
    * Published frames retain their own references across cancel and apply. */
   while (budget && bank->draft_next < bank->count)
   {
      unsigned i = bank->draft_next++;
      if (i != index && bank->marked[i])
      {
         overlay_canvas_draft_control(bank, i, slot, software);
         budget--;
      }
   }
}

static void overlay_canvas_snap_open(void)
{
   overlay_canvas.snap_bar = true;
   overlay_canvas.snap_focus = overlay_canvas.snap + 1;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_layers_open(void);
static void overlay_canvas_navigate_open(void);
static void overlay_canvas_fit_selection(void);
/* Slot zero closes the toolbar. Keep the two center-spacing operations
 * separate from spacing the visible edges of differently sized controls. */
static const enum overlay_arrange_action canvas_align_actions[] = {
   OVERLAY_ARRANGE_LEFT, OVERLAY_ARRANGE_CENTER_X, OVERLAY_ARRANGE_RIGHT,
   OVERLAY_ARRANGE_TOP, OVERLAY_ARRANGE_CENTER_Y, OVERLAY_ARRANGE_BOTTOM,
   OVERLAY_ARRANGE_GAP_X, OVERLAY_ARRANGE_GAP_Y,
   OVERLAY_ARRANGE_SPACE_X, OVERLAY_ARRANGE_SPACE_Y
};

static void overlay_canvas_align_focus(unsigned tool)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   overlay_canvas.align_tool = tool;
   overlay_canvas.align_valid = tool && overlay_editor_arrange_preview(
         *overlay_canvas.selection, bank->marked, bank->count,
         canvas_align_actions[tool-1], bank->alignment);
   bank->refresh = true;
   overlay_canvas_publish();
}

/* Match the built-in arcade-6 and leverless RetroPad mappings. */
static const struct overlay_repeat_sequence canvas_sequences[] = {
   { 0, { NULL } },
   { 6, { "y", "x", "l", "b", "a", "r" } },
   { 8, { "y", "x", "r", "l", "b", "a", "r2", "l2" } },
   { 4, { "y", "x", "b", "a" } }
};

/* In a two-row grid, keep the same physical button order regardless of
 * which corner is anchored. Other patterns follow creation order. */
static struct overlay_repeat_sequence overlay_canvas_sequence(const struct canvas_repeat *r)
{
   struct overlay_repeat_sequence seq;
   unsigned i;
   if (r->sequence == ARRAY_SIZE(canvas_sequences))
      return r->custom;
   seq = canvas_sequences[r->sequence];
   if (r->mode == 1 && seq.count == 2*r->columns)
      for (i = 0; i < seq.count; i++)
      {
         unsigned row = i / r->columns, col = i % r->columns;
         if (r->direction == 1 || r->direction == 2)
            col = r->columns-1-col;
         if (r->direction >= 2)
            row = 1-row;
         seq.buttons[i] = canvas_sequences[r->sequence].buttons[row*r->columns+col];
      }
   return seq;
}

static unsigned overlay_canvas_repeat_slots(const struct canvas_repeat *r)
{
   return 8 + (r->mode == 1) + 2*r->can_sequence;
}

/* Positions are translations of the original selection, which remains
 * the first cell. Compute distances in units of canvas height. */
static void overlay_canvas_repeat_layout(struct canvas_repeat *r)
{
   unsigned i, cols = 1, total = r->copies + 1;
   float width = (r->right-r->left)*r->aspect, height = r->bottom-r->top;
   float gap = r->gap * 0.01f;
   float radius = 0;
   r->fits = r->members && r->members*r->copies + overlay_canvas.bank->count <= 65535;
   if (r->mode == 1)
   {
      r->columns = MIN(r->columns, total);
      cols = r->columns;
   }
   if (r->mode == 2)
      radius = (MAX(width, height)+gap)/(2*sinf(3.14159265f/total));
   for (i = 1; i < total; i++)
   {
      struct overlay_repeat_offset *o = &r->offsets[i-1];
      float x, y;
      if (r->mode == 2)
      {
         float angle = 6.28318531f*i/total;
         x = radius*(1-cosf(angle));
         y = radius*sinf(angle);
      }
      else if (r->mode == 1)
      {
         x = (width+gap)*(i%cols);
         y = (height+gap)*(i/cols);
      }
      else
      {
         x = ((r->direction & 1 ? height : width)+gap)*i;
         y = 0;
      }
      if (r->mode == 1)
      {
         if (r->direction == 1 || r->direction == 2)
            x = -x;
         if (r->direction >= 2)
            y = -y;
      }
      else
      {
         unsigned turn;
         for (turn = 0; turn < r->direction; turn++)
         {
            float tmp = x;
            x = -y;
            y = tmp;
         }
      }
      o->x = x/r->aspect;
      o->y = y;
      if (r->left+o->x < -0.00001f || r->right+o->x > 1.00001f ||
            r->top+o->y < -0.00001f || r->bottom+o->y > 1.00001f)
         r->fits = false;
   }
}

/* Expand the scratch mask once. Each parent is the first member of its group. */
static void overlay_canvas_selection_mask(struct canvas_bank *bank, unsigned index)
{
   unsigned i;
   memset(bank->modified, 0, bank->count*sizeof(*bank->modified));
   bank->modified[overlay_editor_group_parent(index)] = true;
   for (i = 0; i < bank->count; i++)
      if (bank->marked[i])
         bank->modified[overlay_editor_group_parent(i)] = true;
   for (i = 0; i < bank->count; i++)
      bank->modified[i] = bank->modified[overlay_editor_group_parent(i)];
}

static void overlay_canvas_repeat_open(unsigned index)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_repeat *r = &overlay_canvas.repeat;
   unsigned i;
   memset(r, 0, sizeof(*r));
   r->left = r->top = 400;
   r->right = r->bottom = -400;
   r->aspect = overlay_editor_aspect();
   if (!(r->aspect > 0))
      r->aspect = 1;
   overlay_canvas_selection_mask(bank, index);
   for (i = 0; i < bank->count; i++)
   {
      float x, y, w, h;
      if (!bank->modified[i])
         continue;
      if (!overlay_editor_bounds(i, true, &x, &y, &w, &h))
         return;
      r->members++;
      r->left = MIN(r->left, x-w);
      r->right = MAX(r->right, x+w);
      r->top = MIN(r->top, y-h);
      r->bottom = MAX(r->bottom, y+h);
   }
   r->can_sequence = r->members == 1 && overlay_editor_can_sequence(index);
   r->copies = r->focus = 1;
   r->columns = 2;
   r->gap = 2;
   for (i = 0; i < 4; i++)
   {
      r->direction = i;
      overlay_canvas_repeat_layout(r);
      if (r->fits)
         break;
   }
   bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_binding_open(unsigned index);
static void overlay_canvas_batch_open(struct menu_state *menu_st, unsigned index, bool listen);
#include "menu_overlay_tools.inc"

/* Test locally, without driving a core or changing the preset. */
static void overlay_canvas_test_stick(struct canvas_context *ctx, unsigned index,
      float x, float y, bool down, bool fresh, bool cancel, enum menu_action action)
{
   float cx, cy, w, h;
   bool stop = cancel || action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK ||
         action == MENU_ACTION_SEARCH;
   const struct menu_state *menu = menu_state_get_ptr();
   const int16_t *axes = menu->overlay_stick_axes[ctx->stick_right ? 1 : 0];
   unsigned button = ctx->stick.grip_button == OVERLAY_GRIP_SHOULDER
         ? (ctx->stick_right ? RETRO_DEVICE_ID_JOYPAD_R : RETRO_DEVICE_ID_JOYPAD_L)
         : (ctx->stick_right ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2);
   bool trigger = ctx->grip_label[0] && ctx->stick.grip_button != OVERLAY_GRIP_OFF &&
         (menu->legend_held[0] & (1u << button));
   bool pad = !down && !stop && (axes[0] || axes[1] || trigger);
   if (!stop && !down && !pad && !ctx->pad_active && !ctx->stick_drag &&
         !ctx->spring.x && !ctx->spring.y && action == MENU_ACTION_NOOP)
      return;
   if (!overlay_editor_bounds(index, false, &cx, &cy, &w, &h) || w <= 0 || h <= 0)
      stop = true;
   if (ctx->pad_active && !pad)
   {
      ctx->stick_x = ctx->stick_y = 0;
      ctx->grip_pressed = false;
   }
   ctx->pad_active = pad;
   if (!stop && down && fresh)
   {
      float bx, by, rw, rh;
      if (!overlay_editor_hitbox(index, &bx, &by, &rw, &rh) ||
            rw <= 0 || rh <= 0)
         stop = true;
      else
      {
         float dx = (x - bx) / rw, dy = (y - by) / rh;
         if (dx * dx + dy * dy > 1.0f)
         {
            if (overlay_canvas.lab)
               return;
            stop = true;
         }
         else
         {
            ctx->stick_drag = true;
            ctx->grip_pressed = ctx->stick_shaft && ctx->stick.grip_button != OVERLAY_GRIP_OFF &&
                  !strncmp(overlay_editor_art(index), "@shape/stick-handle", 19) &&
                  overlay_grip_hit(x-cx, y-cy, w, h);
            overlay_stick_origin((ctx->stick.floating || ctx->grip_pressed) ? 100 :
                  config_get_ptr()->uints.input_overlay_analog_recenter_zone,
                  x, y, cx, cy, w, h, &ctx->stick_origin_x, &ctx->stick_origin_y);
            ctx->stick_base_x = ctx->stick.floating ? x - cx : 0;
            ctx->stick_base_y = ctx->stick.floating ? y - cy : 0;
         }
      }
   }
   if (stop || (ctx->stick_drag && !down) || (!down && action == MENU_ACTION_INFO))
   {
      ctx->stick_drag = ctx->grip_pressed = false;
      ctx->stick_test = !stop;
      ctx->stick_base_x = ctx->stick_base_y = 0;
      ctx->stick_x = ctx->stick_y = 0;
   }
   if (ctx->stick_drag)
   {
      ctx->stick_x = (x - ctx->stick_origin_x) / (w * ctx->stick_saturation);
      ctx->stick_y = (y - ctx->stick_origin_y) / (h * ctx->stick_saturation);
   }
   else if (pad)
   {
      ctx->stick_x = MAX(-1.0f, axes[0] / 32767.0f);
      ctx->stick_y = MAX(-1.0f, axes[1] / 32767.0f);
      ctx->grip_pressed = trigger;
   }
   else if (!stop)
   {
      if (action == MENU_ACTION_LEFT)  ctx->stick_x -= 0.1f;
      if (action == MENU_ACTION_RIGHT) ctx->stick_x += 0.1f;
      if (action == MENU_ACTION_UP)    ctx->stick_y -= 0.1f;
      if (action == MENU_ACTION_DOWN)  ctx->stick_y += 0.1f;
      ctx->stick_x = MAX(-1.0f, MIN(1.0f, ctx->stick_x));
      ctx->stick_y = MAX(-1.0f, MIN(1.0f, ctx->stick_y));
   }
   ctx->stick_out_x = ctx->stick_x;
   ctx->stick_out_y = ctx->stick_y;
   overlay_stick_response(&ctx->stick, &ctx->stick_out_x, &ctx->stick_out_y);
   if (ctx->stick.haptics && overlay_stick_gate_step(&ctx->gate_state,
            ctx->stick.gate, overlay_stick_level(ctx->stick.gate,
               ctx->stick_out_x, ctx->stick_out_y), ctx->stick_out_x, ctx->stick_out_y))
      input_driver_keypress_vibrate();
   ctx->stick_dx = ctx->stick_x * ctx->stick_saturation;
   ctx->stick_dy = ctx->stick_y * ctx->stick_saturation;
   overlay_stick_limit(ctx->stick.gate, &ctx->stick_dx, &ctx->stick_dy);
   ctx->stick_dx *= stop ? 0 : w * ctx->stick.travel * 0.01f;
   ctx->stick_dy *= stop ? 0 : h * ctx->stick.travel * 0.01f;
   if (!stop && ctx->stick.spring)
      overlay_stick_spring(&ctx->stick, &ctx->spring, cpu_features_get_time_usec(),
            ctx->stick_drag || ctx->stick_x || ctx->stick_y, &ctx->stick_dx, &ctx->stick_dy);
   overlay_canvas.bank->refresh = true;
}

static bool overlay_canvas_lab_hit(const struct canvas_sprite *sprite, float x, float y);

/* Touch indices may compact when either hand lifts. Match remaining
 * contacts to the previous positions before applying the stick response. */
static float overlay_canvas_grip_distance(unsigned hand, float x, float y)
{
   const struct canvas_context *c = hand ? &overlay_canvas.twin : &overlay_canvas.context;
   float dx = x - (c->stick_drag ? overlay_canvas.last_grip_x[hand] : c->x);
   float dy = y - (c->stick_drag ? overlay_canvas.last_grip_y[hand] : c->y);
   return dx*dx + dy*dy;
}

static void overlay_canvas_test_twins(unsigned index, float x, float y,
      bool down, bool second, float x2, float y2, bool back, enum menu_action action)
{
   struct canvas_context *main_ctx = &overlay_canvas.context;
   struct canvas_context *other = &overlay_canvas.twin;
   bool swap = false;
   unsigned hand;
   if (down && second)
      swap = overlay_canvas_grip_distance(1,x,y) + overlay_canvas_grip_distance(0,x2,y2)
           < overlay_canvas_grip_distance(0,x,y) + overlay_canvas_grip_distance(1,x2,y2);
   else if (down)
      swap = main_ctx->stick_drag != other->stick_drag ? other->stick_drag :
            overlay_canvas_grip_distance(1,x,y) < overlay_canvas_grip_distance(0,x,y);
   for (hand = 0; hand < 2; hand++)
   {
      struct canvas_context *c = hand ? other : main_ctx;
      bool use_second = hand != (unsigned)swap;
      bool held = down && (!use_second || second);
      float px = use_second ? x2 : x;
      float py = use_second ? y2 : y;
      if (overlay_canvas.lab && held && !c->stick_drag)
         held = overlay_canvas_lab_hit(&overlay_canvas.bank->sprites[
               hand ? overlay_canvas.twin_index : index], px, py);
      overlay_canvas_test_stick(c, hand ? overlay_canvas.twin_index : index,
            px, py, held, !c->stick_drag, back, hand ? MENU_ACTION_NOOP : action);
      if (held && c->stick_drag)
      {
         overlay_canvas.last_grip_x[hand] = px;
         overlay_canvas.last_grip_y[hand] = py;
      }
   }
   main_ctx->stick_test = main_ctx->stick_test && other->stick_test;
}

/* Start and the context menu share the same control-specific preview. */
static enum msg_hash_enums overlay_canvas_test_action(unsigned index)
{
   if (overlay_editor_is_toggle(index))
      return MSG_OVERLAY_EDIT_TEST_TOGGLE;
   if (overlay_editor_can_adjust(index, OVERLAY_EDIT_STICK_DEADZONE))
      return MSG_OVERLAY_EDIT_TEST_STICK;
   if (overlay_editor_can_adjust(index, OVERLAY_EDIT_DIGITAL_THRESHOLD))
      return MSG_OVERLAY_EDIT_TEST_TRAVEL;
   return MSG_OVERLAY_EDIT_TEST;
}

static void overlay_canvas_quick_test(unsigned index, enum msg_hash_enums test)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   float w, h;
   overlay_canvas_stop_drag();
   overlay_canvas.test_press = false;
   overlay_canvas.choosing = false;
   memset(ctx, 0, sizeof(*ctx));
   ctx->open = ctx->target = true;
   ctx->tools[0] = test;
   ctx->tools[1] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK;
   ctx->tool_count = 2;
   ctx->quick_test = test;
   overlay_editor_bounds(index, false, &ctx->x, &ctx->y, &w, &h);
   if (test == MSG_OVERLAY_EDIT_TEST_STICK)
   {
      overlay_editor_stick(index, &ctx->stick, &ctx->stick_saturation);
      overlay_canvas_stick_art(ctx, index);
      overlay_canvas_pair_grip(ctx, index);
      ctx->stick_parent = overlay_editor_group_parent(index);
      ctx->stick_test = true;
   }
   else if (test == MSG_OVERLAY_EDIT_TEST_TRAVEL)
      overlay_canvas_style_values(ctx, index);
   else
   {
      ctx->toggle_dx = -2.0f * overlay_editor_switch_offset(index);
      overlay_editor_feel(index, &ctx->depth, &ctx->threshold, &ctx->digital);
      ctx->toggle_on = true;
   }
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static bool overlay_canvas_lab_hit(const struct canvas_sprite *sprite, float x, float y)
{
   const float *b = sprite->lab_box;
   float dx, dy;
   if (b[2] <= 0 || b[3] <= 0 || x < 0 || x > 1 || y < 0 || y > 1)
      return false;
   dx = (x - b[0]) / b[2];
   dy = (y - b[1]) / b[3];
   return sprite->lab_radial ? dx * dx + dy * dy <= 1.0f
         : fabsf(dx) <= 1.0f && fabsf(dy) <= 1.0f;
}

static unsigned overlay_canvas_lab_buttons(const struct canvas_sprite *sprite, float x, float y)
{
   const struct overlay_lab_binding *binding = &sprite->lab_binding;
   const float *b = binding->bounds;
   unsigned dirs = 0, buttons = 0, i;
   if (!overlay_canvas_lab_hit(sprite, x, y))
      return 0;
   x = (x - b[0]) / b[2];
   y = (y - b[1]) / b[3];
   if (binding->method != OVERLAY_CONTACT_METHOD_AREA)
      dirs = overlay_vector_dirs(x, y, binding->low, binding->high);
   /* Menu pointers report the contact centre only. */
   if (binding->method != OVERLAY_CONTACT_METHOD_VECTOR)
      dirs |= overlay_contact_fourway(x, y);
   for (i = 0; i < 4; i++)
      if (dirs & (1u << i))
         buttons |= binding->directions[i];
   return buttons;
}

/* Only follow a reciprocal rotation link. Independent controller
 * variants can share an orientation and must never be guessed by index. */
static bool overlay_canvas_rotate_page(struct menu_state *menu_st)
{
   unsigned page = overlay_editor_rotation_partner();
   if (page >= overlay_editor_page_count() || !overlay_editor_select_page(page))
      return false;
   if (overlay_canvas.trial)
   {
      menu_st->overlay_canvas_action = MSG_OZONE_LAYOUT_TRY;
      menu_overlay_canvas_open(overlay_canvas.selection);
   }
   else
      overlay_canvas_inserted(menu_st, 0, true);
   return true;
}

static void overlay_canvas_cycle_background(void)
{
   /* Dark -> light -> game (when available) -> dark. */
   if (overlay_canvas.game)
      overlay_canvas.game = false;
   else if (overlay_canvas.light)
   {
      overlay_canvas.light = false;
      overlay_canvas.game = overlay_canvas.game_available && !overlay_canvas.trial;
   }
   else
      overlay_canvas.light = true;
}

/* Snap the moving control centre (spacing) or outer edge (resize). */
static float overlay_canvas_grip_snap(bool horizontal, bool edge,
      float position, int pixels)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   float best = (float)overlay_canvas_radius() / pixels, target = -1;
   unsigned i;
   overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
   if (overlay_canvas.snap == 2)
      target = overlay_canvas_grid_point(position);
   else if (overlay_canvas.snap == 1)
      for (i = 0; i <= bank->count; i++)
      {
         float x = 0.5f, y = 0.5f, w = 0.5f, h = 0.5f, candidate;
         if (i < bank->count)
         {
            if (bank->marked[i] || !*overlay_editor_art(i) ||
                  !overlay_editor_bounds(i, true, &x, &y, &w, &h))
               continue;
            x += overlay_editor_switch_offset(i);
         }
         candidate = horizontal ? x : y;
         if (edge)
            candidate += horizontal ? w : h;
         if (fabsf(position - candidate) < best)
         {
            target = candidate;
            best = fabsf(position - candidate);
         }
      }
   if (target < 0 || target > 1)
      return position;
   if (horizontal)
      overlay_canvas.guide_x = target;
   else
      overlay_canvas.guide_y = target;
   return target;
}

static bool overlay_canvas_grip_input(struct menu_state *menu_st,
      const struct canvas_view *view, unsigned dims, int x, int y,
      bool down, bool cancel)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   enum canvas_grip grip = overlay_canvas.grip;
   unsigned first, total;
   bool changed = false;
   int dx, dy, step;
   if (!grip)
   {
      struct canvas_handles p;
      struct canvas_group_box screen = overlay_canvas_screen_group(
            &bank->group, &overlay_canvas.camera);
      if (!down || cancel || overlay_canvas.pressed ||
            !overlay_canvas_handles(view, &screen, &p))
         return false;
      for (grip = GRIP_TURN; grip < GRIP_COUNT;
            grip = (enum canvas_grip)(grip + 1))
         if ((bank->group.mask & (1u << grip)) &&
               abs(x - p.x[grip]) <= p.radius && abs(y - p.y[grip]) <= p.radius)
            break;
      if (grip == GRIP_COUNT)
         return false;
      overlay_canvas.grip = grip;
      overlay_canvas.grip_step = p.radius;
      overlay_canvas.grip_width = bank->group.r - bank->group.l;
      overlay_canvas.grip_height = bank->group.b - bank->group.t;
      if (grip == GRIP_X)
         overlay_canvas.grip_width = bank->group.last_x - bank->group.first_x;
      if (grip == GRIP_Y)
         overlay_canvas.grip_height = bank->group.last_y - bank->group.first_y;
      overlay_canvas.grip_scale = 1;
      overlay_canvas.grip_x = x;
      overlay_canvas.grip_y = y;
      overlay_canvas.touching = false;
   }
   overlay_canvas.pressed = down;
   dx = x - overlay_canvas.grip_x;
   dy = y - overlay_canvas.grip_y;
   step = overlay_canvas.grip_step;
   if (cancel || dims != overlay_canvas.press_dims ||
         (grip == GRIP_TURN && down && (abs(dx) > step || abs(dy) > step)))
      overlay_canvas_stop_drag();
   else if (!down)
   {
      if (grip == GRIP_TURN)
         changed = overlay_editor_arrange(*overlay_canvas.selection, bank->marked,
               bank->count, OVERLAY_ARRANGE_TURN_RIGHT, &first, &total);
      overlay_canvas_stop_drag();
   }
   else if (grip == GRIP_SIZE)
   {
      /* Project motion onto the original diagonal. Use the press position
       * rather than the padded handle so a stationary pointer never drifts. */
      float w = overlay_canvas.grip_width, h = overlay_canvas.grip_height;
      float zoom = overlay_canvas.camera.scale;
      float pw = w * (view->w - 1) * zoom, ph = h * (view->h - 1) * zoom;
      float l = bank->group.l, t = bank->group.t;
      if (pw > 0 && ph > 0 && (overlay_canvas.gesture || abs(dx) + abs(dy) >= 2))
      {
         float scale = 1 + (dx*pw + dy*ph) / (pw*pw + ph*ph);
         /* Leave room for descriptor rounding at the page boundary. */
         float limit = MIN((0.99999f-l) / w, (0.99999f-t) / h);
         float origin = pw >= ph ? l : t;
         float span = pw >= ph ? w : h;
         float target = overlay_canvas_grip_snap(pw >= ph, true,
               origin + span*scale, (int)(zoom * (pw >= ph ? view->w : view->h)));
         scale = MAX(MIN(1.0f, 12.0f / MIN(pw, ph)), MIN(limit, (target-origin)/span));
         if (fabsf(origin + span*scale - target) > 0.0001f)
            overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
         if (fabsf(scale - overlay_canvas.grip_scale) > 0.00001f)
         {
            if (!overlay_canvas.gesture)
            {
               overlay_editor_begin_gesture();
               overlay_canvas.gesture = true;
            }
            changed = overlay_editor_scale_selection(*overlay_canvas.selection,
                  bank->marked, bank->count, scale / overlay_canvas.grip_scale);
            if (changed)
               overlay_canvas.grip_scale = scale;
            else
               overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
         }
      }
   }
   else if (grip != GRIP_TURN)
   {
      bool horizontal = grip == GRIP_X;
      int distance = horizontal ? dx : dy;
      int pixels = (int)(overlay_canvas.camera.scale *
            ((horizontal ? view->w : view->h) - 1));
      float span = horizontal ? overlay_canvas.grip_width : overlay_canvas.grip_height;
      float origin = horizontal ? bank->group.first_x : bank->group.first_y;
      if (span > 0 && (overlay_canvas.gesture || abs(distance) >= 2))
      {
         float target = overlay_canvas_grip_snap(horizontal, false,
               origin + span + (float)distance / pixels, pixels);
         float scale = MAX(MIN(1.0f, 4.0f / (pixels*span)), (target-origin)/span);
         if (fabsf(origin + span*scale - target) > 0.0001f)
            overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
         if (fabsf(scale - overlay_canvas.grip_scale) > 0.00001f)
         {
            if (!overlay_canvas.gesture)
            {
               overlay_editor_begin_gesture();
               overlay_canvas.gesture = true;
            }
            changed = overlay_editor_space_selection(*overlay_canvas.selection,
                  bank->marked, bank->count, horizontal, scale / overlay_canvas.grip_scale);
            if (changed)
               overlay_canvas.grip_scale = scale;
            else
               overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
         }
      }
   }
   if (changed)
   {
      bank->geometry_revision++;
      if (grip == GRIP_SIZE)
         bank->planned = false;
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   }
   bank->refresh = true;
   overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
   overlay_canvas_resize_preview(view, menu_st->driver_ctx->set_texture != NULL);
   overlay_canvas_publish();
   return true;
}

static void overlay_canvas_camera_clamp(void)
{
   struct canvas_camera *cam = &overlay_canvas.camera;
   cam->x = MAX(0.0f, MIN(cam->scale - 1, cam->x));
   cam->y = MAX(0.0f, MIN(cam->scale - 1, cam->y));
}

static void overlay_canvas_zoom(float scale)
{
   struct canvas_camera *cam = &overlay_canvas.camera;
   float x = 0.5f, y = 0.5f;
   overlay_canvas_unproject(&x, &y);
   if (cam->scale == 1 && scale > 1)
   {
      float w, h;
      struct canvas_group_box *g = &overlay_canvas.bank->group;
      if (g->mask)
      {
         x = (g->l + g->r) / 2;
         y = (g->t + g->b) / 2;
      }
      else if (!overlay_canvas.bank->empty_box &&
            *overlay_canvas.selection < overlay_canvas.bank->count)
         overlay_editor_bounds(*overlay_canvas.selection, true, &x, &y, &w, &h);
   }
   cam->scale = MAX(1.0f, MIN(4.0f, scale));
   cam->x = x * cam->scale - 0.5f;
   cam->y = y * cam->scale - 0.5f;
   overlay_canvas_camera_clamp();
}

/* Bound the actual marked controls, including locked selections that
 * deliberately have no transform handles. Leave room around the edges. */
static void overlay_canvas_fit_selection(void)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_camera *cam = &overlay_canvas.camera;
   float l = 2, t = 2, r = -1, b = -1;
   unsigned i;
   for (i = 0; i < bank->count; i++)
   {
      float x, y, w, h;
      if (bank->marked_count > 1 ? !bank->marked[i] :
            bank->empty_box || i != *overlay_canvas.selection)
         continue;
      if (!overlay_editor_bounds(i, true, &x, &y, &w, &h))
         continue;
      x += overlay_editor_switch_offset(i);
      l = MIN(l, x-w);
      t = MIN(t, y-h);
      r = MAX(r, x+w);
      b = MAX(b, y+h);
   }
   if (r <= l || b <= t)
      overlay_canvas_zoom(1);
   else
   {
      float center = 0.5f;
      cam->scale = MAX(1.0f, MIN(4.0f, 0.8f / MAX(r-l, b-t)));
      if (overlay_canvas.navigating && overlay_canvas_map_size())
      {
         /* Reserve a strip on the overview side when the centered
          * selection would overlap its corner. */
         float inset = overlay_canvas_map_size() * 0.01f + 0.04f;
         if ((r-l)*cam->scale > 1-2*inset && (b-t)*cam->scale > 1-2*inset)
         {
            cam->scale = MAX(1.0f, MIN(cam->scale, (0.95f-inset)/(r-l)));
            center += (overlay_canvas_map_corner() >= 2 ? 1 : -1) *
                  (inset - 0.05f) * 0.5f;
         }
      }
      cam->x = (l+r)*0.5f * cam->scale - center;
      cam->y = (t+b)*0.5f * cam->scale - 0.5f;
      overlay_canvas_camera_clamp();
   }
   bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_navigate_open(void)
{
   overlay_canvas.map_settings = overlay_canvas.pan_tap = false;
   overlay_canvas.pan_last = overlay_canvas.tap_time = 0;
   overlay_canvas.snap_bar = false;
   overlay_canvas.navigating = true;
   overlay_canvas.panning = false;
   if (overlay_canvas.camera.scale == 1)
      overlay_canvas_zoom(2);
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

struct canvas_map
{
   int x, y, w, h;
};

static bool overlay_canvas_map(const struct canvas_view *view, struct canvas_map *m,
      unsigned size, unsigned corner)
{
   int gap = MAX(4, view->bar / 5);
   m->w = view->w * size / 100;
   m->h = view->h * size / 100;
   m->x = view->x + (corner >= 2 ? gap : view->w - gap - m->w);
   m->y = view->y + (corner == 1 || corner == 2 ? view->h - gap - m->h : gap);
   return m->w >= 40 && m->h >= 32 &&
         m->w + 2*gap <= view->w && m->h + 2*gap <= view->h;
}

/* Hold the page point under the initial midpoint as the fingers move.
 * Wait for both contacts to lift before permitting another edit. */
static bool overlay_canvas_camera_input(struct menu_state *menu_st,
      const struct canvas_view *view, unsigned dims, int x, int y, bool down)
{
   struct canvas_camera *cam = &overlay_canvas.camera;
   unsigned flags = menu_st->input_pointer_hw_state.flags;
   bool pair = down && overlay_canvas.second_down &&
         menu_st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
   bool up = (flags & MENU_INP_PTR_FLG_PRESS_UP) != 0;
   bool wheel_down = (flags & MENU_INP_PTR_FLG_PRESS_DOWN) != 0;
   if (!overlay_canvas_camera_enabled() || view->w < 1 || view->h < 1)
      return false;
   if (overlay_canvas.pinching || pair)
   {
      if (!down)
         overlay_canvas.pinching = false;
      else if (!pair || (overlay_canvas.pinching && overlay_canvas.pinch_dims != dims))
         overlay_canvas.pinch_distance = 0;
      else
      {
         float sx = VIDEO_POS_X(overlay_canvas.second_pos);
         float sy = VIDEO_POS_Y(overlay_canvas.second_pos);
         float dx = sx - x, dy = sy - y;
         float distance = sqrtf(dx*dx + dy*dy);
         float mx = ((x + sx)*0.5f - view->x) / view->w;
         float my = ((y + sy)*0.5f - view->y) / view->h;
         if (!overlay_canvas.pinching)
         {
            overlay_canvas_stop_drag();
            overlay_canvas.panning = overlay_canvas.map_drag = false;
            overlay_canvas.marquee = false;
            overlay_canvas.tap_time = 0;
            overlay_canvas.pinching = true;
            overlay_canvas.pinch_dims = dims;
            overlay_canvas.pinch_distance = MAX(8.0f, distance);
            overlay_canvas.pinch_scale = cam->scale;
            overlay_canvas.pinch_x = (mx + cam->x) / cam->scale;
            overlay_canvas.pinch_y = (my + cam->y) / cam->scale;
         }
         else if (overlay_canvas.pinch_distance > 0)
         {
            float scale = overlay_canvas.pinch_scale * distance / overlay_canvas.pinch_distance;
            cam->scale = MAX(1.0f, MIN(4.0f, scale));
            cam->x = overlay_canvas.pinch_x * cam->scale - mx;
            cam->y = overlay_canvas.pinch_y * cam->scale - my;
         }
      }
      overlay_canvas.pressed = down;
   }
   else if (up != wheel_down && !down && !overlay_canvas.pressed &&
         menu_st->input_state.pointer.type == MENU_POINTER_MOUSE &&
         x >= view->x && x < view->x + view->w &&
         y >= view->y && y < view->y + view->h)
   {
      float px = (float)(x-view->x) / view->w;
      float py = (float)(y-view->y) / view->h;
      float scale = cam->scale + (up ? 0.5f : -0.5f);
      float ratio = MAX(1.0f, MIN(4.0f, scale)) / cam->scale;
      cam->x = (cam->x + px) * ratio - px;
      cam->y = (cam->y + py) * ratio - py;
      cam->scale = MAX(1.0f, MIN(4.0f, scale));
   }
   else
      return false;
   overlay_canvas.pan_last = 0;
   overlay_canvas.pan_tap = false;
   overlay_canvas_camera_clamp();
   overlay_canvas.bank->refresh = true;
   overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
   overlay_canvas_resize_preview(view, menu_st->driver_ctx->set_texture != NULL);
   overlay_canvas_publish();
   return true;
}

static void overlay_canvas_map_input(enum menu_action action, bool press,
      bool right, int x, int y, int width, int bar)
{
   unsigned focus = overlay_canvas.map_focus;
   settings_t *settings = config_get_ptr();
   if (right || action == MENU_ACTION_CANCEL || (press && y >= bar))
      overlay_canvas.map_settings = false;
   else if (press || action == MENU_ACTION_OK)
   {
      if (press)
         focus = x * 3 / width;
      if (!focus)
         overlay_canvas.map_settings = false;
      else if (focus == 1)
      {
         unsigned size = overlay_canvas_map_size();
         settings->uints.input_overlay_editor_map_size =
               size == 15 ? 20 : size == 20 ? 30 : size == 30 ? 0 : 15;
      }
      else
         settings->uints.input_overlay_editor_map_corner =
               (overlay_canvas_map_corner() + 1) % 4;
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      focus = (focus + (action == MENU_ACTION_LEFT ? 2 : 1)) % 3;
   overlay_canvas.map_focus = focus;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_navigate_input(enum menu_action action,
      bool down, bool right, int x, int y, int width, const struct canvas_view *view)
{
   struct canvas_camera *cam = &overlay_canvas.camera;
   bool press = down && !overlay_canvas.pressed;
   int tool = press && y < view->bar ? x * 6 / width : -1;
   retro_time_t now = menu_state_get_ptr()->current_time_us;
   int slop = MAX(6, view->bar / 3);
   struct canvas_map map;
   bool has_map = overlay_canvas_map(view, &map,
         overlay_canvas_map_size(), overlay_canvas_map_corner());
   if (overlay_canvas.map_settings)
   {
      overlay_canvas.pressed = down;
      overlay_canvas_map_input(action, press, right, x, y, width, view->bar);
      return;
   }
   if (press)
      overlay_canvas.map_drag = has_map && x >= map.x && x < map.x + map.w &&
            y >= map.y && y < map.y + map.h;
   overlay_canvas.pressed = down;
   if (tool >= 0 || overlay_canvas.map_drag || action != MENU_ACTION_NOOP)
   {
      overlay_canvas.pan_last = 0;
      overlay_canvas.pan_tap = false;
   }
   if (right || action == MENU_ACTION_CANCEL || tool == 0)
      overlay_canvas.navigating = false;
   else if (tool == 1 || action == MENU_ACTION_SCROLL_DOWN)
      overlay_canvas_zoom(cam->scale - 0.5f);
   else if (tool == 2 || action == MENU_ACTION_START)
      overlay_canvas_zoom(1);
   else if (tool == 3 || action == MENU_ACTION_SCROLL_UP)
      overlay_canvas_zoom(cam->scale + 0.5f);
   else if (tool == 4 || action == MENU_ACTION_INFO)
      overlay_canvas_fit_selection();
   else if (tool == 5 || action == MENU_ACTION_SEARCH)
   {
      overlay_canvas.map_settings = true;
      overlay_canvas.map_focus = 1;
   }
   else if (down && overlay_canvas.map_drag && has_map)
   {
      cam->x = (float)(x-map.x) / map.w * cam->scale - 0.5f;
      cam->y = (float)(y-map.y) / map.h * cam->scale - 0.5f;
   }
   else if (press)
   {
      overlay_canvas.panning = true;
      overlay_canvas.pan_tap = x >= view->x && x < view->x + view->w &&
            y >= view->y && y < view->y + view->h;
      overlay_canvas.pan_start = now;
      overlay_canvas.pan_start_x = x;
      overlay_canvas.pan_start_y = y;
   }
   else if (down && overlay_canvas.panning)
   {
      int px = overlay_canvas.pan_x, py = overlay_canvas.pan_y;
      if (overlay_canvas.pan_tap)
      {
         px = overlay_canvas.pan_start_x;
         py = overlay_canvas.pan_start_y;
         if (abs(px-x) > slop || abs(py-y) > slop)
         {
            overlay_canvas.pan_tap = false;
            overlay_canvas.pan_last = 0;
         }
      }
      if (!overlay_canvas.pan_tap)
      {
         cam->x += (float)(px - x) / view->w;
         cam->y += (float)(py - y) / view->h;
      }
   }
   else if (!down && overlay_canvas.panning && overlay_canvas.pan_tap)
   {
      int px = overlay_canvas.pan_start_x, py = overlay_canvas.pan_start_y;
      if (now - overlay_canvas.pan_start > 350000)
         overlay_canvas.pan_last = 0;
      else if (overlay_canvas.pan_last && now > overlay_canvas.pan_last &&
            now - overlay_canvas.pan_last <= 350000 &&
            abs(px-overlay_canvas.pan_last_x) <= slop &&
            abs(py-overlay_canvas.pan_last_y) <= slop)
      {
         float fx = (float)(px-view->x) / view->w;
         float fy = (float)(py-view->y) / view->h;
         float scale = cam->scale >= 4 ? 1 : MIN(4.0f, cam->scale*2);
         cam->x = (cam->x + fx) * scale / cam->scale - fx;
         cam->y = (cam->y + fy) * scale / cam->scale - fy;
         cam->scale = scale;
         overlay_canvas.pan_last = 0;
      }
      else
      {
         overlay_canvas.pan_last = now;
         overlay_canvas.pan_last_x = px;
         overlay_canvas.pan_last_y = py;
      }
      overlay_canvas.pan_tap = false;
   }
   else if (!down)
   {
      if (action == MENU_ACTION_LEFT) cam->x -= 0.08f;
      if (action == MENU_ACTION_RIGHT) cam->x += 0.08f;
      if (action == MENU_ACTION_UP) cam->y -= 0.08f;
      if (action == MENU_ACTION_DOWN) cam->y += 0.08f;
      if (action == MENU_ACTION_OK)
         overlay_canvas_zoom(cam->scale >= 4 ? 1 : cam->scale + 0.5f);
   }
   if (!down || !overlay_canvas.navigating)
      overlay_canvas.panning = overlay_canvas.map_drag = false;
   overlay_canvas.pan_x = x;
   overlay_canvas.pan_y = y;
   overlay_canvas_camera_clamp();
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static bool overlay_canvas_filtered(const struct canvas_layers *l)
{
   return l->filter || *l->query;
}

static bool overlay_canvas_matches(const struct canvas_layers *l, unsigned id)
{
   char binding[128];
   unsigned type;
   overlay_editor_value(id, OVERLAY_EDIT_BINDING, binding, sizeof(binding));
   type = !*binding || !strcmp(binding, "nul") ? 4 :
         !strncmp(binding, "analog_", 7) ? 2 :
         (!strcmp(binding, "dpad_area") || !strcmp(binding, "abxy_area")) ? 3 : 1;
   if (l->filter && type != l->filter)
      return false;
   return !*l->query || compat_strcasestr(binding, l->query) ||
         compat_strcasestr(overlay_editor_name(id), l->query) ||
         compat_strcasestr(overlay_editor_layer_group_name(id), l->query);
}

static bool overlay_canvas_layers_index(void)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_layers *l = &overlay_canvas.layers;
   struct canvas_layer_index *index = bank->layer_index;
   unsigned i, selected = *overlay_canvas.selection;
   if (!index)
   {
      index = (struct canvas_layer_index*)calloc(bank->count, sizeof(*index));
      if (!index)
         return false;
      bank->layer_index = index;
      for (i = 0; i < bank->count; i++)
      {
         index[i].parent = overlay_editor_group_parent(i);
         index[index[i].parent].count++;
      }
   }
   if (!overlay_canvas_filtered(l) && index[index[selected].parent].folded)
      index[index[selected].parent].folded = selected+1;
   l->row = l->total = 0;
   for (i = bank->count; i > 0; i--)
   {
      unsigned id = i-1;
      unsigned folded = index[index[id].parent].folded;
      if (overlay_canvas_filtered(l))
      {
         if (!overlay_canvas_matches(l, id))
            continue;
      }
      else if (folded && folded != id+1)
         continue;
      if (id == selected)
         l->row = l->total;
      index[l->total++].id = id;
   }
   if (l->total)
      *overlay_canvas.selection = index[l->row].id;
   return true;
}

/* Snapshot only the visible rows for the render thread. */
static void overlay_canvas_layers_refresh(void)
{
   struct canvas_layers *l = &overlay_canvas.layers;
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_layer_index *index = bank->layer_index;
   unsigned i;
   unsigned parent = index[*overlay_canvas.selection].parent;
   l->selected_count = bank->marked_count;
   l->all_hidden = l->all_locked = true;
   if (l->selected_count || index[parent].folded)
   {
      for (i = 0; i < bank->count; i++)
         index[i].checked = 0;
      for (i = 0; i < bank->count; i++)
         if (l->selected_count ? bank->marked[i] : index[i].parent == parent)
         {
            index[index[i].parent].checked++;
            l->all_hidden = l->all_hidden && overlay_editor_hidden(i);
            l->all_locked = l->all_locked && overlay_editor_locked(i);
         }
   }
   if (!l->dragging)
   {
      if (l->row < l->first)
         l->first = l->row;
      else if (l->row >= l->first + CANVAS_LAYER_ROWS)
         l->first = l->row + 1 - CANVAS_LAYER_ROWS;
   }
   l->first = MIN(l->first, l->total > CANVAS_LAYER_ROWS ? l->total-CANVAS_LAYER_ROWS : 0);
   for (i = 0; i < CANVAS_LAYER_ROWS && l->first + i < l->total; i++)
   {
      unsigned id = index[l->first+i].id;
      struct canvas_layer_index *group = &index[index[id].parent];
      bool folded = group->folded && !overlay_canvas_filtered(l);
      const char *name = folded ? overlay_editor_layer_group_name(id) : "";
      l->ids[i] = id;
      l->members[i] = group->count;
      l->folded[i] = folded;
      l->checks[i] = !l->selected_count ? 0 :
            folded ? group->checked : (unsigned)bank->marked[id];
      snprintf(l->names[i], sizeof(l->names[i]), "%s", *name ? name : overlay_editor_name(id));
      l->locked[i] = overlay_editor_locked(id);
   }
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_layers_open(void)
{
   struct canvas_layers *l = &overlay_canvas.layers;
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned n = bank->count;
   float x, y, w, h;
   if (!n)
      return;
   if (*overlay_canvas.selection >= n)
      *overlay_canvas.selection = n - 1;
   l->filter = 0;
   l->query[0] = 0;
   l->searching = l->isolate = false;
   if (!overlay_canvas_layers_index())
      return;
   overlay_canvas.snap_bar = false;
   if (bank->marked_count < 2)
      overlay_canvas_unmark(bank);
   l->open = true;
   l->tracking = l->dragging = false;
   l->action = 0;
   l->first = l->row / CANVAS_LAYER_ROWS * CANVAS_LAYER_ROWS;
   l->left = overlay_editor_bounds(*overlay_canvas.selection, true, &x, &y, &w, &h)
         && x*overlay_canvas.camera.scale - overlay_canvas.camera.x > 0.5f;
   overlay_canvas_layers_refresh();
}

struct canvas_layer_panel { int x, w, bar, row, bottom; };

static void overlay_canvas_layer_layout(unsigned dims, bool left, struct canvas_layer_panel *p)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   p->w = MIN(w, MAX(320, w*2/5));
   p->x = left ? 0 : w - p->w;
   p->bar = overlay_canvas_bar(h);
   p->row = MAX(1, (h - p->bar) / (CANVAS_LAYER_ROWS + 3));
   p->bottom = p->bar + CANVAS_LAYER_ROWS*p->row;
}

static void overlay_canvas_layer_check(unsigned id)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   struct canvas_layer_index *index = bank->layer_index;
   unsigned i, parent = index[id].parent;
   bool group = index[parent].folded && !overlay_canvas_filtered(&overlay_canvas.layers);
   bool check = group ? !bank->marked_count || index[parent].checked < index[parent].count :
         !bank->marked[id];
   for (i = 0; i < bank->count; i++)
      if ((group ? index[i].parent == parent : i == id) && bank->marked[i] != check)
      {
         bank->marked[i] = check;
         if (check)
            bank->marked_count++;
         else
            bank->marked_count--;
      }
   overlay_canvas.layers.action = 0;
}

static void overlay_canvas_layers_input(struct menu_state *menu_st, unsigned dims,
      enum menu_action action, bool down, bool right, int x, int y)
{
   struct canvas_layers *l = &overlay_canvas.layers;
   struct canvas_layer_panel p;
   unsigned n = overlay_canvas.bank->count, id = *overlay_canvas.selection;
   struct canvas_layer_index *index = overlay_canvas.bank->layer_index;
   unsigned row = l->row;
   struct canvas_bank *bank = overlay_canvas.bank;
   bool check = action == MENU_ACTION_SCAN;
   bool bulk = bank->marked_count > 0;
   bool filtered = overlay_canvas_filtered(l);
   unsigned actions = bulk ? 4 : 6;
   bool drop = false, release = l->tracking && !down;
   bool press = down && !overlay_canvas.pressed;
   bool apply = !down && action == MENU_ACTION_OK;
   bool close = right || action == MENU_ACTION_CANCEL;
   int page = 0;
   overlay_canvas.pressed = down;
   overlay_canvas_layer_layout(dims, l->left, &p);
   x -= p.x;
   if (l->tracking)
   {
      apply = false;
      if (close || dims != overlay_canvas.press_dims)
      {
         l->tracking = l->dragging = false;
         overlay_canvas_layers_refresh();
         return;
      }
      if (!down)
      {
         /* A touch release can report (0,0). Use the last held target. */
         drop = l->dragging && l->target < l->total && l->target != row;
         l->tracking = l->dragging = false;
      }
      else
      {
         if (abs(y-l->start_y) >= MAX(5, p.row/5))
            l->dragging = true;
         if (l->dragging)
         {
            l->target = l->total;
            if (x >= 0 && x < p.w && y >= p.bar && y < p.bottom)
            {
               if (menu_st->current_time_us >= l->scroll_time)
               {
                  if (y < p.bar+p.row/3 && l->first)
                     l->first--;
                  else if (y >= p.bottom-p.row/3 && l->first+CANVAS_LAYER_ROWS < l->total)
                     l->first++;
                  l->scroll_time = menu_st->current_time_us + 250000;
               }
               l->target = MIN(l->total-1, l->first + (unsigned)((y-p.bar)/p.row));
               /* Show the insertion edge of the entire destination group.
                * Dropping onto another member of the source is a no-op. */
               if (index[index[l->target].id].parent == index[id].parent)
                  l->target = row;
               else
               {
                  unsigned parent = index[index[l->target].id].parent;
                  if (l->target > row)
                     while (l->target+1 < l->total &&
                           index[index[l->target+1].id].parent == parent)
                        l->target++;
                  else
                     while (l->target && index[index[l->target-1].id].parent == parent)
                        l->target--;
               }
            }
            overlay_canvas_layers_refresh();
         }
         return;
      }
   }
   else if (press)
   {
      apply = false;
      if (x < 0 || x >= p.w || y < 0)
         close = true;
      else if (y < p.bar)
      {
         if (x < p.w/4)
            close = true;
         else if (x >= p.w*3/4)
            page = x < p.w*7/8 ? -1 : 1;
      }
      else if (y < p.bottom)
      {
         unsigned target = l->first + (y-p.bar)/p.row;
         if (target < l->total)
         {
            row = target;
            overlay_canvas.press_dims = dims;
            l->start_y = y;
            check = x >= p.w*5/6;
            l->tracking = !check && !bulk && !filtered;
            l->scroll_time = menu_st->current_time_us + 400000;
         }
      }
      else if (y >= p.bottom + 2*p.row)
         action = x < p.w/3 ? MENU_ACTION_SEARCH :
               x < 2*p.w/3 ? MENU_ACTION_INFO : MENU_ACTION_START;
      else
      {
         unsigned cols = actions / 2;
         l->action = MIN(cols-1, (unsigned)x*cols/p.w) + (y >= p.bottom+p.row ? cols : 0);
         apply = true;
      }
   }
   else if (action == MENU_ACTION_UP && row)
      row--;
   else if (action == MENU_ACTION_DOWN && row+1 < l->total)
      row++;
   else if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
      page = action == MENU_ACTION_SCROLL_UP ? -1 : 1;
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      l->action = (l->action + (action == MENU_ACTION_LEFT ? actions-1 : 1)) % actions;
   if (page)
      row = (unsigned)MAX(0, MIN((int)l->total-1, (int)row + page*CANVAS_LAYER_ROWS));
   l->row = row;
   if (l->total)
      *overlay_canvas.selection = id = index[row].id;
   if (close)
   {
      if (bulk && !bank->marked[id])
      {
         unsigned i;
         for (i = 0; i < n; i++)
            if (bank->marked[i])
            {
               *overlay_canvas.selection = i;
               break;
            }
      }
      if (bank->marked_count == 1)
         overlay_canvas_unmark(bank);
      l->open = false;
      overlay_canvas.bank->refresh = true;
      overlay_canvas_publish();
      return;
   }
   if (action == MENU_ACTION_SEARCH)
   {
      menu_input_ctx_line_t line = {0};
      if (*l->query)
      {
         l->query[0] = 0;
         overlay_canvas_layers_index();
         overlay_canvas_layers_refresh();
         return;
      }
      line.label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH);
      line.initial_text = "";
      line.text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
      line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
      line.cb = overlay_canvas_rename_done;
      overlay_canvas.renaming = l->searching = true;
      if (menu_input_dialog_start(&line))
         retro_atomic_fetch_and_int(&canvas_visible, ~1);
      else
         overlay_canvas.renaming = l->searching = false;
      return;
   }
   if (action == MENU_ACTION_INFO)
   {
      l->filter = (l->filter+1) % 5;
      overlay_canvas_layers_index();
      overlay_canvas_layers_refresh();
      return;
   }
   if (action == MENU_ACTION_START)
   {
      l->isolate = !l->isolate;
      overlay_canvas_layers_refresh();
      return;
   }
   if (!l->total || (apply && filtered && !bulk && l->action >= 3))
      return;
   if (check)
   {
      overlay_canvas_layer_check(id);
      overlay_canvas_layers_refresh();
      return;
   }
   if (apply && (bulk || (!filtered && l->action < 2 && index[index[id].parent].folded)))
   {
      const bool *mask = bank->marked;
      if (!bulk)
      {
         unsigned i;
         for (i = 0; i < n; i++)
            bank->modified[i] = index[i].parent == index[id].parent;
         mask = bank->modified;
      }
      if (l->action >= 2)
      {
         unsigned i;
         bool all = l->action == 2;
         overlay_canvas_unmark(bank);
         if (all)
         {
            if (filtered)
            {
               for (i = 0; i < l->total; i++)
                  bank->marked[index[i].id] = true;
               bank->marked_count = l->total;
            }
            else
            {
               for (i = 0; i < n; i++)
                  bank->marked[i] = true;
               bank->marked_count = n;
            }
         }
         l->action = 0;
      }
      else if (overlay_editor_set_layers(mask, n, l->action == 0,
               l->action == 0 ? !l->all_hidden : !l->all_locked))
      {
         bank->geometry_revision++;
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
      overlay_canvas_layers_refresh();
      return;
   }
   if (apply && l->action == 2)
   {
      menu_input_ctx_line_t line = {0};
      l->naming_group = !filtered && index[index[id].parent].folded != 0;
      line.label = msg_hash_to_str(l->naming_group ?
            MSG_OVERLAY_EDIT_GROUP_RENAME : MSG_OVERLAY_EDIT_RENAME_LAYER);
      line.initial_text = l->naming_group ?
            overlay_editor_layer_group_name(id) : overlay_editor_name(id);
      line.text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
      line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
      line.cb = overlay_canvas_rename_done;
      overlay_canvas.renaming = true;
      if (menu_input_dialog_start(&line))
         retro_atomic_fetch_and_int(&canvas_visible, ~1);
      else
         overlay_canvas.renaming = false;
      return;
   }
   if (apply && l->action == 5)
   {
      struct canvas_layer_index *group = &index[index[id].parent];
      if (group->count > 1)
      {
         group->folded = group->folded ? 0 : id+1;
         overlay_canvas_layers_index();
      }
   }
   else if (apply && l->action < 2)
   {
      if (overlay_editor_toggle_layer(id, l->action == 0))
      {
         overlay_canvas.bank->geometry_revision++;
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
   }
   else if (apply || drop)
   {
      unsigned dest = id, total = 0, offset = 0, i;
      unsigned parent = index[id].parent;
      bool folded = index[parent].folded != 0;
      bool moved;
      if (drop)
         moved = overlay_editor_move_layer(id, index[l->target].id, &dest);
      else
      {
         for (i = parent; i < id; i++)
            if (index[i].parent == parent)
               offset++;
         moved = overlay_editor_arrange(id, NULL, n, l->action == 3 ?
               OVERLAY_ARRANGE_FRONT : OVERLAY_ARRANGE_BACK, &dest, &total);
         dest += offset;
      }
      if (moved)
      {
         overlay_canvas_inserted(menu_st, dest, true);
         overlay_canvas.pressed = down;
         if (!overlay_canvas.bank || !overlay_canvas_layers_index())
            return;
         index = overlay_canvas.bank->layer_index;
         if (folded)
         {
            index[index[dest].parent].folded = dest+1;
            overlay_canvas_layers_index();
         }
         l->open = true;
      }
   }
   if (press || release || apply || page || action != MENU_ACTION_NOOP)
      overlay_canvas_layers_refresh();
   else
      overlay_canvas_publish();
}

/* Selecting an active mode again cycles its sensitivity or grid pitch. */
static void overlay_canvas_snap_input(enum menu_action action, bool down,
      bool right, int x, int y, int width, int bar)
{
   bool press = down && !overlay_canvas.pressed;
   unsigned focus = overlay_canvas.snap_focus;
   settings_t *settings = config_get_ptr();
   overlay_canvas.pressed = down;
   if (right || action == MENU_ACTION_CANCEL ||
         (press && (y >= bar || x < 0 || x >= width)))
      overlay_canvas.snap_bar = false;
   else if (press || (!down && action == MENU_ACTION_OK))
   {
      if (press)
         focus = x * 6 / width;
      if (focus == 5)
      {
         overlay_canvas_layers_open();
         return;
      }
      if (focus == 4)
      {
         overlay_canvas_navigate_open();
         return;
      }
      if (!focus)
         overlay_canvas.snap_bar = false;
      else if (focus == 2 && overlay_canvas.snap == 1)
      {
         unsigned radius = overlay_canvas_radius();
         settings->uints.input_overlay_editor_snap_radius = radius == 12 ? 3 : radius * 2;
      }
      else if (focus == 3 && overlay_canvas.snap == 2)
      {
         unsigned divisions = overlay_canvas_divisions();
         settings->uints.input_overlay_editor_grid_divisions =
               divisions == 40 ? 10 : divisions * 2;
      }
      if (focus)
         overlay_canvas.snap = focus - 1;
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      focus = (focus + (action == MENU_ACTION_LEFT ? 5 : 1)) % 6;
   overlay_canvas.snap_focus = focus;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
}

#define CANVAS_BINDING(binding, caption, shape) binding,
static const char *const canvas_sequence_buttons[] = { OVERLAY_SEQUENCE_BUTTONS(CANVAS_BINDING) };
#undef CANVAS_BINDING
#define CANVAS_CAPTION(binding, caption, shape) caption,
static const char *const canvas_sequence_captions[] = { OVERLAY_SEQUENCE_BUTTONS(CANVAS_CAPTION) };
#undef CANVAS_CAPTION

static unsigned overlay_canvas_binding_id(const char *binding)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(canvas_sequence_buttons); i++)
      if (!strcmp(binding, canvas_sequence_buttons[i]))
         return i;
   return 0;
}

static void overlay_canvas_sprite(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_span_t blend, const float crop[4],
      const struct canvas_control *c, int x, int y, unsigned w, unsigned h);

#include "menu_overlay_picker.inc"

static void overlay_canvas_sequence_open(struct canvas_repeat *r)
{
   unsigned i;
   overlay_canvas.repeat_backup = *r;
   if (!r->sequence)
   {
      char buf[64];
      const char *binding = overlay_editor_value(*overlay_canvas.selection,
            OVERLAY_EDIT_BINDING, buf, sizeof(buf));
      const char *initial = canvas_sequence_buttons[0];
      r->saved_copies = r->copies;
      r->saved_mode = r->mode;
      r->saved_columns = r->columns;
      r->saved_direction = r->direction;
      for (i = 0; i < ARRAY_SIZE(canvas_sequence_buttons); i++)
         if (!strcmp(binding, canvas_sequence_buttons[i]))
            initial = canvas_sequence_buttons[i];
      r->custom.count = r->copies+1;
      for (i = 0; i < r->custom.count; i++)
         r->custom.buttons[i] = initial;
   }
   else
      r->custom = overlay_canvas_sequence(r);
   r->sequence = ARRAY_SIZE(canvas_sequences);
   r->cell = 0;
   r->focus = 2;
   r->editing = true;
   r->confirm = false;
   r->occupied = overlay_editor_sequence_exists(r->slot);
}

static void overlay_canvas_sequence_input(struct canvas_repeat *r,
      enum menu_action action, bool press, bool apply, bool cancel,
      int x, int y, int w, int h, const struct canvas_view *view)
{
   unsigned count = r->custom.count;
   bool confirm = r->confirm;
   if (!press && !cancel && action == MENU_ACTION_NOOP)
      return;
   r->confirm = false;
   if (r->picking)
   {
      overlay_canvas_picker_input(r, action, press, apply, cancel, x, y, w, h);
      overlay_canvas.bank->refresh = true;
      return;
   }
   if (press && x >= 0 && x < w && y >= 0 && y < view->bar)
   {
      r->focus = (unsigned)x*8/w;
      apply = true;
   }
   else if (press && x >= view->x && x < view->x+view->w &&
         y >= view->y && y < view->y+view->h)
   {
      const struct canvas_camera *cam = &overlay_canvas.camera;
      float px = ((float)(x-view->x)/view->w + cam->x)/cam->scale;
      float py = ((float)(y-view->y)/view->h + cam->y)/cam->scale;
      unsigned i;
      for (i = count; i > 0; i--)
      {
         float dx = i > 1 ? r->offsets[i-2].x : 0;
         float dy = i > 1 ? r->offsets[i-2].y : 0;
         if (px >= r->left+dx && px <= r->right+dx &&
               py >= r->top+dy && py <= r->bottom+dy)
         {
            apply = r->cell == i-1;
            r->cell = i-1;
            r->focus = 2;
            break;
         }
      }
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      r->focus = (r->focus + (action == MENU_ACTION_LEFT ? 7 : 1)) % 8;
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
   {
      r->focus = 2;
      apply = true;
   }
   if (cancel || (apply && !r->focus))
      *r = overlay_canvas.repeat_backup;
   else if (apply)
   {
      struct overlay_sequence_preset p;
      switch (r->focus)
      {
         case 1:
         case 3:
            r->cell = (r->cell + (r->focus == 1 ? count-1 : 1)) % count;
            break;
         case 2:
            overlay_canvas_picker_open(r);
            break;
         case 4:
            r->slot = (r->slot+1)%OVERLAY_SEQUENCE_SLOTS;
            r->occupied = overlay_editor_sequence_exists(r->slot);
            break;
         case 5:
            if (overlay_editor_load_sequence(r->slot, &p))
            {
               r->custom = p.sequence;
               r->copies = p.sequence.count-1;
               r->mode = p.mode;
               r->columns = p.columns;
               r->direction = p.direction;
               r->gap = p.gap;
               r->cell = 0;
               overlay_canvas_repeat_layout(r);
            }
            else
               overlay_canvas_style_feedback(r->occupied ? MSG_OVERLAY_EDIT_ERROR :
                     MSG_OVERLAY_EDIT_SEQUENCE_EMPTY);
            break;
         case 6:
            if (!confirm && overlay_editor_sequence_exists(r->slot))
            {
               r->confirm = true;
               break;
            }
            p.sequence = r->custom;
            p.mode = r->mode;
            p.columns = r->columns;
            p.direction = r->direction;
            p.gap = r->gap;
            if (overlay_editor_store_sequence(r->slot, &p))
            {
               r->occupied = true;
               overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_SEQUENCE_SAVED);
            }
            else
               overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_ERROR);
            break;
         case 7:
            r->editing = false;
            r->focus = 8;
            break;
      }
   }
   overlay_canvas.bank->refresh = true;
}

static void overlay_canvas_repeat_input(struct menu_state *menu_st, enum menu_action action,
      bool down, bool right, int x, int y, int w, int h, const struct canvas_view *view)
{
   struct canvas_repeat *r = &overlay_canvas.repeat;
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned slots = overlay_canvas_repeat_slots(r);
   bool press = down && !overlay_canvas.pressed;
   bool apply = !down && action == MENU_ACTION_OK;
   overlay_canvas.pressed = down;
   if (r->editing)
   {
      overlay_canvas_sequence_input(r, action, press, apply,
            right || action == MENU_ACTION_CANCEL, x, y, w, h, view);
      overlay_canvas_publish();
      return;
   }
   if (right || action == MENU_ACTION_CANCEL)
      r->copies = 0;
   else if (press && x >= 0 && x < w && y >= 0 && y < view->bar)
   {
      r->focus = (unsigned)x*slots/w;
      apply = true;
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      r->focus = (r->focus + (action == MENU_ACTION_LEFT ? slots-1 : 1)) % slots;
      if (r->sequence && (r->focus == 2 || r->focus == 3))
         r->focus = action == MENU_ACTION_LEFT ? 1 : 4;
   }
   if (apply && r->copies)
   {
      unsigned tool = r->focus == slots-1 ? 10 :
            r->focus == 7 && !r->can_sequence ? 9 : r->focus;
      switch (tool)
      {
         case 0: r->copies = 0; break;
         case 1: r->mode = (r->mode+1)%3; break;
         case 2:
         case 3:
            if (r->sequence)
               r->focus = 7;
            else if (tool == 2 && r->copies > 1)
               r->copies--;
            else if (tool == 3 && r->copies < OVERLAY_REPEAT_MAX)
               r->copies++;
            break;
         case 4: if (r->gap) r->gap--; break;
         case 5: if (r->gap < 100) r->gap++; break;
         case 6: r->direction = (r->direction+1)%4; break;
         case 7:
            if (!r->sequence)
            {
               r->saved_copies = r->copies;
               r->saved_mode = r->mode;
               r->saved_columns = r->columns;
               r->saved_direction = r->direction;
            }
            r->sequence = r->sequence >= ARRAY_SIZE(canvas_sequences)-1 ?
                  0 : r->sequence+1;
            if (r->sequence)
            {
               unsigned j;
               r->copies = canvas_sequences[r->sequence].count-1;
               r->mode = 1;
               r->columns = (r->copies+1)/2;
               for (j = 0; j < 4; j++)
               {
                  r->direction = (r->saved_direction+j)%4;
                  overlay_canvas_repeat_layout(r);
                  if (r->fits)
                     break;
               }
            }
            else
            {
               r->copies = r->saved_copies;
               r->mode = r->saved_mode;
               r->columns = r->saved_columns;
               r->direction = r->saved_direction;
            }
            break;
         case 8: overlay_canvas_sequence_open(r); break;
         case 9: r->columns = r->columns > r->copies ? 1 : r->columns+1; break;
         case 10:
         {
            struct overlay_repeat_sequence seq = overlay_canvas_sequence(r);
            if (r->fits && overlay_editor_repeat(bank->modified, bank->count,
                     r->offsets, r->copies, r->sequence ? &seq : NULL))
            {
               r->copies = 0;
               overlay_canvas_inserted(menu_st, bank->count, false);
               overlay_canvas.pressed = down;
               return;
            }
            overlay_canvas_style_feedback(r->fits ? MSG_OVERLAY_EDIT_ERROR :
                  MSG_OVERLAY_EDIT_REPEAT_FIT);
            break;
         }
      }
      if (r->copies)
         overlay_canvas_repeat_layout(r);
   }
   if (press || right || action != MENU_ACTION_NOOP)
      bank->refresh = true;
   overlay_canvas_publish();
}

static void overlay_canvas_align_input(struct menu_state *menu_st, enum menu_action action,
      bool down, bool right, int x, int y, int w, int bar)
{
   struct canvas_bank *bank = overlay_canvas.bank;
   unsigned tool = overlay_canvas.align_tool;
   unsigned count = ARRAY_SIZE(canvas_align_actions);
   bool press = down && !overlay_canvas.pressed;
   bool apply = !down && action == MENU_ACTION_OK;
   overlay_canvas.pressed = down;
   if (right || action == MENU_ACTION_CANCEL || (press && y >= bar))
   {
      overlay_canvas.align_drag = false;
      overlay_canvas_align_focus(0);
      return;
   }
   if (press)
      overlay_canvas.align_drag = true;
   if (overlay_canvas.align_drag)
   {
      if (down)
      {
         if (x < 0 || x >= w || y < 0 || y >= bar)
            overlay_canvas.align_drag = false;
         else
            tool = (unsigned)x * (count+1) / w;
         if (!tool)
            overlay_canvas.align_drag = false;
      }
      else
      {
         overlay_canvas.align_drag = false;
         apply = true;
      }
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_UP)
      tool = tool == 1 ? count : tool-1;
   else if (action == MENU_ACTION_RIGHT || action == MENU_ACTION_DOWN)
      tool = tool == count ? 1 : tool+1;
   if (tool != overlay_canvas.align_tool)
      overlay_canvas_align_focus(tool);
   else if (apply)
   {
      unsigned first, total;
      if (overlay_canvas.align_valid && overlay_editor_arrange(*overlay_canvas.selection,
               bank->marked, bank->count, canvas_align_actions[tool-1], &first, &total))
      {
         bank->geometry_revision++;
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         overlay_canvas_align_focus(tool);
      }
      else
         overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_TRANSFORM_LIMIT);
   }
   else
      overlay_canvas_publish();
}

static void overlay_canvas_input(struct menu_state *menu_st,
      enum menu_action action, unsigned dims)
{
   menu_input_pointer_hw_state_t *hw = &menu_st->input_pointer_hw_state;
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   bool down = menu_st->input_state.pointer.type != MENU_POINTER_DISABLED
      && (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT);
   unsigned i = *overlay_canvas.selection, n = overlay_canvas.bank->count;
   float x, y;
   struct canvas_view view;
   int bar;
   int pointer_x = (int)VIDEO_POS_X(hw->pos);
   unsigned clip = menu_st->overlay_clip_keys;
   bool toolbar_down, marquee_start = false;
   int tool;
   bool touch = menu_st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
   bool right_down = (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL) != 0;
   bool right = right_down && !overlay_canvas.right_held;
   bool held = false;
   int pointer_y = VIDEO_POS_Y(hw->pos);
   struct canvas_context *ctx = &overlay_canvas.context;
   bool delete_down = (menu_st->legend_keys & (1u << RETRO_DEVICE_ID_JOYPAD_Y)) != 0;
   menu_st->overlay_clip_keys = 0;
   if (overlay_canvas.renaming)
   {
      overlay_canvas.pressed = down;
      overlay_canvas.right_held = right_down;
      overlay_canvas.delete_held = delete_down;
      if (!menu_input_dialog_get_display_kb())
      {
         overlay_canvas.renaming = false;
         if (overlay_canvas.layers.open)
         {
            overlay_canvas.layers.searching = false;
            overlay_canvas_layers_index();
            overlay_canvas_layers_refresh();
            return;
         }
         if (overlay_canvas.renaming_group)
         {
            overlay_canvas.renaming_group = false;
            overlay_canvas_groups(ctx, ctx->group_slot);
            ctx->open = true;
            overlay_canvas.bank->refresh = true;
         }
         overlay_canvas_publish();
      }
      return;
   }
   /* The save task owns the document. Keep the published frame visible
    * and consume held buttons until the document returns. */
   if (overlay_editor_busy())
   {
      overlay_canvas.pressed = down;
      overlay_canvas.right_held = right_down;
      overlay_canvas.delete_held = delete_down;
      return;
   }
   overlay_canvas_view(dims, overlay_editor_aspect(), &view);
   bar = view.bar;
   overlay_canvas.right_held = right_down;
   if (right_down && action == MENU_ACTION_CANCEL)
      action = MENU_ACTION_NOOP;
   if (!w || (int)h <= bar)
   {
      overlay_canvas_close();
      return;
   }
   if (overlay_canvas.style_focus)
   {
      overlay_canvas.delete_held = delete_down;
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_style_selector_input(action, down, right, pointer_x, pointer_y, w, h);
      return;
   }
   /* Idle pickers and review screens can return without publishing.
    * Refresh their snapshot on a pad change even without a menu action. */
   if (overlay_canvas.bank->button_style != overlay_canvas_button_style(menu_st))
   {
      overlay_canvas.bank->refresh = true;
      overlay_canvas_publish();
   }
   if (overlay_canvas.repeat.batch_count)
   {
      bool press = down && !overlay_canvas.pressed;
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas.pressed = down;
      overlay_canvas.delete_held = delete_down;
      overlay_canvas_batch_input(menu_st, action, press, down, right,
            pointer_x, pointer_y, w, h, &view);
      return;
   }
   if (overlay_canvas.repeat.direct)
   {
      bool press = down && !overlay_canvas.pressed;
      overlay_canvas.pressed = down;
      overlay_canvas.delete_held = delete_down;
      overlay_canvas_binding_input(menu_st, action, press, down, right, pointer_x, pointer_y, w, h);
      return;
   }
   if (overlay_canvas.repeat.copies)
   {
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_repeat_input(menu_st, action, down, right, pointer_x, pointer_y, w, h, &view);
      return;
   }
   if (overlay_canvas.align_tool)
   {
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_align_input(menu_st, action, down, right, pointer_x, pointer_y, w, bar);
      return;
   }
   if (overlay_canvas.layers.open)
   {
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_layers_input(menu_st, dims, action, down, right, pointer_x, pointer_y);
      return;
   }
   if (overlay_canvas_camera_input(menu_st, &view, dims, pointer_x, pointer_y, down))
      return;
   if (overlay_canvas.snap_bar || overlay_canvas.navigating)
   {
      /* Finish any pending artwork while the toolbar owns input. */
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      if (overlay_canvas.navigating)
         overlay_canvas_navigate_input(action, down, right, pointer_x, pointer_y, w, &view);
      else
         overlay_canvas_snap_input(action, down, right, pointer_x, pointer_y, w, bar);
      return;
   }
   /* Touch-up may have no coordinates. Never complete a pending
    * button press against a layout that moved under the finger. */
   if (down && !overlay_canvas.pressed)
      overlay_canvas.press_dims = dims;
   if (overlay_canvas.choosing && overlay_canvas.press_dims != dims)
      overlay_canvas.choosing = false;
#ifdef HAVE_RQR
   if (overlay_canvas.qr.mode)
   {
      overlay_canvas.delete_held = delete_down;
      overlay_canvas_qr_input(menu_st, action, dims, down, right, pointer_x, pointer_y);
      return;
   }
#endif
#ifdef HAVE_RPNG
   if (overlay_canvas.comparison)
   {
      bool accept = action == MENU_ACTION_OK;
      bool cancel = action == MENU_ACTION_CANCEL || right;
      bool old_focus = overlay_canvas.apply;
      bool apply = pointer_x >= (int)w / 2;
      bool inside = pointer_y >= (int)h - overlay_canvas_compare_bar(dims)
            && pointer_y < (int)h && pointer_x >= 0 && pointer_x < (int)w;
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         overlay_canvas.apply = action == MENU_ACTION_RIGHT;
      if (inside && ((down && !overlay_canvas.pressed)
               || (!down && !touch && hw->pos != overlay_canvas.last_pos
                  && !overlay_canvas.choosing)))
         overlay_canvas.apply = apply;
      if (down && !overlay_canvas.pressed)
         overlay_canvas.choosing = inside;
      if (overlay_canvas.choosing)
      {
         if (down && (!inside || apply != overlay_canvas.apply))
            overlay_canvas.choosing = false;
         else if (!down)
            accept = true;
      }
      overlay_canvas.last_pos = hw->pos;
      overlay_canvas.pressed = down;
      overlay_canvas.delete_held = delete_down;
      if (accept || cancel)
      {
         bool commit = !cancel && overlay_canvas.apply;
         bool changed = commit && overlay_editor_apply_trace(i, overlay_canvas.candidate);
         overlay_canvas_end_comparison();
         if (changed)
         {
            overlay_canvas_inserted(menu_st, i, true);
            /* Reopening latches a held pointer. Apply already consumed
             * the release, so the very next tap must be recognised. */
            overlay_canvas.pressed = down;
         }
         if (commit)
         {
            const char *msg = msg_hash_to_str(changed ? MSG_OVERLAY_EDIT_TRACED
                  : MSG_OVERLAY_EDIT_ERROR);
            runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
      }
      if (overlay_canvas.bank)
      {
         if (accept || cancel || old_focus != overlay_canvas.apply)
            overlay_canvas.bank->refresh = true;
         overlay_canvas_publish();
      }
      return;
   }
#endif
   x = (float)(pointer_x - view.x) / view.w;
   y = (float)(pointer_y - view.y) / view.h;
   if (!overlay_canvas.lab && (overlay_canvas.dragging || overlay_canvas.marquee ||
         (x >= 0 && x <= 1 && y >= 0 && y <= 1)))
      overlay_canvas_unproject(&x, &y);
   /* Keep a captured drag independent of toolbar and page changes. */
   if (!ctx->open && !overlay_canvas.lab &&
         overlay_canvas_grip_input(menu_st, &view, dims, pointer_x, pointer_y,
            down, right || action == MENU_ACTION_CANCEL))
      return;
   toolbar_down = down && !overlay_canvas.pressed && pointer_y < bar;
   tool = toolbar_down ? (pointer_x * 5) / (int)w : -1;
   if (toolbar_down && !overlay_canvas.lab && !ctx->open && w >= 320 &&
         pointer_x * 64 >= (int)w * 48 && pointer_x * 64 < (int)w * 54)
   {
      overlay_canvas.pressed = true;
      overlay_canvas_snap_open();
      return;
   }
   /* Split the space between Back and Contrast for direct page access.
    * Keep the lab and read-only trial controls independent. */
   if (!overlay_canvas.lab && !ctx->open && toolbar_down &&
         pointer_x * 64 >= (int)w * 9 && pointer_x * 64 < (int)w * 17)
      tool = 6;
   if (!ctx->open && (!overlay_canvas.lab || overlay_canvas.trial)
         && !overlay_canvas.gesture && !overlay_canvas.dragging && !overlay_canvas.marquee)
   {
      unsigned orientation = w > h ? 1 : 2;
      if (orientation != overlay_canvas.orientation && !down && !overlay_canvas.second_down
            && action == MENU_ACTION_NOOP)
      {
         overlay_canvas.orientation = orientation;
         if (overlay_canvas.paired_page && config_get_ptr()->bools.input_overlay_auto_rotate &&
               (strstr(overlay_editor_page_name(), "portrait") != NULL) != (orientation == 2)
               && overlay_canvas_rotate_page(menu_st))
            return;
      }
      if (overlay_canvas.paired_page)
      {
         /* Leave the disk button at 5/8 width and the lab at 1/2. */
         if ((toolbar_down && pointer_x * 32 >= (int)w * 17 && pointer_x * 8 < (int)w * 5)
               || (!overlay_canvas.trial && (action == MENU_ACTION_SCROLL_UP ||
                        action == MENU_ACTION_SCROLL_DOWN)))
         {
            overlay_canvas_rotate_page(menu_st);
            return;
         }
      }
   }
   if (!ctx->open && (tool == 2 || overlay_canvas.lab))
   {
      struct canvas_bank *bank = overlay_canvas.bank;
      bool toggle = tool == 2 || tool == 0 || right || action == MENU_ACTION_CANCEL;
      uint32_t pos = overlay_canvas.second_pos;
      float sx = ((int)VIDEO_POS_X(pos) - view.x) / (float)view.w;
      float sy = ((int)VIDEO_POS_Y(pos) - view.y) / (float)view.h;
      unsigned j, buttons = 0;
      bool pressed = down;
      if (overlay_canvas.trial)
      {
         if (right || action == MENU_ACTION_CANCEL || tool == 0)
         {
            overlay_canvas_close();
            return;
         }
         if ((tool == 3 || tool == 4) && overlay_editor_page_count() > 1)
         {
            unsigned pages = overlay_editor_page_count();
            unsigned page = (overlay_editor_page_index() + (tool == 3 ? pages - 1 : 1)) % pages;
            if (overlay_editor_select_page(page))
            {
               menu_st->overlay_canvas_action = MSG_OZONE_LAYOUT_TRY;
               menu_overlay_canvas_open(overlay_canvas.selection);
               return;
            }
         }
         toggle = false;
      }
      if (overlay_canvas.lab && !toggle)
      {
         if (pointer_y < bar && !overlay_canvas.context.stick_drag && !overlay_canvas.twin.stick_drag)
            down = false;
         if (overlay_canvas.context.stick_test)
         {
            unsigned index = overlay_canvas.lab_stick;
            if (overlay_canvas.twin.stick_test)
               overlay_canvas_test_twins(index, x, y, down, touch && overlay_canvas.second_down,
                     sx, sy, false, MENU_ACTION_NOOP);
            else
            {
               bool second = touch && overlay_canvas.second_down &&
                     overlay_canvas_lab_hit(&bank->sprites[index], sx, sy);
               bool held = second || (down && (ctx->stick_drag ||
                     overlay_canvas_lab_hit(&bank->sprites[index], x, y)));
               overlay_canvas_test_stick(ctx, index, second ? sx : x, second ? sy : y,
                     held, !ctx->stick_drag, false, MENU_ACTION_NOOP);
            }
         }
      }
      if (!overlay_canvas.trial && tool == 3)
      {
         overlay_canvas.pressed = true;
         overlay_canvas_save(false);
         return;
      }
      if (tool == (overlay_canvas.trial ? 2 : 1) || action == MENU_ACTION_INFO)
      {
         overlay_canvas_cycle_background();
         bank->refresh = true;
      }
      if (toggle)
      {
         overlay_canvas_stop_drag();
         overlay_canvas.tap_time = 0;
         overlay_canvas.test_press = false;
         overlay_canvas.marquee = false;
         overlay_canvas.lab = !overlay_canvas.lab;
         if (overlay_canvas.lab)
            overlay_canvas_test_init(bank);
         else
         {
            memset(&overlay_canvas.context, 0, sizeof(overlay_canvas.context));
            memset(&overlay_canvas.twin, 0, sizeof(overlay_canvas.twin));
         }
         bank->refresh = true;
      }
      for (j = 0; j < n; j++)
      {
         struct canvas_sprite *sprite = &bank->sprites[j];
         if (!toggle && sprite->lab_binding.area)
         {
            if (down)
               buttons |= overlay_canvas_lab_buttons(sprite, x, y);
            if (touch && overlay_canvas.second_down)
               buttons |= overlay_canvas_lab_buttons(sprite, sx, sy);
         }
      }
      /* Artwork may precede the area that drives it. */
      for (j = 0; j < n; j++)
      {
         struct canvas_sprite *sprite = &bank->sprites[j];
         unsigned mask = sprite->lab_binding.mask;
         bool hit = !toggle && ((down && overlay_canvas_lab_hit(sprite, x, y)) ||
               (touch && overlay_canvas.second_down && overlay_canvas_lab_hit(sprite, sx, sy)));
         if (sprite->lab_box[2] <= 0 && mask)
            hit = (buttons & mask) == mask;
         if (overlay_canvas.lab && mask && (menu_st->legend_held[0] & mask) == mask)
            hit = true;
         if (hit != sprite->lab_down)
            bank->refresh = true;
         sprite->lab_down = hit;
      }
      overlay_canvas.pressed = pressed;
      overlay_canvas.delete_held = delete_down;
      overlay_canvas.last_pos = hw->pos;
      overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      overlay_canvas_publish();
      return;
   }
   if (ctx->open)
   {
      enum msg_hash_enums choice;
      unsigned added;
      if (ctx->style || (ctx->tool_count && ctx->tools[0] == MSG_OVERLAY_EDIT_GROW))
      {
         overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
         overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
      }
      if (ctx->stick_test)
      {
         bool back = right;
         /* Ignore synthesized menu directions from either stick. */
         if ((action == MENU_ACTION_UP || action == MENU_ACTION_DOWN ||
               action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT) &&
               (menu_st->overlay_stick_axes[0][0] || menu_st->overlay_stick_axes[0][1] ||
                menu_st->overlay_stick_axes[1][0] || menu_st->overlay_stick_axes[1][1]))
            action = MENU_ACTION_NOOP;
         if (down && !overlay_canvas.pressed)
         {
            struct canvas_panel panel;
            overlay_canvas_panel(dims, ctx, &panel);
            back |= pointer_x >= panel.x && pointer_x < panel.x + panel.w &&
                  pointer_y >= panel.y + 5 * panel.row && pointer_y < panel.y + 6 * panel.row;
         }
         if (overlay_canvas_twin_active() &&
               !(down && overlay_canvas.pressed && !ctx->stick_drag && !overlay_canvas.twin.stick_drag))
         {
            uint32_t pos = overlay_canvas.second_pos;
            overlay_canvas_test_twins(i, x, y, down, touch && overlay_canvas.second_down,
                  ((int)VIDEO_POS_X(pos) - view.x) / (float)view.w,
                  ((int)VIDEO_POS_Y(pos) - view.y) / (float)view.h,
                  back || action == MENU_ACTION_START, action);
         }
         else
            overlay_canvas_test_stick(ctx, i, x, y, down, !overlay_canvas.pressed,
                  back || action == MENU_ACTION_START, action);
         overlay_canvas.pressed = down;
         if (!ctx->stick_test && ctx->tool_count == 2 && ctx->tools[0] == MSG_OVERLAY_EDIT_TEST_STICK)
            ctx->open = false;
         overlay_canvas.last_pos = hw->pos;
         overlay_canvas_publish();
         return;
      }
      if (action == MENU_ACTION_START && ctx->tool_count == 2 &&
            ctx->tools[0] == ctx->quick_test)
         action = MENU_ACTION_CANCEL;
      choice = overlay_canvas_choose(dims, action, down,
            right, menu_st->input_state.pointer.type == MENU_POINTER_MOUSE
            && hw->pos != overlay_canvas.last_pos, pointer_x, pointer_y);
      if (ctx->gallery || ctx->browsing_styles || overlay_canvas.bank->draft)
      {
         if (choice == MSG_UNKNOWN)
            overlay_canvas_preview_choice(menu_st->driver_ctx->set_texture != NULL);
         else
            overlay_canvas_clear_drafts(overlay_canvas.bank);
      }
      overlay_canvas.last_pos = hw->pos;
      overlay_canvas.delete_held = delete_down;
      /* Style actions publish the completed panel themselves. Avoid a
       * second snapshot with the panel closed between adjustments. */
      if (!ctx->style || choice == MSG_UNKNOWN)
         overlay_canvas_publish();
      if (choice == MSG_UNKNOWN)
         return;
      if (ctx->tool_count || choice == MSG_OVERLAY_EDIT_SHAPE ||
            choice == MSG_OVERLAY_EDIT_TOOLS || choice == MSG_OVERLAY_EDIT_ARRANGE)
      {
         overlay_canvas_tool_action(menu_st, dims, choice, action);
         return;
      }
      x = ctx->x;
      y = ctx->y;
#ifdef HAVE_RQR
      if (choice == MSG_OVERLAY_QR_SHARE || choice == MSG_OVERLAY_QR_SHARE_PAGE
            || choice == MSG_OVERLAY_QR_IMPORT)
      {
         overlay_canvas_qr_open(choice);
         return;
      }
#endif
      if (choice == MSG_OVERLAY_EDIT_COPY_TO || choice == MSG_OVERLAY_EDIT_MOVE_TO)
      {
         struct canvas_bank *bank = overlay_canvas.bank;
         if (overlay_editor_transfer(overlay_canvas_page_at(ctx, ctx->focus),
                  choice == MSG_OVERLAY_EDIT_MOVE_TO, i,
                  bank->marked_count > 1 ? bank->marked : NULL, n, &added))
            overlay_canvas_inserted(menu_st, added, false);
         else
         {
            const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_ERROR);
            runloop_msg_queue_push(msg, strlen(msg), 1, 150, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_RENAME_PAGE || choice == MSG_OVERLAY_EDIT_GROUP_RENAME)
      {
         menu_input_ctx_line_t line = {0};
         line.label = msg_hash_to_str(choice);
         overlay_canvas.renaming_group = choice == MSG_OVERLAY_EDIT_GROUP_RENAME;
         line.initial_text = overlay_canvas.renaming_group
               ? canvas_labels_pool[ctx->label_slot].groups[ctx->group_slot].name
               : overlay_editor_page_name();
         line.text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
         line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
         line.cb = overlay_canvas_rename_done;
         overlay_canvas.renaming = true;
         if (menu_input_dialog_start(&line))
            retro_atomic_fetch_and_int(&canvas_visible, ~1);
         else
            overlay_canvas.renaming = overlay_canvas.renaming_group = false;
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_PAGE || choice == MSG_OVERLAY_EDIT_DUPLICATE_PAGE
            || choice == MSG_OVERLAY_EDIT_FOLLOW_PAGE || choice == MSG_OVERLAY_EDIT_LINK_TO
            || choice == MSG_OVERLAY_EDIT_UNLINK_PAGE
            || choice == MSG_OVERLAY_EDIT_PAIR_WITH || choice == MSG_OVERLAY_EDIT_CLEAR_PAIR
            || choice == MSG_OVERLAY_EDIT_DUPLICATE_PAIR
            || choice == MSG_OVERLAY_EDIT_FIT_PORTRAIT || choice == MSG_OVERLAY_EDIT_FIT_LANDSCAPE
            || choice == MSG_OVERLAY_EDIT_NEW_LANDSCAPE || choice == MSG_OVERLAY_EDIT_NEW_PORTRAIT
            || choice == MSG_OVERLAY_EDIT_CONFIRM_PAGE)
      {
         unsigned selected = *overlay_canvas.selection;
         bool changed = choice == MSG_OVERLAY_EDIT_PAIR_WITH
               ? overlay_editor_pair_rotation(overlay_canvas_page_at(ctx, ctx->focus))
               : choice == MSG_OVERLAY_EDIT_CLEAR_PAIR
               ? overlay_editor_clear_rotation()
               : choice == MSG_OVERLAY_EDIT_LINK_TO
               ? overlay_editor_link_page(selected, overlay_canvas_page_at(ctx, ctx->focus))
               : choice == MSG_OVERLAY_EDIT_UNLINK_PAGE
               ? overlay_editor_unlink_page(selected)
               : choice == MSG_OVERLAY_EDIT_FOLLOW_PAGE
               ? overlay_editor_select_page(ctx->destination)
               : choice == MSG_OVERLAY_EDIT_PAGE
               ? overlay_editor_select_page(ctx->page_first + ctx->focus)
               : choice == MSG_OVERLAY_EDIT_DUPLICATE_PAGE
               ? overlay_editor_duplicate_page()
               : choice == MSG_OVERLAY_EDIT_DUPLICATE_PAIR
               ? overlay_editor_duplicate_pair()
               : choice == MSG_OVERLAY_EDIT_FIT_PORTRAIT || choice == MSG_OVERLAY_EDIT_FIT_LANDSCAPE
               ? overlay_editor_fit_page()
               : choice == MSG_OVERLAY_EDIT_CONFIRM_PAGE
               ? overlay_editor_remove_page()
               : overlay_editor_new_page(choice == MSG_OVERLAY_EDIT_NEW_PORTRAIT);
         if (changed)
            overlay_canvas_inserted(menu_st, choice == MSG_OVERLAY_EDIT_LINK_TO ||
                  choice == MSG_OVERLAY_EDIT_UNLINK_PAGE || choice == MSG_OVERLAY_EDIT_PAIR_WITH ||
                  choice == MSG_OVERLAY_EDIT_CLEAR_PAIR ? selected : 0, true);
         else
         {
            const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_ERROR);
            runloop_msg_queue_push(msg, strlen(msg), 1, 150, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_SAVE || choice == MSG_OVERLAY_EDIT_SAVE_COPY)
      {
         overlay_canvas_save(choice == MSG_OVERLAY_EDIT_SAVE_COPY);
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_GROUP_EMPTY)
      {
         overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_GROUP_NEED);
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_GROUP_SAVE || choice == MSG_OVERLAY_EDIT_GROUP_CONFIRM)
      {
         bool ok = overlay_editor_store_group(ctx->group_slot, i,
               ctx->multi ? overlay_canvas.bank->marked : NULL, n,
               choice == MSG_OVERLAY_EDIT_GROUP_CONFIRM);
         overlay_canvas_style_feedback(ok ? MSG_OVERLAY_EDIT_GROUP_SAVED : MSG_OVERLAY_EDIT_GROUP_FAILED);
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_GROUP_INSERT)
      {
         if (ctx->builtin_groups)
         {
            unsigned first = overlay_editor_count();
            if (overlay_editor_add_control_at(canvas_builtin_groups[ctx->focus].kind, x, y, &added))
               overlay_canvas_inserted(menu_st, first, false);
            else
               overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_GROUP_FAILED);
            return;
         }
         if (overlay_editor_insert_group(ctx->group_slot, x, y, &added))
            overlay_canvas_inserted(menu_st, added, false);
         else
            overlay_canvas_style_feedback(MSG_OVERLAY_EDIT_GROUP_FAILED);
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_ADD || ctx->adding)
      {
         bool ok;
         if (choice == MSG_OVERLAY_EDIT_ADD)
            ok = overlay_editor_add_at(x, y, &added);
         else if (choice == MSG_OVERLAY_EDIT_ADD_LED)
            ok = overlay_editor_add_led_at(x, y, &added);
         else
         {
            enum overlay_editor_control kind;
            switch (choice)
            {
               case MSG_OVERLAY_EDIT_ADD_TWINS: kind = OVERLAY_EDITOR_TWINS; break;
               case MSG_OVERLAY_EDIT_ADD_ARCADE_STICK: kind = OVERLAY_EDITOR_ARCADE_STICK; break;
               case MSG_OVERLAY_EDIT_ADD_DPAD: kind = OVERLAY_EDITOR_DPAD; break;
               case MSG_OVERLAY_EDIT_ADD_STICK_LEFT: kind = OVERLAY_EDITOR_STICK_LEFT; break;
               case MSG_OVERLAY_EDIT_ADD_STICK_RIGHT: kind = OVERLAY_EDITOR_STICK_RIGHT; break;
               case MSG_OVERLAY_EDIT_ADD_KNOB: kind = OVERLAY_EDITOR_KNOB; break;
               case MSG_OVERLAY_EDIT_ADD_SELECTOR: kind = OVERLAY_EDITOR_SELECTOR; break;
               case MSG_OVERLAY_EDIT_ADD_SWITCH: kind = OVERLAY_EDITOR_SWITCH; break;
               case MSG_OVERLAY_EDIT_ADD_LATCH: kind = OVERLAY_EDITOR_LATCH; break;
               case MSG_OVERLAY_EDIT_ADD_FADER_H: kind = OVERLAY_EDITOR_FADER_H; break;
               case MSG_OVERLAY_EDIT_ADD_FADER_V: kind = OVERLAY_EDITOR_FADER_V; break;
               default: return;
            }
            ok = overlay_editor_add_control_at(kind, x, y, &added);
         }
         if (ok)
         {
            overlay_canvas_inserted(menu_st, added, false);
            if ((choice == MSG_OVERLAY_EDIT_ADD || choice == MSG_OVERLAY_EDIT_ADD_DPAD) &&
                  overlay_canvas.bank &&
                  added < overlay_canvas.bank->count)
            {
               memset(ctx, 0, sizeof(*ctx));
               ctx->target = true;
               overlay_canvas_tool_action(menu_st, dims, MSG_OVERLAY_EDIT_SHAPE, MENU_ACTION_OK);
            }
         }
         else
         {
            const char *msg = msg_hash_to_str(MSG_OVERLAY_EDIT_ERROR);
            runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
         return;
      }
      if (choice == MSG_OVERLAY_EDIT_UNDO || choice == MSG_OVERLAY_EDIT_REDO
            || choice == MSG_OVERLAY_EDIT_DISCARD)
      {
         bool changed;
         if (choice == MSG_OVERLAY_EDIT_DISCARD)
            changed = overlay_editor_discard();
         else
            changed = choice == MSG_OVERLAY_EDIT_REDO
                  ? overlay_editor_redo() : overlay_editor_undo();
         if (changed)
         {
            n = overlay_editor_count();
            overlay_canvas_inserted(menu_st, n ? MIN(i, n - 1) : 0, true);
         }
         return;
      }
      action = choice == MSG_OVERLAY_EDIT_TEST ? MENU_ACTION_START : MENU_ACTION_NOOP;
      clip = choice == MSG_OVERLAY_EDIT_COPY ? CANVAS_COPY :
         choice == MSG_OVERLAY_EDIT_TRACE ? CANVAS_TRACE :
         choice == MSG_OVERLAY_EDIT_PASTE ? CANVAS_PASTE : 0;
      delete_down = choice == MSG_OVERLAY_EDIT_REMOVE;
      overlay_canvas.delete_held = false;
   }
   else if (touch && down && !toolbar_down && !overlay_canvas.pressed)
   {
      overlay_canvas.touching = x >= 0 && x <= 1 && y >= 0 && y <= 1;
      overlay_canvas.touch_pos = hw->pos;
      overlay_canvas.touch_start = menu_st->current_time_us;
   }
   else if (overlay_canvas.touching)
   {
      int slop = MAX(4, MIN((int)w, (int)h) / 60);
      if (!touch || !down || abs(pointer_x - (int)VIDEO_POS_X(overlay_canvas.touch_pos)) > slop
            || abs(pointer_y - (int)VIDEO_POS_Y(overlay_canvas.touch_pos)) > slop)
         overlay_canvas.touching = false;
      else if (menu_st->current_time_us - overlay_canvas.touch_start >= 500000)
         held = true;
      else if (action == MENU_ACTION_NOOP)
         return;
   }
   if (right && touch)
      action = MENU_ACTION_CANCEL;
   if (!n && (action == MENU_ACTION_OK || (down && !overlay_canvas.pressed
            && !toolbar_down && x >= 0.30f && x <= 0.70f && y >= 0.42f && y <= 0.58f)))
   {
      overlay_canvas.touching = false;
      tool = 5;
   }
   if ((right && !touch) || held || action == MENU_ACTION_SEARCH ||
         tool == 4 || tool == 5 || tool == 6)
   {
      float cx, cy, rw, rh;
      overlay_canvas_stop_drag();
      overlay_canvas.marquee = false;
      if (right || held)
      {
         if (!overlay_canvas_pick(x, y, &cx, &cy, &rw, &rh))
         {
            overlay_canvas_unmark(overlay_canvas.bank);
            overlay_canvas.bank->empty_box = true;
         }
      }
      else
      {
         x = y = 0.5f;
         overlay_canvas_unproject(&x, &y);
      }
      overlay_canvas.last_pos = hw->pos;
      ctx->at_pointer = right && menu_st->input_state.pointer.type == MENU_POINTER_MOUSE;
      ctx->anchor = hw->pos;
      ctx->tool_count = 0;
      ctx->gallery = ctx->style = ctx->bindings = false;
      ctx->multi = overlay_canvas.bank->marked_count > 1;
      overlay_canvas.tap_time = 0;
      ctx->builtin_groups = false;
      ctx->group_menu = CANVAS_GROUP_NONE;
      ctx->adding = tool == 5;
      ctx->pages = ctx->new_page = ctx->confirm_page = ctx->transfer = false;
      ctx->picker = MSG_UNKNOWN;
      ctx->confirm_discard = false;
#ifdef HAVE_RQR
      ctx->qr_options = false;
#endif
      ctx->open = true;
      ctx->target = !overlay_canvas.bank->empty_box;
      ctx->shape = ctx->target && !ctx->multi && *overlay_canvas.selection < n &&
            overlay_editor_can_adjust(*overlay_canvas.selection, OVERLAY_EDIT_SHAPE);
      ctx->can_link = ctx->target && overlay_canvas.bank->marked_count < 2
            && overlay_editor_can_link(*overlay_canvas.selection);
      ctx->destination = ctx->can_link ? overlay_editor_page_target(*overlay_canvas.selection)
            : overlay_editor_page_count();
      ctx->linked = ctx->destination < overlay_editor_page_count();
      ctx->redo = overlay_editor_can_redo();
      ctx->history = ctx->redo || overlay_editor_can_undo();
      ctx->discard = overlay_editor_can_discard();
      ctx->preview = overlay_canvas.test_press;
      ctx->quick_test = MSG_OVERLAY_EDIT_TEST;
#ifdef HAVE_RPNG
      ctx->trace = false;
      if (ctx->target && overlay_canvas.bank->marked_count < 2
            && *overlay_canvas.selection < n)
      {
         const char *art = overlay_editor_art(*overlay_canvas.selection);
         ctx->trace = *art && strncmp(art, "@shape/", 7)
               && image_texture_get_type(art) == IMAGE_TYPE_PNG;
      }
#endif
      if (ctx->target && *overlay_canvas.selection < n)
      {
         unsigned index = *overlay_canvas.selection;
         if (!ctx->multi)
            ctx->quick_test = overlay_canvas_test_action(index);
         ctx->preview |= ctx->quick_test != MSG_OVERLAY_EDIT_TEST;
         if (!ctx->multi && !ctx->preview)
         {
            char binding[48] = {0};
            overlay_editor_value(index, OVERLAY_EDIT_BINDING, binding, sizeof(binding));
            ctx->preview = *binding && strcmp(binding, "nul");
         }
         if (index < overlay_canvas.bank->prepared)
         {
            const struct overlay_v2_motion *motion = &overlay_canvas.bank->sprites[index].motion;
            ctx->preview |= motion->duration_ms && !motion->loop &&
                  (motion->scale != 1.0f || motion->opacity != 1.0f);
         }
         else
         {
            /* The menu may open before the first raster pass reaches this control. */
            unsigned trigger, duration;
            float scale, opacity;
            overlay_editor_animation(index, &trigger, &duration, &scale, &opacity);
            ctx->preview |= trigger == 1 && duration && (scale != 1.0f || opacity != 1.0f);
         }
      }
      ctx->focus = 0;
      if (tool == 6)
         overlay_canvas_pages(ctx, overlay_editor_page_index() / CANVAS_PAGE_ROWS * CANVAS_PAGE_ROWS);
      ctx->x = MAX(0.0f, MIN(1.0f, x));
      ctx->y = MAX(0.0f, MIN(1.0f, y));
      overlay_canvas.pressed = down;
      overlay_canvas.bank->refresh = true;
      overlay_canvas_publish();
      return;
   }
   /* The menu keyboard poll maps physical Delete to the Y bit. Latch it
    * across canvas rebuilds so holding the key removes the selection only once. */
   if (delete_down && !overlay_canvas.delete_held && action != MENU_ACTION_CANCEL)
   {
      unsigned *selection = overlay_canvas.selection;
      struct canvas_bank *bank = overlay_canvas.bank;
      overlay_canvas.delete_held = true;
      if (bank->empty_box || overlay_canvas.marquee)
         return;
      overlay_canvas_stop_drag();
      if (bank->marked_count > 1
            ? overlay_editor_remove_selection(bank->marked, n)
            : overlay_editor_remove(i))
      {
         n = overlay_editor_count();
         *selection = n ? MIN(i, n - 1) : 0;
         menu_overlay_canvas_open(selection);
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
      return;
   }
   overlay_canvas.delete_held = delete_down;
   if (tool == 3)
   {
      overlay_canvas.pressed = true;
      overlay_canvas_save(false);
      return;
   }
   if (action == MENU_ACTION_INFO || tool == 1)
   {
      overlay_canvas_cycle_background();
      overlay_canvas.bank->refresh = true;
      overlay_canvas.pressed = down;
   }
   if (action == MENU_ACTION_START)
   {
      if (i < n && !overlay_canvas.bank->empty_box && overlay_canvas.bank->marked_count < 2)
      {
         enum msg_hash_enums test = overlay_canvas_test_action(i);
         if (test != MSG_OVERLAY_EDIT_TEST)
         {
            overlay_canvas.pressed = down;
            overlay_canvas_quick_test(i, test);
            return;
         }
      }
      overlay_canvas.bank->refresh = true;
      overlay_canvas.test_press = !overlay_canvas.test_press;
      overlay_canvas.pressed = down;
   }
   if (action == MENU_ACTION_CANCEL
         || tool == 0)
   {
      overlay_canvas_close();
      menu_st->input_state.select_inhibit = true;
      menu_st->input_state.cancel_inhibit = true;
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      return;
   }
   overlay_canvas_prepare(menu_st->driver_ctx->set_texture != NULL);
#ifdef HAVE_RPNG
   if ((clip & (CANVAS_UNDO | CANVAS_REDO | CANVAS_TRACE |
            CANVAS_ROTATE | CANVAS_BACKGROUND)) && !overlay_canvas.dragging)
   {
      bool changed = false;
      enum msg_hash_enums feedback = MSG_OVERLAY_EDIT_ERROR;
      if (clip & CANVAS_UNDO)
         changed = overlay_editor_undo();
      else if (clip & CANVAS_REDO)
         changed = overlay_editor_redo();
      else if (!overlay_canvas.bank->empty_box && overlay_canvas.bank->marked_count < 2)
      {
         if (clip & CANVAS_BACKGROUND)
         {
            changed = overlay_editor_background(i);
            i = 0;
         }
         else if (clip & CANVAS_ROTATE)
            changed = overlay_editor_rotate(i);
         else
         {
            if (overlay_canvas_compare(i, &view, menu_st->driver_ctx->set_texture != NULL))
               return;
            feedback = MSG_OVERLAY_EDIT_TRACE_FAILED;
         }
      }
      if (changed)
      {
         n = overlay_editor_count();
         overlay_canvas_inserted(menu_st, n && i >= n ? n - 1 : i, true);
      }
      if (!changed)
      {
         const char *msg = msg_hash_to_str(feedback);
         runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
      return;
   }
#endif
   if (clip & (CANVAS_COPY_STYLE | CANVAS_PASTE_STYLE))
   {
      struct canvas_bank *bank = overlay_canvas.bank;
      bool multi = bank->marked_count > 1;
      bool copy = (clip & CANVAS_COPY_STYLE) != 0;
      if (overlay_canvas.pressed || overlay_canvas.gesture)
         return;
      if (!copy && !*overlay_canvas.copied_style.kind)
      {
         overlay_canvas_style_feedback(MSG_OVERLAY_STYLE_EMPTY);
         return;
      }
      if (bank->empty_box || i >= n || (copy && multi) ||
            (multi ? !overlay_canvas_all_adjustable(bank, OVERLAY_EDIT_FILL)
                   : !overlay_editor_can_adjust(i, OVERLAY_EDIT_FILL)))
      {
         overlay_canvas_style_feedback(copy ? MSG_OVERLAY_STYLE_SOURCE : MSG_OVERLAY_STYLE_TARGET);
         return;
      }
      /* Keyboard actions have no open panel to establish selection scope. */
      ctx->multi = multi;
      ctx->style = false;
      if (copy)
         overlay_canvas_tool_action(menu_st, dims, MSG_OVERLAY_EDIT_COPY_STYLE, MENU_ACTION_OK);
      if ((clip & CANVAS_PASTE_STYLE) && *overlay_canvas.copied_style.kind)
         overlay_canvas_tool_action(menu_st, dims, MSG_OVERLAY_EDIT_PASTE_STYLE, MENU_ACTION_OK);
      return;
   }
   if ((clip & CANVAS_COPY) && !overlay_canvas.bank->empty_box)
   {
      if (overlay_canvas.bank->marked_count > 1)
         overlay_editor_copy_selection(overlay_canvas.bank->marked, n);
      else
         overlay_editor_copy(i);
   }
   if (clip & CANVAS_PASTE)
   {
      unsigned pasted;
      if (menu_st->input_state.pointer.type == MENU_POINTER_DISABLED
            || x < 0 || x > 1 || y < 0 || y > 1)
      {
         x = y = 0.5f;
         overlay_canvas_unproject(&x, &y);
      }
#ifdef HAVE_RPNG
      if (overlay_canvas_import(menu_st, &view, x, y, NULL))
         return;
#endif
      if (x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f)
      {
         overlay_canvas_stop_drag();
         if (overlay_editor_paste(x, y, &pasted))
            overlay_canvas_inserted(menu_st, pasted, false);
      }
      return;
   }
   if (down && !overlay_canvas.pressed)
   {
      float cx, cy, rw, rh;
      float grip_x = (float)bar / (2 * view.w * overlay_canvas.camera.scale);
      float grip_y = (float)bar / (2 * view.h * overlay_canvas.camera.scale);
      bool selected = i < n && overlay_editor_bounds(i, true, &cx, &cy, &rw, &rh);
      if (selected)
         cx += overlay_editor_switch_offset(i);
      overlay_canvas.resizing = !overlay_canvas.bank->empty_box && overlay_canvas.bank->marked_count < 2 && selected &&
         x > cx && y > cy && fabsf(x - cx - rw) < grip_x && fabsf(y - cy - rh) < grip_y;
      overlay_canvas.tap_parent = false;
      overlay_canvas.dragging = overlay_canvas.resizing;
      if (!overlay_canvas.resizing)
      {
         overlay_canvas.dragging = overlay_canvas_pick(x, y, &cx, &cy, &rw, &rh);
         i = *overlay_canvas.selection;
      }
      if (!overlay_canvas.dragging
            && x >= 0 && x <= 1 && y >= 0 && y <= 1)
      {
         overlay_canvas.origin_x = x;
         overlay_canvas.origin_y = y;
         overlay_canvas.marquee = true;
         marquee_start = true;
      }
      if (overlay_canvas.dragging)
      {
         overlay_canvas.last_pos = hw->pos;
         overlay_canvas.origin_x = x;
         overlay_canvas.origin_y = y;
         overlay_canvas.cx = cx;
         overlay_canvas.cy = cy;
         overlay_canvas.w = rw;
         overlay_canvas.h = rh;
         if (!overlay_canvas.resizing && overlay_canvas.snap == 1)
            overlay_canvas_snap_selection(i);
      }
   }
   if (overlay_canvas.marquee)
   {
      if (marquee_start || ((down || !touch) && hw->pos != overlay_canvas.last_pos))
      {
         overlay_canvas_mark_box(overlay_canvas.bank, x, y);
         overlay_canvas.last_pos = hw->pos;
      }
      if (!down)
      {
         overlay_canvas.marquee = false;
         overlay_canvas.bank->refresh = true;
      }
   }
   if (down && overlay_canvas.dragging && hw->pos != overlay_canvas.last_pos
         && !overlay_editor_locked(i))
   {
      float dx = x - overlay_canvas.origin_x, dy = y - overlay_canvas.origin_y;
      if (overlay_canvas.tap_parent && fabsf(dx) * view.w < 3 && fabsf(dy) * view.h < 3)
         return;
      if (!overlay_canvas.gesture)
      {
         overlay_editor_begin_gesture();
         overlay_canvas.gesture = true;
      }
      overlay_canvas.tap_parent = false;
      overlay_canvas.last_pos = hw->pos;
      overlay_canvas.bank->refresh = true;
      overlay_canvas.bank->geometry_revision++;
      if (overlay_canvas.resizing)
      {
         if (overlay_editor_resize(i, overlay_canvas.w + dx, overlay_canvas.h + dy))
            overlay_canvas.bank->planned = false;
      }
      else if (overlay_canvas.snap_selection)
      {
         struct canvas_view scaled = view;
         float tx = overlay_canvas.snap_x + dx;
         float ty = overlay_canvas.snap_y + dy;
         bool moved;
         scaled.w = MAX(1, (int)(view.w * overlay_canvas.camera.scale));
         scaled.h = MAX(1, (int)(view.h * overlay_canvas.camera.scale));
         overlay_canvas_snap(&scaled, i, &tx, &ty);
         tx += overlay_canvas.cx - overlay_canvas.snap_x;
         ty += overlay_canvas.cy - overlay_canvas.snap_y;
         if (overlay_canvas.bank->marked_count > 1)
         {
            /* Use the original pointer anchor so small motions can escape
             * the magnet even if the previous update snapped in place. */
            float cx, cy, rw, rh;
            moved = overlay_editor_bounds(i, true, &cx, &cy, &rw, &rh) &&
                  overlay_editor_move_selection(overlay_canvas.bank->marked, n, tx-cx, ty-cy);
         }
         else
            moved = overlay_editor_place(i, tx, ty);
         if (!moved)
         {
            overlay_canvas.guide_x = overlay_canvas.guide_y = -1;
            memset(overlay_canvas.gaps, 0, sizeof(overlay_canvas.gaps));
         }
      }
      else if (overlay_canvas.bank->marked_count > 1)
      {
         overlay_editor_move_selection(overlay_canvas.bank->marked, n, dx, dy);
         overlay_canvas.origin_x = x;
         overlay_canvas.origin_y = y;
      }
      else
      {
         float tx = overlay_canvas.cx + dx, ty = overlay_canvas.cy + dy;
         if (overlay_canvas.snap)
         {
            struct canvas_view scaled = view;
            scaled.w = (int)(scaled.w * overlay_canvas.camera.scale);
            scaled.h = (int)(scaled.h * overlay_canvas.camera.scale);
            overlay_canvas_snap(&scaled, i, &tx, &ty);
         }
         overlay_editor_place(i, tx, ty);
      }
   }
   if (!down && overlay_canvas.dragging)
   {
      if (!overlay_canvas.gesture && !overlay_canvas.resizing && overlay_canvas.bank->marked_count < 2)
      {
         uint32_t pos = overlay_canvas.last_pos;
         retro_time_t now = menu_st->current_time_us;
         int slop = MAX(6, bar / 3);
         if (overlay_canvas.tap_time && now > overlay_canvas.tap_time &&
               now - overlay_canvas.tap_time <= 350000 && overlay_canvas.tap_index == i &&
               abs((int)VIDEO_POS_X(pos) - (int)VIDEO_POS_X(overlay_canvas.tap_pos)) <= slop &&
               abs((int)VIDEO_POS_Y(pos) - (int)VIDEO_POS_Y(overlay_canvas.tap_pos)) <= slop)
         {
            overlay_canvas_stop_drag();
            overlay_canvas.tap_time = 0;
            overlay_canvas.pressed = false;
            memset(ctx, 0, sizeof(*ctx));
            ctx->target = true;
            ctx->at_pointer = !touch;
            ctx->anchor = pos;
            overlay_canvas_tool_action(menu_st, dims, MSG_OVERLAY_EDIT_TOOLS, MENU_ACTION_OK);
            return;
         }
         overlay_canvas.tap_time = now;
         overlay_canvas.tap_index = i;
         overlay_canvas.tap_pos = pos;
      }
      else
         overlay_canvas.tap_time = 0;
      if (overlay_canvas.tap_parent)
      {
         *overlay_canvas.selection = overlay_editor_group_parent(i);
         overlay_canvas.bank->refresh = true;
      }
      if (overlay_canvas.guide_x >= 0 || overlay_canvas.guide_y >= 0)
         overlay_canvas.bank->refresh = true;
      overlay_canvas_stop_drag();
   }
   overlay_canvas.pressed = down;
   if (action != MENU_ACTION_NOOP)
      overlay_canvas.bank->refresh = true;
   if (action == MENU_ACTION_OK && n)
   {
      overlay_canvas_unmark(overlay_canvas.bank);
      *overlay_canvas.selection = (i + 1) % n;
   }
   else if (!overlay_canvas.bank->empty_box &&
         (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT ||
          action == MENU_ACTION_UP   || action == MENU_ACTION_DOWN))
   {
      bool horizontal = action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT;
      int delta = (action == MENU_ACTION_LEFT || action == MENU_ACTION_UP) ? -1 : 1;
      overlay_canvas.bank->geometry_revision++;
      if (overlay_canvas.bank->marked_count > 1)
      {
         float step = delta * OVERLAY_EDITOR_ADJUST_STEP;
         overlay_editor_move_selection(overlay_canvas.bank->marked, n,
               horizontal ? step : 0, horizontal ? 0 : step);
      }
      else
         overlay_editor_adjust(i, horizontal ? OVERLAY_EDIT_X : OVERLAY_EDIT_Y, delta);
   }
   overlay_canvas_resize_preview(&view, menu_st->driver_ctx->set_texture != NULL);
   overlay_canvas_publish();
}

/* CPU menus blend into the framebuffer loan; GPU menus borrow the
 * uploaded texture. Both sample the same clipped region. */
static void overlay_canvas_sprite(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_span_t blend, const float crop[4],
      const struct canvas_control *c, int x, int y, unsigned w, unsigned h)
{
   const struct texture_image *img;
   unsigned row;
   if (!w || !h)
      return;
   if (c->texture)
   {
      struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
      gfx_display_ctx_draw_t draw = {0};
      struct video_coords coords = {0};
      float uv[8];
      unsigned corner;
      const float *base;
      float white[] = {1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1};
      if (c->tint)
      {
         white[0] = white[4] = white[8]  = white[12] = (c->tint >> 16) / 255.0f;
         white[1] = white[5] = white[9]  = white[13] = ((c->tint >> 8) & 255) / 255.0f;
         white[2] = white[6] = white[10] = white[14] = (c->tint & 255) / 255.0f;
      }
      white[3] = white[7] = white[11] = white[15] = c->opacity;
      gfx_display_flush_batch(gpu->disp);
      coords.vertices = 4;
      coords.color = white;
      if (crop[0] > 0.0f || crop[1] > 0.0f || crop[2] < 1.0f || crop[3] < 1.0f)
      {
         static const float standard[] = {0,1, 1,1, 0,0, 1,0};
         base = gpu->disp->dispctx->get_default_tex_coords
            ? gpu->disp->dispctx->get_default_tex_coords() : NULL;
         if (!base)
            base = standard;
         for (corner = 0; corner < 4; corner++)
         {
            uv[2*corner] = base[2*corner] ? crop[2] : crop[0];
            uv[2*corner+1] = base[2*corner+1] ? crop[3] : crop[1];
         }
         coords.tex_coord = uv;
      }
      draw.coords = &coords;
      draw.scale_factor = 1.0f;
      draw.texture = c->texture;
      draw.pos = VIDEO_POS_PACK(x, VIDEO_SCALE_H(dims) - y - h);
      draw.dims = VIDEO_SCALE_PACK(w, h);
      gfx_display_blend_begin(gpu->disp->dispctx, gpu->userdata);
      gfx_display_draw(gpu->disp->dispctx, &draw, gpu->userdata, dims);
      gfx_display_blend_end(gpu->disp->dispctx, gpu->userdata);
      return;
   }
   if (!(img = c->software))
      return;
   for (row = 0; row < h; row++)
   {
      unsigned sy = (unsigned)((crop[1] + (row + 0.5f) * (crop[3]-crop[1]) / h) * img->height);
      float sx = crop[0] * img->width;
      float step = (crop[2]-crop[0]) * img->width / w;
      const uint32_t *pixels = img->pixels + MIN(sy, img->height-1) * (size_t)img->width;
      unsigned col = 0;
      while (col < w)
      {
         uint32_t pixel = pixels[MIN(img->width-1, (unsigned)(sx + (col + 0.5f) * step))];
         unsigned end = col + 1;
         while (end < w && pixels[MIN(img->width-1, (unsigned)(sx + (end + 0.5f) * step))] == pixel)
            end++;
         if (pixel >> 24)
         {
            unsigned a = MIN(255u, (unsigned)((pixel >> 24) * c->opacity));
            uint32_t argb = (pixel & 0xffffffu) | (a << 24);
            if (c->tint)
            {
               unsigned s;
               argb = a << 24;
               for (s = 0; s < 24; s += 8)
                  argb |= ((((pixel >> s) & 255) * ((c->tint >> s) & 255) + 127) / 255) << s;
            }
            if (a == 255)
               rect(ctx, dims, x + col, y + row, end - col, 1, argb);
            else if (a && blend)
               blend(ctx, dims, x + col, y + row, end - col, argb);
         }
         col = end;
      }
   }
}

static void overlay_canvas_color_footer(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_panel *p,
      int y, unsigned focus, unsigned first, enum msg_hash_enums action)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      int x = p->x + (i ? p->w / 2 : 0);
      int w = i ? p->w - p->w / 2 : p->w / 2;
      bool active = focus == first + i;
      rect(ctx, dims, x, y, w, p->row, active ? 0xff48dacc : 0xff343c47);
      label(ctx, dims, x + w / 2, y + p->row / 2, MAX(1, MIN(w / 6, p->row / 3)),
            msg_hash_to_str(i ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL : action),
            active ? 0xff101418 : 0xffffffff);
   }
}

static void overlay_canvas_color_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_context *c)
{
   struct canvas_panel p;
   char text[16];
   unsigned i;
   int left, span, font;
   overlay_canvas_color_layout(dims, &p, c);
   left = p.x + p.w / 4;
   span = MAX(1, p.w - p.w / 4 - p.w / 16);
   font = MAX(1, MIN(p.w / 16, p.row / 3));
   rect(ctx, dims, p.x, p.y, p.w, p.row * 5, 0xff343c47);
   snprintf(text, sizeof(text), "#%08lX", (unsigned long)c->color);
   rect(ctx, dims, p.x, p.y, p.w / 3, p.row,
         c->channel == 6 ? 0xff48dacc : 0xff24303c);
   label(ctx, dims, p.x + p.w / 6, p.y + p.row / 2, MAX(1, MIN(font, p.w / 20)),
         c->hsv ? "HSV / RGB" : "RGB / HSV", c->channel == 6 ? 0xff101418 : 0xff48dacc);
   label(ctx, dims, p.x + p.w / 2, p.y + p.row / 2, MAX(1, MIN(font, p.w / 20)),
         text, 0xffffffff);
   /* Composite the draft over both dark and light backgrounds. */
   for (i = 0; i < 2; i++)
   {
      unsigned shift, a = c->color & 255, bg = i ? 238 : 28;
      uint32_t sample = 0xff000000u;
      for (shift = 0; shift < 24; shift += 8)
         sample |= ((((c->color >> (shift + 8)) & 255) * a + bg * (255 - a) + 127) / 255) << shift;
      rect(ctx, dims, p.x + p.w * 2 / 3 + i * (p.w / 6), p.y + p.row / 8,
            p.w / 6, p.row * 3 / 4, sample);
   }
   for (i = 0; i < 4; i++)
   {
      static const uint32_t colors[] = {0xffff7070, 0xff72ce8c, 0xff65aaff, 0xffffffff};
      unsigned value = overlay_canvas_color_value(c, i);
      int limit = overlay_canvas_color_max(c, i);
      int y = p.y + (i + 1) * p.row;
      int thumb = MAX(1, MIN(span, p.row / 10));
      int offset = ((span - thumb) * value + limit / 2) / limit;
      if (i == c->channel)
         rect(ctx, dims, p.x, y, p.w, p.row, 0xff506372);
      snprintf(text, sizeof(text), "%c %u%s", (c->hsv ? "HSVA" : "RGBA")[i],
            value, limit == 100 ? "%" : "");
      label(ctx, dims, p.x + p.w / 8, y + p.row / 2, font, text, 0xffffffff);
      if (c->hsv && i < 3)
      {
         int k, steps = MIN(24, span);
         for (k = 0; k < steps; k++)
         {
            int x = k * span / steps;
            float t = (float)k / MAX(1, steps - 1);
            uint32_t rgb = overlay_canvas_hsv_rgb(i ? c->hue : 359 * t,
                  !i ? 1 : i == 1 ? t : c->saturation, i == 2 ? t : 1);
            rect(ctx, dims, left + x, y + p.row * 3 / 8, (k + 1) * span / steps - x,
                  MAX(1, p.row / 4), 0xff000000u | rgb);
         }
      }
      else
      {
         rect(ctx, dims, left, y + p.row * 3 / 8, span, MAX(1, p.row / 4), 0xff19232e);
         if (offset)
            rect(ctx, dims, left, y + p.row * 3 / 8, offset, MAX(1, p.row / 4), colors[i]);
      }
      rect(ctx, dims, left + offset, y + p.row / 5, thumb, MAX(1, p.row * 3 / 5),
            i == c->channel ? 0xff48dacc : 0xffffffff);
   }
   overlay_canvas_color_footer(ctx, dims, rect, label, &p, p.y + 5 * p.row,
         c->channel, 4, MSG_OVERLAY_EDIT_APPLY_COLOR);
}

/* Plot normalized input and output in the same space. Reuse the frame
 * snapshot and grid primitives on both software and hardware menus. */
static void overlay_canvas_stick_plot(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label,
      const struct canvas_context *test, const struct canvas_panel *panel)
{
   static const float quadrant[][2] = {
      {1, 0}, {0.92388f, 0.38268f}, {0.70711f, 0.70711f}, {0.38268f, 0.92388f}
   };
   int row = panel->row;
   int cx = panel->x + panel->w / 2, cy = panel->y + 2 * row;
   int u = MAX(1, row / 24), r = MIN(row * 7 / 4, 2 * row - 4 * u);
   int x, y;
   char values[48];
   if (row < 8)
      return;
   rect(ctx, dims, panel->x, panel->y, panel->w, 5 * row, 0xff172028);
   rect(ctx, dims, cx - r, cy, 2 * r + 1, u, 0xff526575);
   rect(ctx, dims, cx, cy - r, u, 2 * r + 1, 0xff526575);
   /* Sample the same limit as gameplay for the gate outline or stops. */
   if (test->stick.gate)
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(quadrant); i++)
      {
         float gx = 2*quadrant[i][0], gy = 2*quadrant[i][1];
         int a, b;
         if (test->stick.gate == OVERLAY_GATE_FOUR && i)
            continue;
         if (test->stick.gate == OVERLAY_GATE_EIGHT && (i & 1))
            continue;
         overlay_stick_limit(test->stick.gate, &gx, &gy);
         a = (int)(r*gx + 0.5f);
         b = (int)(r*gy + 0.5f);
         rect(ctx, dims, cx+a-u, cy+b-u, 2*u, 2*u, 0xff92a8bd);
         rect(ctx, dims, cx-b-u, cy+a-u, 2*u, 2*u, 0xff92a8bd);
         rect(ctx, dims, cx-a-u, cy-b-u, 2*u, 2*u, 0xff92a8bd);
         rect(ctx, dims, cx+b-u, cy-a-u, 2*u, 2*u, 0xff92a8bd);
      }
   }
   if (test->stick.deadzone)
   {
      unsigned i;
      float radius = r * test->stick.deadzone * 0.01f;
      for (i = 0; i < ARRAY_SIZE(quadrant); i++)
      {
         int a = (int)(radius * quadrant[i][0] + 0.5f);
         int b = (int)(radius * quadrant[i][1] + 0.5f);
         rect(ctx, dims, cx+a-u, cy+b-u, 2*u, 2*u, 0xffedb857);
         rect(ctx, dims, cx-b-u, cy+a-u, 2*u, 2*u, 0xffedb857);
         rect(ctx, dims, cx-a-u, cy-b-u, 2*u, 2*u, 0xffedb857);
         rect(ctx, dims, cx+b-u, cy-a-u, 2*u, 2*u, 0xffedb857);
      }
   }
   x = cx + (int)(r * MAX(-1.0f, MIN(1.0f, test->stick_x)));
   y = cy + (int)(r * MAX(-1.0f, MIN(1.0f, test->stick_y)));
   rect(ctx, dims, x - 4*u, y - u, 8*u, 2*u, 0xffffffff);
   rect(ctx, dims, x - u, y - 4*u, 2*u, 8*u, 0xffffffff);
   x = cx + (int)(r * test->stick_out_x);
   y = cy + (int)(r * test->stick_out_y);
   rect(ctx, dims, x - 2*u, y - 2*u, 4*u, 4*u, 0xff48dacc);
   snprintf(values, sizeof(values), "%s  X %+d%%   Y %+d%%",
         test->grip_pressed ? test->grip_label : "",
         (int)(test->stick_out_x * 100), (int)(test->stick_out_y * 100));
   label(ctx, dims, cx, panel->y + 4 * row + row / 2, row / 3, values, 0xff48dacc);
   rect(ctx, dims, panel->x, panel->y + 5 * row, panel->w, row, 0xff343c47);
   label(ctx, dims, cx, panel->y + 5 * row + row / 2, row / 3,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xffffffff);
}

static void overlay_canvas_draw_groups(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend,
      const struct canvas_frame *frame, const struct canvas_panel *panel)
{
   const struct canvas_context *context = &frame->context;
   const struct canvas_labels *labels = &canvas_labels_pool[context->label_slot];
   int row = panel->row, gap = MAX(1, row / 12);
   unsigned i;
   if (row < 4 || panel->w < 24)
      return;
   for (i = 0; i < OVERLAY_EDITOR_GROUP_SLOTS; i++)
   {
      const struct overlay_group_preview *group = &labels->groups[i];
      int col = i % 3, x = panel->x + col * panel->w / 3;
      int width = panel->x + (col + 1) * panel->w / 3 - x;
      int y = panel->y + (i / 3) * row * 3;
      int side = MIN(width - gap * 4, row * 2 - gap * 2);
      int left = x + (width - side) / 2, top = y + gap * 2;
      bool focused = context->focus == i;
      bool source = context->group_operation != MSG_UNKNOWN && context->group_slot == i;
      bool blocked = context->group_operation == MSG_OVERLAY_EDIT_GROUP_DUPLICATE &&
            (context->group_mask & (1u << i));
      uint32_t ink = source ? 0xffffb858 : blocked ? 0xff748091 :
            focused ? 0xff48dacc : 0xffb3c9df;
      char title[96];
      unsigned j;
      rect(ctx, dims, x, y, width, row * 3, (focused || source) ? ink : 0xff111820);
      rect(ctx, dims, x + gap, y + gap, width - gap * 2, row * 3 - gap * 2,
            focused ? 0xff154451 : 0xff242e39);
      if (!(context->group_mask & (1u << i)))
         label(ctx, dims, x + width / 2, y + row, row, "+", ink);
      else if (!group->count)
         label(ctx, dims, x + width / 2, y + row, row, "?", ink);
      for (j = 0; j < group->count; j++)
      {
         const float *b = group->bounds[j];
         int l = MAX(0, (int)((b[0] - b[2]) * side));
         int t = MAX(0, (int)((b[1] - b[3]) * side));
         int r = MIN(side, (int)((b[0] + b[2]) * side) + 1);
         int bottom = MIN(side, (int)((b[1] + b[3]) * side) + 1);
         if (r > l && bottom > t)
         {
            unsigned k = labels->art_index[i][j];
            if (k < CANVAS_GROUP_ART &&
                  (frame->group_art[k].texture || frame->group_art[k].software))
            {
               static const float crop[4] = {0, 0, 1, 1};
               overlay_canvas_sprite(ctx, dims, rect, blend, crop,
                     &frame->group_art[k], left + l, top + t, r - l, bottom - t);
               continue;
            }
            rect(ctx, dims, left + l, top + t, r - l, bottom - t, ink);
            if (r - l > gap * 2 && bottom - t > gap * 2)
               rect(ctx, dims, left + l + gap, top + t + gap,
                     r - l - gap * 2, bottom - t - gap * 2, 0xff101820);
         }
      }
      if (context->builtin_groups)
         snprintf(title, sizeof(title), "%s", msg_hash_to_str(canvas_builtin_groups[i].label));
      else if (*group->name)
      {
         size_t len = strlen(group->name);
         /* Keep the caption legible and never cut a UTF-8 sequence. */
         if (len > 18)
         {
            len = 15;
            while (len && ((unsigned char)group->name[len] & 0xc0) == 0x80)
               len--;
         }
         snprintf(title, sizeof(title), "%u  %.*s%s", i + 1, (int)len,
               group->name, group->name[len] ? "..." : "");
      }
      else
         snprintf(title, sizeof(title), msg_hash_to_str(overlay_canvas_choice(context, i)), i + 1);
      label(ctx, dims, x + width / 2, y + row * 5 / 2,
            MAX(1, MIN(row / 2, (int)(width * 3 / (2 * (strlen(title) + 1))))),
            title, 0xffffffff);
   }
}

static void overlay_canvas_draw_pages(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label,
      const struct canvas_context *context, const struct canvas_panel *panel)
{
   const struct canvas_labels *labels = &canvas_labels_pool[context->label_slot];
   int row = panel->row, width = panel->w / 2;
   unsigned i;
   if (row < 4 || width < 12)
      return;
   for (i = 0; i < 2; i++)
   {
      bool create = i >= context->page_count;
      bool focus = i == context->focus;
      const struct canvas_page_card *card = &labels->cards[create ? 0 : i];
      const char *title = create ? msg_hash_to_str(overlay_canvas_choice(context, i))
            : labels->rows[i];
      float aspect = create ? (context->fit_portrait ? 0.5625f : 1.7778f) : card->aspect;
      int left = panel->x + i * width, top = panel->y;
      int gap = MAX(1, row / 12), w, h, x, y;
      unsigned j;
      if (!(aspect >= 0.1f && aspect <= 10.0f))
         aspect = 1;
      w = MAX(1, MIN(width - gap * 6, (int)((3 * row - gap * 4) * aspect)));
      h = MAX(1, (int)(w / aspect));
      x = left + (width - w) / 2;
      y = top + (3 * row - h) / 2;
      rect(ctx, dims, left, top, width, row * 4, focus ? 0xff48dacc : 0xff101418);
      rect(ctx, dims, left + gap, top + gap, width - gap * 2, row * 4 - gap * 2,
            focus ? 0xff154451 : 0xff242e39);
      rect(ctx, dims, x, y, w, h, 0xff101820);
      if (create)
      {
         int radius = MAX(1, MIN(w, h) / 5);
         rect(ctx, dims, x + w/2 - radius, y + h/2, 2 * radius, gap, 0xff48dacc);
         rect(ctx, dims, x + w/2, y + h/2 - radius, gap, 2 * radius, 0xff48dacc);
      }
      for (j = 0; !create && j < card->count; j++)
      {
         const float *b = card->bounds[j];
         int l = MAX(0, (int)((b[0] - b[2]) * w));
         int t = MAX(0, (int)((b[1] - b[3]) * h));
         int r = MIN(w, (int)((b[0] + b[2]) * w) + 1);
         int bottom = MIN(h, (int)((b[1] + b[3]) * h) + 1);
         rect(ctx, dims, x + l, y + t, r - l, bottom - t,
               context->page_current == i ? 0xff48dacc : 0xffb3c9df);
      }
      label(ctx, dims, left + width / 2, top + 7 * row / 2,
            MIN(row / 2, width / 14), title, 0xffffffff);
   }
}

static void overlay_canvas_snap_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, const struct canvas_frame *frame)
{
   static const enum msg_hash_enums modes[] = {
      MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK, MSG_OVERLAY_EDIT_NO_SNAP,
      MSG_OVERLAY_EDIT_SNAP, MSG_OVERLAY_EDIT_GRID, MSG_OVERLAY_EDIT_ZOOM,
      MSG_OVERLAY_EDIT_LAYERS
   };
   int width = VIDEO_SCALE_W(dims), bar = overlay_canvas_bar(VIDEO_SCALE_H(dims));
   unsigned j;
   for (j = 0; j < ARRAY_SIZE(modes); j++)
   {
      int left = width*j/6, span = width*(j+1)/6 - left;
      bool active = j == frame->snap_mode + 1;
      const char *text = msg_hash_to_str(modes[j]);
      int font = MAX(1, MIN(bar*2/5, span / (int)MAX(1, strlen(text))));
      if (span < 4)
         continue;
      if (j == frame->snap_focus)
         rect(ctx, dims, left, 0, span, bar, 0xff21505b);
      if (active)
         rect(ctx, dims, left, bar-3, span, 3, 0xff48dacc);
      label(ctx, dims, left + span/2, j < 2 ? bar/2 : bar/4,
            font, text, active ? 0xff48dacc : 0xffffffff);
      if (j >= 2)
      {
         char value[32];
         if (j == 2)
            snprintf(value, sizeof(value), "%u px", frame->snap_radius);
         else if (j == 5)
            snprintf(value, sizeof(value), "%u", frame->count);
         else if (j == 4)
            snprintf(value, sizeof(value), "%d%%", (int)(100*frame->camera.scale));
         else
            snprintf(value, sizeof(value), "%s", frame->grid_divisions == 40 ? "2.5%" :
                  frame->grid_divisions == 10 ? "10%" : "5%");
         label(ctx, dims, left + span/2, bar*7/10, MAX(1, MIN(bar/3, span/6)),
               value, 0xffffffff);
      }
   }
}

/* Isolation affects only the panel preview, never saved artwork. */
static bool overlay_canvas_isolated_out(const struct canvas_frame *frame, unsigned i)
{
   return frame->layers.open && frame->layers.isolate &&
         !(frame->layers.selected_count ? frame->controls[i].marked : i == frame->selected);
}

static void overlay_canvas_layers_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend,
      const struct canvas_frame *frame)
{
   static const float full[] = {0, 0, 1, 1};
   const struct canvas_layers *l = &frame->layers;
   struct canvas_layer_panel p;
   unsigned i, n = frame->count, selected = frame->selected;
   int x, w, h = VIDEO_SCALE_H(dims), font;
   char title[96];
   uint32_t accent = 0xff48dacc;
   bool locked;
   overlay_canvas_layer_layout(dims, l->left, &p);
   x = p.x;
   w = p.w;
   if (w < 80 || p.row < 12 || selected >= n)
      return;
   locked = l->row >= l->first && l->row-l->first < CANVAS_LAYER_ROWS &&
         l->locked[l->row-l->first];
   font = MAX(1, MIN(p.bar/2, w/24));
   rect(ctx, dims, x, 0, w, h, 0xff161e27);
   rect(ctx, dims, x, 0, w, p.bar, 0xff31404e);
   if (l->selected_count)
      snprintf(title, sizeof(title), msg_hash_to_str(MSG_OVERLAY_EDIT_SELECTED_COUNT),
            l->selected_count);
   else
      snprintf(title, sizeof(title), "%s   %u / %u",
            msg_hash_to_str(MSG_OVERLAY_EDIT_LAYERS), l->total ? l->row+1 : 0, l->total);
   label(ctx, dims, x+w/8, p.bar/2, font,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xffffffff);
   label(ctx, dims, x+w/2, p.bar/2, font, title, accent);
   label(ctx, dims, x+13*w/16, p.bar/2, font, "<", l->first ? 0xffffffff : 0xff758391);
   label(ctx, dims, x+15*w/16, p.bar/2, font, ">",
         l->first+CANVAS_LAYER_ROWS < l->total ? 0xffffffff : 0xff758391);
   for (i = 0; i < CANVAS_LAYER_ROWS && l->first+i < l->total; i++)
   {
      unsigned id = l->ids[i];
      const struct canvas_control *c = &frame->controls[id];
      int y = p.bar + p.row*i, mid = y+p.row/2;
      int side = MIN(p.row*3/4, w/6);
      int thumb = x + w/8;
      int unit = MAX(1, side/12);
      int height = MIN(font, (int)(w*3 / (4*MAX(1, strlen(l->names[i])))));
      uint32_t ink = c->hidden ? 0xff9aaab9 : id == selected ? accent : 0xffffffff;
      rect(ctx, dims, x, y, w, p.row-1, id == selected ? 0xff1d4651 : 0xff222d39);
      if (id == selected)
         rect(ctx, dims, x, y, MAX(1,w/100), p.row-1, accent);
      rect(ctx, dims, thumb-side/2, mid-side/2, side, side, 0xff111820);
      if ((c->texture || c->software) && c->bounds[2] > 0 && c->bounds[3] > 0)
      {
         float ratio = c->bounds[2] * frame->aspect / c->bounds[3];
         int a = MAX(1, (int)(side * MIN(1.0f, ratio)));
         int b = MAX(1, (int)(side / MAX(1.0f, ratio)));
         overlay_canvas_sprite(ctx, dims, rect, blend, full, c, thumb-a/2, mid-b/2, a, b);
      }
      else
         label(ctx, dims, thumb, mid, font, "-", 0xffadb6c0);
      label(ctx, dims, x+7*w/16, mid, MAX(1, height), l->names[i], ink);
      {
         int cx = x+11*w/12, r = MAX(3, side/5);
         bool partial = l->folded[i] && l->checks[i] < l->members[i];
         rect(ctx, dims, cx-r, mid-r, 2*r, 2*r, l->checks[i] ? accent : 0xff85939e);
         rect(ctx, dims, cx-r+1, mid-r+1, 2*r-2, 2*r-2, 0xff16232e);
         if (l->checks[i])
         {
            int j;
            if (partial)
               rect(ctx, dims, cx-r/2, mid-1, r, 2, accent);
            else
               for (j = -r/2; j <= r/2; j++)
                  rect(ctx, dims, cx+j, mid+r/3-abs(j+r/5), 1, MAX(1,r/4), accent);
         }
      }
      if (l->members[i] > 1)
      {
         char count[24];
         snprintf(count, sizeof(count), "%s%u", l->folded[i] ? "+" : "", l->members[i]);
         label(ctx, dims, x+11*w/16, mid, MAX(1,font*3/4), count, accent);
      }
      if (l->dragging && l->target == l->first+i && l->target != l->row)
         rect(ctx, dims, x, y + (l->target > l->row ? p.row-4 : 0), w, 4, accent);
      if (c->hidden)
      {
         int j;
         for (j = -3; j <= 3; j++)
            rect(ctx, dims, thumb+j*unit, mid-j*unit, unit+1, unit+1, 0xffffb859);
      }
      if (l->locked[i])
      {
         int cx = x+19*w/24;
         rect(ctx, dims, cx-2*unit, mid-3*unit, 4*unit, 4*unit, 0xffffce64);
         rect(ctx, dims, cx-unit, mid-2*unit, 2*unit, 2*unit, 0xff222d39);
         rect(ctx, dims, cx-3*unit, mid, 6*unit, 4*unit, 0xffffce64);
      }
   }
   if (l->dragging)
   {
      const struct canvas_control *source = &frame->controls[selected];
      int side = MIN(p.row, w/5);
      if (source->texture || source->software)
         overlay_canvas_sprite(ctx, dims, rect, blend, full, source,
               x+w/2-side/2, p.bottom+p.row-side/2, side, side);
      return;
   }
   if (*l->query)
      snprintf(title, sizeof(title), "%.90s  [x]", l->query);
   for (i = 0; i < 3; i++)
   {
      const char *text = !i ? (*l->query ? title :
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH)) :
            i == 1 ? msg_hash_to_str((enum msg_hash_enums)(MSG_OVERLAY_EDIT_FILTER_ALL + l->filter)) :
            msg_hash_to_str(l->isolate ? MSG_OVERLAY_EDIT_FILTER_RESTORE : MSG_OVERLAY_EDIT_FILTER_SOLO);
      int y = p.bottom + 2*p.row;
      int size = MIN(font, (int)(w / (2*MAX(1, strlen(text)))));
      bool active = !i ? *l->query != 0 : i == 1 ? l->filter != 0 : l->isolate;
      rect(ctx, dims, x+i*w/3+2, y+2, w/3-4, p.row-4, active ? 0xff245763 : 0xff344353);
      label(ctx, dims, x+(2*i+1)*w/6, y+p.row/2, MAX(1,size), text, active ? accent : 0xffffffff);
   }
   if (!l->total)
   {
      label(ctx, dims, x+w/2, h/2, font,
            msg_hash_to_str(MSG_OVERLAY_EDIT_FILTER_EMPTY), 0xffadb6c0);
      return;
   }
   if (l->row < l->first || l->row-l->first >= CANVAS_LAYER_ROWS)
      return;
   for (i = 0; i < (l->selected_count ? 4u : 6u); i++)
   {
      unsigned slot = l->row-l->first;
      unsigned cols = l->selected_count ? 2 : 3;
      bool disabled = (i == 5 && l->members[slot] < 2) ||
            (!l->selected_count && i >= 3 && overlay_canvas_filtered(l));
      bool many = l->selected_count || l->folded[slot];
      bool hidden = many ? l->all_hidden : frame->controls[selected].hidden;
      enum msg_hash_enums id = !i ? (hidden ?
            MSG_OVERLAY_EDIT_SHOW_ART : MSG_OVERLAY_EDIT_HIDE_ART) :
            i == 1 ? ((many ? l->all_locked : locked) ?
                  MSG_OVERLAY_EDIT_UNLOCK : MSG_OVERLAY_EDIT_LOCK) :
            l->selected_count ? (i == 2 ? (overlay_canvas_filtered(l) ?
                  MSG_OVERLAY_EDIT_FILTER_MATCHES : MSG_OVERLAY_EDIT_SELECT_ALL) :
                  MSG_OVERLAY_EDIT_CLEAR_SELECTION) :
            i == 2 ? (l->folded[slot] ? MSG_OVERLAY_EDIT_GROUP_RENAME : MSG_OVERLAY_EDIT_RENAME_LAYER) :
            i == 3 ? MSG_OVERLAY_EDIT_FRONT :
            i == 4 ? MSG_OVERLAY_EDIT_BACK :
            l->folded[slot] ? MSG_OVERLAY_EDIT_UNFOLD : MSG_OVERLAY_EDIT_FOLD;
      const char *text = msg_hash_to_str(id);
      int left = x + (i%cols)*w/cols, y = p.bottom + (i/cols)*p.row;
      int height = MIN(font, (int)(w / (2*MAX(1, strlen(text)))));
      rect(ctx, dims, left+2, y+2, w/cols-4, p.row-4,
            l->action == i ? 0xff245763 : 0xff344353);
      label(ctx, dims, left+w/(2*cols), y+p.row/2, MAX(1,height), text,
            disabled ? 0xff85939e : l->action == i ? accent : 0xffffffff);
   }
}

static void overlay_canvas_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend,
      const struct canvas_frame *frame, bool game)
{
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   unsigned n = frame->count, i;
   struct canvas_view view;
   int bar;
   const struct canvas_camera *cam = &frame->camera;
   overlay_canvas_view(dims, frame->aspect, &view);
   bar = view.bar;
   if ((int)h <= bar || w < 1)
      return;
   if (frame->style_focus)
   {
      overlay_canvas_style_selector_draw(ctx, dims, rect, label, blend, frame);
      return;
   }
   if (frame->repeat.batch_count && frame->repeat.reviewing)
   {
      overlay_canvas_review_draw(ctx, dims, rect, label, frame);
      return;
   }
   if ((frame->repeat.copies || frame->repeat.direct) && frame->repeat.picking)
   {
      overlay_canvas_picker_draw(ctx, dims, rect, label, &frame->repeat);
      return;
   }
#ifdef HAVE_RQR
   if (frame->qr.mode)
   {
      overlay_canvas_qr_draw(ctx, dims, rect, label, &frame->qr);
      return;
   }
#endif
   if (frame->comparison.preview && frame->selected < n)
   {
      static const float full[4] = {0, 0, 1, 1};
      const struct canvas_preview *p = frame->comparison.preview;
      bool stacked = h > w;
      int row = overlay_canvas_compare_bar(dims);
      int pw = stacked ? w : w / 2;
      int ph = ((int)h - row) / (stacked ? 2 : 1);
      float scale = MIN((float)(pw - row / 2) / p->width,
            (float)(ph - row - row / 2) / p->height);
      int rw = MAX(1, (int)(p->width * scale));
      int rh = MAX(1, (int)(p->height * scale));
      rect(ctx, dims, 0, 0, w, h, frame->light ? 0xffe6e2d7u : 0xff191e24u);
      if (pw < 1 || ph <= row)
         return;
      for (i = 0; i < 2; i++)
      {
         int left = i && !stacked ? pw : 0;
         int top = i && stacked ? ph : 0;
         int button = i ? w / 2 : 0;
         bool focus = i == (unsigned)frame->apply;
         const struct canvas_control *c = i ? &frame->comparison
               : &frame->controls[frame->selected];
         rect(ctx, dims, left, top, pw, row, 0xff343c47);
         label(ctx, dims, left + pw / 2, top + row / 2, MIN(row / 2, pw / 8),
               msg_hash_to_str(i ? MSG_OVERLAY_EDIT_TRACE_PROCEDURAL
                  : MSG_OVERLAY_EDIT_TRACE_ORIGINAL), 0xffffffff);
         overlay_canvas_sprite(ctx, dims, rect, blend, full, c,
               left + (pw - rw) / 2, top + (ph + row - rh) / 2, rw, rh);
         rect(ctx, dims, button, h - row, i ? w - button : w / 2, row,
               focus ? 0xff48dacc : 0xff343c47);
         label(ctx, dims, button + w / 4, h - row + row / 2, row / 2,
               msg_hash_to_str(i ? MSG_OVERLAY_EDIT_TRACE_APPLY
                  : MSG_OVERLAY_EDIT_TRACE_CANCEL), focus ? 0xff101418 : 0xffffffff);
      }
      return;
   }
   if (game)
      rect(ctx, dims, 0, 0, w, h, 0x58101418);
   else
   {
      rect(ctx, dims, 0, 0, w, h, 0xff101418);
      rect(ctx, dims, view.x, view.y, view.w, view.h,
            frame->light ? 0xffe6e2d7u : 0xff191e24u);
   }
   if (!n && !frame->lab && !frame->context.open)
   {
      int width = view.w * 2 / 5;
      int height = view.h * 4 / 25;
      int cx = view.x + view.w / 2;
      int cy = view.y + view.h / 2;
      rect(ctx, dims, cx - width / 2, cy - height / 2, width, height, 0xff48dacc);
      label(ctx, dims, cx, cy, MAX(1, MIN(height / 3, width / 12)),
            msg_hash_to_str(MSG_OVERLAY_EDIT_ADD_CONTROL), 0xff101418);
   }
   rect(ctx, dims, 0, 0, w, bar, 0xff343c47);
   if (frame->repeat.batch_count)
      goto draw_controls;
   if (frame->layers.open)
      goto draw_controls;
   if (frame->map_settings)
   {
      static const enum msg_hash_enums corners[] = {
         MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP_RIGHT,
         MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM_RIGHT,
         MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM_LEFT,
         MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP_LEFT
      };
      int font = MAX(1, MIN(bar*2/5, (int)w/42));
      char value[16];
      snprintf(value, sizeof(value), "%u%%", frame->map_size);
      rect(ctx, dims, frame->map_focus*w/3, 0, w/3, bar, 0xff21505b);
      label(ctx, dims, w/6, bar/2, font,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xffffffff);
      label(ctx, dims, w/2, bar/4, font,
            msg_hash_to_str(MSG_OVERLAY_EDIT_MAP_SIZE), 0xffffffff);
      label(ctx, dims, w/2, 3*bar/4, font, frame->map_size ? value :
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), 0xff48dacc);
      label(ctx, dims, 5*w/6, bar/4, font,
            msg_hash_to_str(MSG_OVERLAY_EDIT_MAP_CORNER), 0xffffffff);
      label(ctx, dims, 5*w/6, 3*bar/4, font,
            msg_hash_to_str(corners[frame->map_corner]), 0xff48dacc);
      goto draw_controls;
   }
   if (frame->navigating)
   {
      char value[24];
      int font = MAX(1, MIN(bar / 2, (int)w / 32));
      snprintf(value, sizeof(value), "%d%%", (int)(frame->camera.scale * 100));
      label(ctx, dims, w/12, bar/2, font,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), 0xffffffff);
      label(ctx, dims, 3*w/12, bar/2, font, "-", 0xffffffff);
      label(ctx, dims, 5*w/12, bar/4, font, value, 0xff48dacc);
      label(ctx, dims, 5*w/12, 3*bar/4, font,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RESTART_CONTENT), 0xffffffff);
      label(ctx, dims, 7*w/12, bar/2, font, "+", 0xffffffff);
      label(ctx, dims, 9*w/12, bar/2, MAX(1, MIN(font, (int)w/76)),
            msg_hash_to_str(MSG_OVERLAY_EDIT_FIT_SELECTION), 0xffffffff);
      label(ctx, dims, 11*w/12, bar/2, MAX(1, MIN(font, (int)w/50)),
            msg_hash_to_str(MSG_OVERLAY_EDIT_OVERVIEW), 0xffffffff);
      goto draw_controls;
   }
   if (frame->repeat.copies)
   {
      static const char *directions[] = { ">", "v", "<", "^" };
      static const char *corners[] = { "v >", "< v", "< ^", "^ >" };
      const struct canvas_repeat *r = &frame->repeat;
      unsigned slots = r->editing ? 8 : overlay_canvas_repeat_slots(r);
      int span = w/slots;
      for (i = 0; i < slots; i++)
      {
         int left = w*i/slots, cx = left + span/2;
         char text[96];
         const char *name;
         if (i == r->focus)
            rect(ctx, dims, left, 0, span, bar, 0xff23404b);
         if (r->editing)
         {
            const char *button = r->custom.buttons[r->cell];
            if (i == 2)
               snprintf(text, sizeof(text), "%u/%u  %s", r->cell+1, r->custom.count,
                     overlay_canvas_button_caption(overlay_canvas_binding_id(button), r->button_style));
            else if (i == 4)
               snprintf(text, sizeof(text), msg_hash_to_str(MSG_OVERLAY_EDIT_SEQUENCE_SLOT), r->slot+1);
            name = !i ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL) :
                  i == 1 ? "<" : i == 3 ? ">" :
                  i == 5 ? msg_hash_to_str(MSG_OVERLAY_EDIT_SEQUENCE_LOAD) :
                  i == 6 ? msg_hash_to_str(r->confirm ? MSG_OVERLAY_EDIT_SEQUENCE_REPLACE :
                        MSG_OVERLAY_EDIT_SAVE_SHORT) :
                  i == 7 ? msg_hash_to_str(MSG_OVERLAY_EDIT_SEQUENCE_DONE) : text;
            label(ctx, dims, cx, bar/2, MAX(1, MIN(bar/2, (int)(span/MAX(1, strlen(name))))),
                  name, i == 6 && r->confirm ? 0xffffb859 : i == r->focus ? 0xff48dacc :
                  i == 5 && !r->occupied ? 0xff85939e : 0xffffffff);
            continue;
         }
         if (i >= 2 && i <= 5)
         {
            if (i == 3 || i == 5)
            {
               snprintf(text, sizeof(text), i == 3 ? "%s %u" : "%s %u%%",
                     msg_hash_to_str(i == 3 ? MSG_OVERLAY_EDIT_REPEAT_COPIES :
                        MSG_OVERLAY_EDIT_REPEAT_GAP), i == 3 ? r->copies : r->gap);
               label(ctx, dims, left, r->sequence && i == 3 ? bar/2 : bar/4, MAX(1, MIN(bar/3,
                        (int)(2*span/MAX(1, strlen(text))))), text, 0xffffffff);
            }
            if (r->sequence && i < 4)
               continue;
            label(ctx, dims, cx, 3*bar/4, MAX(1, MIN(bar/2, span/2)),
                  i%2 ? "+" : "-", i == r->focus ? 0xff48dacc : 0xffffffff);
            continue;
         }
         if (i == 7 && r->can_sequence)
            snprintf(text, sizeof(text), "%s", msg_hash_to_str(
                  r->sequence == ARRAY_SIZE(canvas_sequences) ? MSG_OVERLAY_EDIT_SEQUENCE_CUSTOM :
                  (enum msg_hash_enums)(MSG_OVERLAY_EDIT_SEQUENCE_KEEP+r->sequence)));
         else if (i == 8 && r->can_sequence)
            snprintf(text, sizeof(text), "%s", msg_hash_to_str(MSG_OVERLAY_EDIT_SEQUENCE_EDIT));
         else if (i == 7u+2*r->can_sequence && r->mode == 1)
            snprintf(text, sizeof(text), "%u x %u", r->columns, (r->copies+r->columns)/r->columns);
         else if (i == 6)
            snprintf(text, sizeof(text), "%s %s", msg_hash_to_str(MSG_OVERLAY_EDIT_REPEAT_TURN),
                  r->mode == 1 ? corners[r->direction] : directions[r->direction]);
         name = !i ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK) :
               i == 1 ? msg_hash_to_str((enum msg_hash_enums)(MSG_OVERLAY_EDIT_REPEAT_ROW+r->mode)) :
               i == slots-1 ? msg_hash_to_str(r->fits ? MSG_OVERLAY_EDIT_REPEAT_APPLY :
                     MSG_OVERLAY_EDIT_REPEAT_FIT) : text;
         label(ctx, dims, cx, bar/2, MAX(1, MIN(bar/2, (int)(span/MAX(1, strlen(name))))),
               name, i == slots-1 && !r->fits ? 0xffffb859 :
               i == r->focus || i == slots-1 ? 0xff48dacc : 0xffffffff);
      }
      goto draw_controls;
   }
   if (frame->align_tool)
   {
      int slots = ARRAY_SIZE(canvas_align_actions) + 1;
      int cell = w / slots;
      int unit = MIN(cell / 12, bar / 14);
      bool captions = frame->toolbar_labels && cell >= 48 && bar >= 32;
      for (i = 0; i < (unsigned)slots; i++)
      {
         int left = i*w/slots, cx = left + cell/2;
         int cy = captions ? bar/3 : bar/2;
         bool focus = i == frame->align_tool;
         uint32_t ink = focus ? (frame->align_valid ? 0xff48dacc : 0xffffb859) : 0xffffffff;
         const char *name = msg_hash_to_str(i ?
               (enum msg_hash_enums)(MSG_OVERLAY_EDIT_ALIGN_LEFT + i-1) :
               MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK);
         if (focus)
            rect(ctx, dims, left, 0, cell, bar, 0xff23404b);
         if (!i || !unit || captions)
            label(ctx, dims, cx, !i || !unit ? bar/2 : 5*bar/6,
                  MAX(1, MIN(bar/4, (int)(cell / MAX(1, strlen(name))))), name, ink);
         if (i && unit)
         {
            bool vertical = i <= 6 ? i > 3 : !(i & 1);
            int k, anchor = ((int)i-1)%3 - 1;
            for (k = -1; k <= 1; k++)
            {
               int half = (k == 0 ? 2 : k < 0 ? 3 : 4)*unit;
               int a = i <= 6 ? anchor*(4*unit-half)-half : k*3*unit-unit;
               int b = i <= 6 ? k*3*unit-unit : -half;
               int len = i <= 6 ? 2*half : 2*unit;
               int thick = i <= 6 ? 2*unit : 2*half;
               rect(ctx, dims, cx+(vertical ? b : a), cy+(vertical ? a : b),
                     vertical ? thick : len, vertical ? len : thick, ink);
            }
            if (i >= 9)
            {
               /* Mark the equally spaced centers, not the intervening gaps. */
               for (k = -1; k <= 1; k++)
                  rect(ctx, dims, cx+(vertical ? -5 : k*3)*unit,
                        cy+(vertical ? k*3 : -5)*unit,
                        vertical ? 10*unit : 1, vertical ? 1 : 10*unit, ink);
            }
            if (i <= 6)
               rect(ctx, dims, cx+(vertical ? -5 : anchor*4)*unit,
                     cy+(vertical ? anchor*4 : -5)*unit,
                     vertical ? 10*unit : 1, vertical ? 1 : 10*unit, ink);
         }
      }
      goto draw_controls;
   }
   if (frame->snap_bar)
   {
      overlay_canvas_snap_draw(ctx, dims, rect, label, frame);
      goto draw_controls;
   }
   if (!frame->lab && w >= 80)
   {
      int size, edge, left, top;
      if (frame->toolbar_labels && w >= 360 && bar >= 30)
      {
         static const struct
         {
            unsigned center;
            enum msg_hash_enums id;
         } actions[] = {
            { 4, MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK },
            { 13, MSG_OVERLAY_EDIT_PAGES },
            { 21, MSG_OVERLAY_EDIT_BACKGROUND },
            { 30, MSG_OVERLAY_EDIT_LAB },
            { 37, MENU_ENUM_LABEL_VALUE_DISPLAY_INFO_ORIENTATION },
            { 45, MSG_OVERLAY_EDIT_SAVE_SHORT },
            { 51, MSG_OVERLAY_EDIT_VIEW },
            { 58, MSG_OZONE_FOOTER_MORE }
         };
         unsigned j;
         for (j = 0; j < ARRAY_SIZE(actions); j++)
         {
            const char *text;
            int height;
            if (actions[j].id == MENU_ENUM_LABEL_VALUE_DISPLAY_INFO_ORIENTATION && !frame->paired_page)
               continue;
            text = msg_hash_to_str(actions[j].id);
            height = MIN(bar * 2 / 5, (int)w / (int)(6 * MAX(1, strlen(text))));
            label(ctx, dims, actions[j].center * w / 64, bar * 3 / 4,
                  MAX(1, height), text, actions[j].id == MSG_OVERLAY_EDIT_SAVE_SHORT ? 0xff48dacc : 0xffffffff);
         }
         bar /= 2;
      }
      /* Two overlapping sheets, centered in the Pages hit area. */
      size = MAX(4, MIN(bar * 2 / 3, (int)w / 14));
      edge = MAX(1, size / 10);
      left = 13 * w / 64 - size / 2;
      top = (bar - size) / 2;
      rect(ctx, dims, left, top, size * 3 / 4, size * 3 / 4, 0xff48dacc);
      rect(ctx, dims, left + size / 4 - edge, top + size / 4 - edge,
            size * 3 / 4 + edge, size * 3 / 4 + edge, 0xff343c47);
      rect(ctx, dims, left + size / 4, top + size / 4,
            size * 3 / 4, size * 3 / 4, 0xffffffff);
   }
   label(ctx, dims, frame->lab ? w / 10 : w / 16, bar / 2, bar, "<", 0xffffffff);
   if (!frame->lab)
      label(ctx, dims, 9 * w / 10, bar / 2, bar, "...", 0xffffffff);
   if (frame->paired_page && (!frame->lab || frame->trial) && w >= 80)
   {
      /* Show the shape of the destination page. */
      int size = MAX(4, MIN(bar * 2 / 3, (int)w / 14));
      int width = frame->aspect >= 1 ? size * 3 / 5 : size;
      int height = frame->aspect >= 1 ? size : size * 3 / 5;
      int x = 37 * w / 64 - width / 2;
      int y = (bar - height) / 2;
      int edge = MAX(1, size / 10);
      rect(ctx, dims, x, y, width, height, 0xff48dacc);
      rect(ctx, dims, x + edge, y + edge, width - 2*edge, height - 2*edge, 0xff343c47);
   }
   if (frame->trial)
   {
      int size = MAX(1, MIN(bar / 2, (int)w / 32));
      label(ctx, dims, 3 * w / 10, bar / 2, size, msg_hash_to_str(MSG_OZONE_LAYOUT_TRY), 0xff48dacc);
      rect(ctx, dims, w / 2 - size / 2, (bar - size) / 2, size, size, 0xffe6e2d7);
      rect(ctx, dims, w / 2, (bar - size) / 2, size / 2, size, 0xff191e24);
      if (frame->trial_pages > 1)
      {
         char pages[32];
         snprintf(pages, sizeof(pages), "%u / %u", frame->trial_page + 1, frame->trial_pages);
         label(ctx, dims, 7 * w / 10, bar / 2, size, "<", 0xffffffff);
         label(ctx, dims, 8 * w / 10, bar / 2, size / 2, pages, 0xffffffff);
         label(ctx, dims, 9 * w / 10, bar / 2, size, ">", 0xffffffff);
      }
   }
   /* Use the same toolbar primitives on software and GPU menus. */
   else if (w >= 40)
   {
      int size = MIN(bar / 2, (int)w / (frame->paired_page ? 16 : 5));
      int left = 7 * w / 10 - size / 2;
      int top  = (bar - size) / 2;
      int unit = MAX(1, size / 8);
      int mid = frame->lab ? w / 2 : 30 * w / 64;
      int row;
      uint32_t ink = frame->lab ? 0xff101418 : 0xffffffff;
      int contrast = frame->lab ? 3 * w / 10 : 21 * w / 64;
      rect(ctx, dims, contrast - size / 2, top, size, size, 0xffe6e2d7);
      rect(ctx, dims, contrast, top, size / 2, size, 0xff191e24);
      if (frame->lab)
         rect(ctx, dims, 2 * w / 5, 0, w / 5, bar, 0xff48dacc);
      /* Flask with a narrow neck and a filled base. */
      rect(ctx, dims, mid - 2*unit, top, 4*unit, unit, ink);
      for (row = unit; row < size; row++)
      {
         int span = unit + MAX(0, row - 3*unit) * (size/2 - unit) / (size - 3*unit);
         if (row >= 5*unit)
            rect(ctx, dims, mid-span, top+row, 2*span, 1, ink);
         else
         {
            rect(ctx, dims, mid-span, top+row, MAX(1, unit/2), 1, ink);
            rect(ctx, dims, mid+span-MAX(1, unit/2), top+row, MAX(1, unit/2), 1, ink);
         }
      }
      rect(ctx, dims, left, top, size, size, 0xffffffff);
      rect(ctx, dims, left + unit, top, 5 * unit, 3 * unit, 0xff343c47);
      rect(ctx, dims, left + 4 * unit, top, unit, 2 * unit, 0xffffffff);
      rect(ctx, dims, left + unit, top + size - 4 * unit,
            size - 2 * unit, 3 * unit, 0xff343c47);
   }
   if (!frame->lab && w >= 320)
   {
      int side = MAX(3, MIN(bar/2, (int)w/20)), j;
      int left = 51*w/64 - side/2, top = (bar-side)/2;
      uint32_t color = frame->snap_mode ? 0xff48dacc : 0xffffffff;
      for (j = 0; j <= 3; j++)
      {
         rect(ctx, dims, left + j*side/3, top, 1, side+1, color);
         rect(ctx, dims, left, top + j*side/3, side+1, 1, color);
      }
   }
draw_controls:
   bar = view.bar;
   w = view.w;
   h = view.h;
   if (frame->show_grid && w >= 80 && h >= 80)
      for (i = 1; i < frame->grid_divisions; i++)
      {
         uint32_t color = i * 2 == frame->grid_divisions ? 0x805eb5b0 :
               (i * 4) % frame->grid_divisions ? 0x303f9095 : 0x506fa5aa;
         float pos = i * cam->scale / frame->grid_divisions;
         float gx = pos - cam->x, gy = pos - cam->y;
         if (gx >= 0 && gx <= 1)
            rect(ctx, dims, view.x + (int)(gx*(w-1)), view.y, 1, h, color);
         if (gy >= 0 && gy <= 1)
            rect(ctx, dims, view.x, view.y + (int)(gy*(h-1)), w, 1, color);
      }
   for (i = 0; i < n; i++)
   {
      const struct canvas_control *c = &frame->controls[i];
      bool selected = !frame->repeat.batch_count && i == frame->selected;
      bool twin = frame->twin_index < n &&
            (i == frame->twin_index || i == frame->twin.stick_parent);
      bool handle = twin ? i == frame->twin_index :
            frame->lab ? i == frame->lab_stick : selected;
      const struct canvas_context *stick = twin ? &frame->twin : &frame->context;
      bool split = selected && (frame->rim.texture || frame->rim.software) &&
            (frame->cap.texture || frame->cap.software);
      int pass;
      if (overlay_canvas_isolated_out(frame, i))
         continue;
      if (c->hidden && (frame->lab || !selected))
         continue;
      for (pass = split ? -1 : 0; pass <= (int)selected; pass++)
      {
         const float *v = pass > 0 ? frame->hitbox : c->bounds;
         float cx = v[0], cy = v[1], rw = v[2], rh = v[3];
         int x0, x1, y0, y1;
         bool pending = frame->repeat.batch_count && frame->repeat.testing &&
               (!frame->repeat.guided || i == frame->repeat.batch_active) &&
               (c->binding_flags & CANVAS_MODIFIED) &&
               !(c->binding_flags & (CANVAS_TESTED | CANVAS_UNASSIGNED));
         uint32_t color = pending ? 0xffffce54 :
               pass ? 0xffedb857 : (selected || c->marked) ? 0xff48dacc : 0xffadb6c0;
         if (rw <= 0.0f || rh <= 0.0f)
            continue;
         if (pass <= 0 && stick->stick_test &&
               (handle || i == stick->stick_parent))
         {
            if (handle && !pass && stick->stick_shaft)
            {
               float dx = stick->stick_dx * cam->scale * (w-1);
               float dy = stick->stick_dy * cam->scale * (h-1);
               float sx = ((cx + stick->stick_base_x) * cam->scale - cam->x) * (w-1);
               float sy = ((cy + stick->stick_base_y) * cam->scale - cam->y) * (h-1);
               int radius = (int)(sqrtf(dx*dx + dy*dy)*0.09f);
               int step;
               for (step = 0; radius && step <= 16; step++)
               {
                  int px = (int)(sx + dx*step/16);
                  int py = (int)(sy + dy*step/16);
                  if (px >= radius && py >= radius && px+radius < (int)w
                        && py+radius < (int)h)
                     rect(ctx, dims, view.x+px-radius, view.y+py-radius,
                           radius*2, radius*2, 0xff777b84);
               }
            }
            cx += stick->stick_base_x + (handle ? stick->stick_dx : 0);
            cy += stick->stick_base_y + (handle ? stick->stick_dy : 0);
         }
         if (pass <= 0 && selected && frame->context.open && frame->context.toggle_on)
            cx += frame->context.toggle_dx;
         if (!pass)
         {
            if (selected && frame->context.open && frame->context.testing_travel &&
                  frame->context.tool_count && overlay_canvas_travel_panel(&frame->context))
            {
               float position = frame->context.travel * 0.02f - 1.0f;
               cx += frame->context.pedal_x * position;
               cy += frame->context.pedal_y * position;
            }
            if (split)
               cy += 2.0f * rh * overlay_v2_cap_drop(c->scale);
            rw *= c->scale;
            rh *= c->scale;
         }
         cx = cx * cam->scale - cam->x;
         cy = cy * cam->scale - cam->y;
         rw *= cam->scale;
         rh *= cam->scale;
         x0 = view.x + (int)(MAX(0.0f, MIN(1.0f, cx-rw)) * (w-1));
         x1 = view.x + (int)(MAX(0.0f, MIN(1.0f, cx+rw)) * (w-1));
         y0 = view.y + (int)(MAX(0.0f, MIN(1.0f, cy-rh)) * (h-1));
         y1 = view.y + (int)(MAX(0.0f, MIN(1.0f, cy+rh)) * (h-1));
         if (x1 <= x0 || y1 <= y0)
            continue;
         if (pass <= 0)
         {
            float crop[4];
            crop[0] = MAX(0.0f, (rw - cx) / (2 * rw));
            crop[1] = MAX(0.0f, (rh - cy) / (2 * rh));
            crop[2] = MIN(1.0f, (1.0f - cx + rw) / (2 * rw));
            crop[3] = MIN(1.0f, (1.0f - cy + rh) / (2 * rh));
            if (!c->hidden)
               overlay_canvas_sprite(ctx, dims, rect, blend, crop,
                     split ? (pass < 0 ? &frame->rim : &frame->cap) : c,
                     x0, y0, x1-x0, y1-y0);
            if (pass < 0)
               continue;
            if (handle && stick->stick_test && stick->grip_pressed)
            {
               float radius = OVERLAY_GRIP_LIGHT_SIZE * rw * (w-1);
               int px = view.x + (int)((cx + (2*OVERLAY_GRIP_LIGHT_X +
                     OVERLAY_GRIP_LIGHT_SIZE - 1)*rw) * (w-1));
               int py = view.y + (int)((cy + (2*OVERLAY_GRIP_LIGHT_Y +
                     OVERLAY_GRIP_LIGHT_SIZE - 1)*rh) * (h-1));
               int dy;
               for (dy = -(int)radius; dy <= (int)radius; dy++)
               {
                  int dx = (int)sqrtf(radius*radius - dy*dy);
                  if (px-dx >= x0 && px+dx < x1 && py+dy >= y0 && py+dy < y1)
                     rect(ctx, dims, px-dx, py+dy, 2*dx+1, 1, 0xfffff9ea);
               }
            }
            if (!selected && !c->marked && !pending)
               continue;
         }
         rect(ctx, dims, x0, y0, x1-x0, 1, color);
         rect(ctx, dims, x0, y1, x1-x0, 1, color);
         rect(ctx, dims, x0, y0, 1, y1-y0, color);
         rect(ctx, dims, x1, y0, 1, y1-y0, color);
         if (pending)
         {
            int side = MIN(bar/2, MIN(x1-x0, y1-y0));
            if (side > 2)
            {
               rect(ctx, dims, x1-side, y0, side, side, color);
               label(ctx, dims, x1-side/2, y0+side/2, MAX(1, side*2/3), "?", 0xff101418);
            }
         }
         if (!pass && selected && !frame->multi && !frame->navigating && !frame->pinching &&
               cx+rw <= 1 && cy+rh <= 1 && x1-x0 >= 4 && y1-y0 >= 4)
         {
            unsigned grip = MIN((unsigned)bar / 2, MAX(4u, (unsigned)MIN(x1-x0,y1-y0) / 4));
            rect(ctx, dims, x1-grip, y1-grip, grip, grip, color);
         }
      }
   }
   if (frame->repeat.batch_count)
   {
      if (frame->repeat.testing)
         overlay_canvas_batch_test_draw(ctx, dims, rect, label, &frame->repeat, bar);
      else
         overlay_canvas_batch_draw(ctx, dims, rect, label, frame, &view);
      return;
   }
   if (frame->pressed && !frame->context.open && *frame->test_binding &&
         strcmp(frame->test_binding, "nul"))
   {
      int width = MIN(view.w, MAX(1, bar * 4));
      int size = MIN(bar / 3, (int)(width / (strlen(frame->test_binding) + 1)));
      if (size > 0 && view.h >= bar)
      {
         int left = view.x + (view.w - width) / 2;
         rect(ctx, dims, left, view.y, width, bar, 0xff48dacc);
         label(ctx, dims, left + width / 2, view.y + bar / 2,
               size, frame->test_binding, 0xff101418);
      }
   }
   if (frame->guide_x >= 0 && frame->guide_x <= 1)
      rect(ctx, dims, view.x + (int)(frame->guide_x * (w-1)), view.y, 1, h, 0xff48dacc);
   if (frame->guide_y >= 0 && frame->guide_y <= 1)
      rect(ctx, dims, view.x, view.y + (int)(frame->guide_y * (h-1)), w, 1, 0xff48dacc);
   for (i = 0; i < 2; i++)
   {
      const struct canvas_gap *gap = &frame->gaps[i];
      int j, span = i ? h : w, across = i ? w : h;
      int mid = (int)((gap->cross*cam->scale - (i ? cam->x : cam->y))*(across-1));
      float pan = i ? cam->y : cam->x;
      int tick = MAX(2, bar/12);
      if (gap->b <= gap->a || mid < tick || mid+tick >= across)
         continue;
      for (j = 0; j < 2; j++)
      {
         float a = (j ? gap->c : gap->a)*cam->scale - pan;
         float b = (j ? gap->d : gap->b)*cam->scale - pan;
         int begin = (int)(MAX(0.0f, a)*(span-1));
         int end = (int)(MIN(1.0f, b)*(span-1));
         uint32_t gold = 0xffffce64;
         if (begin >= end)
            continue;
         if (i)
         {
            rect(ctx, dims, view.x+mid, view.y+begin, 1, end-begin, gold);
            rect(ctx, dims, view.x+mid-tick, view.y+begin, 2*tick+1, 1, gold);
            rect(ctx, dims, view.x+mid-tick, view.y+end, 2*tick+1, 1, gold);
         }
         else
         {
            rect(ctx, dims, view.x+begin, view.y+mid, end-begin, 1, gold);
            rect(ctx, dims, view.x+begin, view.y+mid-tick, 1, 2*tick+1, gold);
            rect(ctx, dims, view.x+end, view.y+mid-tick, 1, 2*tick+1, gold);
         }
      }
   }
   if (frame->align_valid)
   {
      unsigned tool = frame->align_tool;
      bool vertical = tool > 3;
      float low = 400, high = -400;
      /* Draw proposed footprints over the original controls, in the same
       * camera space as the artwork. Clip to the inset canvas. */
      for (i = 0; i < n; i++)
      {
         const struct canvas_control *c = &frame->controls[i];
         float cx = (c->bounds[0] + c->offset.dx)*cam->scale - cam->x;
         float cy = (c->bounds[1] + c->offset.dy)*cam->scale - cam->y;
         float rx = c->bounds[2]*cam->scale, ry = c->bounds[3]*cam->scale;
         int l = view.x + (int)(MAX(0.0f, cx-rx)*(w-1));
         int r = view.x + (int)(MIN(1.0f, cx+rx)*(w-1));
         int t = view.y + (int)(MAX(0.0f, cy-ry)*(h-1));
         int b = view.y + (int)(MIN(1.0f, cy+ry)*(h-1));
         uint32_t ink = 0xffffce64;
         if (!c->offset.included)
            continue;
         low = MIN(low, vertical ? cy-ry : cx-rx);
         high = MAX(high, vertical ? cy+ry : cx+rx);
         if (r <= l || b <= t)
            continue;
         rect(ctx, dims, l, t, r-l, 1, ink);
         rect(ctx, dims, l, b, r-l, 1, ink);
         rect(ctx, dims, l, t, 1, b-t, ink);
         rect(ctx, dims, r, t, 1, b-t, ink);
      }
      if (tool <= 6 && low <= high)
      {
         float guide = low + (high-low) * ((tool-1)%3) * 0.5f;
         if (guide >= 0 && guide <= 1)
         {
            if (vertical)
               rect(ctx, dims, view.x, view.y + (int)(guide*(h-1)), w, 1, 0xffffce64);
            else
               rect(ctx, dims, view.x + (int)(guide*(w-1)), view.y, 1, h, 0xffffce64);
         }
      }
   }
   if (frame->repeat.copies)
   {
      const struct canvas_repeat *r = &frame->repeat;
      struct overlay_repeat_sequence seq = overlay_canvas_sequence(r);
      uint32_t ink = r->fits ? 0xff48dacc : 0xffffb859;
      for (i = 0; i < n; i++)
      {
         struct canvas_control ghost;
         unsigned j;
         if (!frame->controls[i].repeat || frame->controls[i].hidden)
            continue;
         ghost = frame->controls[i];
         ghost.opacity *= 0.6f;
         for (j = r->sequence ? 0 : 1; j <= r->copies; j++)
         {
            float cx = (ghost.bounds[0]+(j ? r->offsets[j-1].x : 0))*cam->scale - cam->x;
            float cy = (ghost.bounds[1]+(j ? r->offsets[j-1].y : 0))*cam->scale - cam->y;
            float rx = ghost.bounds[2]*cam->scale, ry = ghost.bounds[3]*cam->scale;
            int l = view.x + (int)(MAX(0.0f, cx-rx)*(w-1));
            int right = view.x + (int)(MIN(1.0f, cx+rx)*(w-1));
            int top = view.y + (int)(MAX(0.0f, cy-ry)*(h-1));
            int bottom = view.y + (int)(MIN(1.0f, cy+ry)*(h-1));
            if (right <= l || bottom <= top)
               continue;
            if (j && (ghost.texture || ghost.software))
            {
               float crop[4];
               crop[0] = MAX(0.0f, (rx-cx)/(2*rx));
               crop[1] = MAX(0.0f, (ry-cy)/(2*ry));
               crop[2] = MIN(1.0f, (1-cx+rx)/(2*rx));
               crop[3] = MIN(1.0f, (1-cy+ry)/(2*ry));
               overlay_canvas_sprite(ctx, dims, rect, blend, crop, &ghost, l, top,
                     right-l, bottom-top);
            }
            rect(ctx, dims, l, top, right-l, 1, ink);
            rect(ctx, dims, l, bottom, right-l, 1, ink);
            rect(ctx, dims, l, top, 1, bottom-top, ink);
            rect(ctx, dims, right, top, 1, bottom-top, ink);
            if (j < seq.count)
            {
               int size = MIN(bar/2, MIN((right-l)/3, (bottom-top)/3));
               int x = (right+l)/2, y = (bottom+top)/2;
               const char *binding = seq.buttons[j];
               const char *cap = overlay_canvas_button_caption(overlay_canvas_binding_id(binding), r->button_style);
               if (size > 0)
               {
                  bool active = r->editing && r->cell == j;
                  rect(ctx, dims, x-size, y-size, size*2, size*2, active ? 0xffffce64 : 0xff101418);
                  label(ctx, dims, x, y, MAX(1, MIN(size, 3*size/(int)strlen(cap))), cap, active ? 0xff101418 : ink);
               }
            }
         }
      }
   }
   if (frame->group.mask && !frame->repeat.copies && !frame->align_tool && !frame->navigating && !frame->pinching)
   {
      struct canvas_handles p;
      struct canvas_group_box screen = overlay_canvas_screen_group(
            &frame->group, &frame->camera);
      if (overlay_canvas_handles(&view, &screen, &p))
      {
         int r = p.radius, s = MAX(1, r / 6), a = 3*s;
         int right = p.x[GRIP_SIZE], bottom = p.y[GRIP_SIZE];
         unsigned k;
         uint32_t ink = 0xff101418, line = 0xff48dacc;
         rect(ctx, dims, p.l, p.t, right-p.l, 1, line);
         rect(ctx, dims, p.l, bottom, right-p.l, 1, line);
         rect(ctx, dims, p.l, p.t, 1, bottom-p.t, line);
         rect(ctx, dims, right, p.t, 1, bottom-p.t, line);
         if (frame->group.active >= GRIP_SIZE && view.w >= 12*r)
         {
            const struct canvas_group_box *g = &frame->group;
            char size[48];
            int x = MIN(p.l, view.x + view.w - 10*r);
            int y = p.t >= view.y + 2*r ? p.t - 2*r : p.t + 1;
            snprintf(size, sizeof(size), "%d x %d px",
                  (int)((g->r-g->l) * view.w + 0.5f),
                  (int)((g->b-g->t) * view.h + 0.5f));
            rect(ctx, dims, x, y, 10*r, 2*r, ink);
            label(ctx, dims, x + 5*r, y + r, r, size, 0xffffffff);
         }
         for (k = GRIP_TURN; k < GRIP_COUNT; k++)
         {
            int x = p.x[k], y = p.y[k], j;
            if (!(frame->group.mask & (1u << k)))
               continue;
            rect(ctx, dims, x-r, y-r, 2*r+1, 2*r+1, ink);
            rect(ctx, dims, x-r+s, y-r+s, 2*(r-s)+1, 2*(r-s)+1,
                  frame->group.active == k ? 0xffffce64 : line);
            if (k == GRIP_SIZE)
            {
               for (j = -a; j <= a; j++)
                  rect(ctx, dims, x+j, y+j-s, 1, 2*s, ink);
               rect(ctx, dims, x-a, y-a, a, s, ink);
               rect(ctx, dims, x-a, y-a, s, a, ink);
               rect(ctx, dims, x, y+a-s, a+s, s, ink);
               rect(ctx, dims, x+a, y, s, a, ink);
            }
            else if (k == GRIP_TURN)
            {
               rect(ctx, dims, x-a, y-a, 2*a, s, ink);
               rect(ctx, dims, x-a, y-a, s, 2*a, ink);
               rect(ctx, dims, x-a, y+a-s, a+s, s, ink);
               rect(ctx, dims, x+a-s, y-a, s, a, ink);
               for (j = 0; j < 2*s; j++)
                  rect(ctx, dims, x+a-2*s+j, y+j, 4*s-2*j, 1, ink);
            }
            else for (j = -a; j <= a; j++)
            {
               int half = abs(j) < s ? s : a-abs(j)+1;
               if (k == GRIP_X)
                  rect(ctx, dims, x+j, y-half, 1, 2*half, ink);
               else
                  rect(ctx, dims, x-half, y+j, 2*half, 1, ink);
            }
         }
      }
   }
   if (frame->marquee)
   {
      int x0 = view.x + (int)(frame->box[0] * (w-1));
      int y0 = view.y + (int)(frame->box[1] * (h-1));
      int rw = (int)(frame->box[2] * (w-1)) + view.x - x0;
      int rh = (int)(frame->box[3] * (h-1)) + view.y - y0;
      rect(ctx, dims, x0, y0, rw+1, 1, 0xff48dacc);
      rect(ctx, dims, x0, y0+rh, rw+1, 1, 0xff48dacc);
      rect(ctx, dims, x0, y0, 1, rh+1, 0xff48dacc);
      rect(ctx, dims, x0+rw, y0, 1, rh+1, 0xff48dacc);
   }
   if (frame->navigating || frame->pinching)
   {
      struct canvas_map map;
      if (overlay_canvas_map(&view, &map, frame->map_size, frame->map_corner))
      {
         int mw = map.w, mh = map.h;
         int left = map.x + (int)(cam->x * mw / cam->scale);
         int top = map.y + (int)(cam->y * mh / cam->scale);
         int vw = (int)(mw / cam->scale), vh = (int)(mh / cam->scale);
         uint32_t line = 0xff48dacc;
         rect(ctx, dims, map.x-4, map.y-4, mw+8, mh+8, 0xff596574);
         rect(ctx, dims, map.x-3, map.y-3, mw+6, mh+6, 0xff101418);
         for (i = 0; i < n; i++)
         {
            const float *b = frame->controls[i].bounds;
            int x0 = (int)(MAX(0.0f, b[0]-b[2]) * mw);
            int y0 = (int)(MAX(0.0f, b[1]-b[3]) * mh);
            int x1 = (int)(MIN(1.0f, b[0]+b[2]) * mw);
            int y1 = (int)(MIN(1.0f, b[1]+b[3]) * mh);
            if (x1 > x0 && y1 > y0 && !overlay_canvas_isolated_out(frame, i))
               rect(ctx, dims, map.x+x0, map.y+y0, x1-x0, y1-y0,
                     i == frame->selected || frame->controls[i].marked ?
                     0xffedb857 : 0xff85939e);
         }
         rect(ctx, dims, left, top, vw, vh, 0x3048dacc);
         rect(ctx, dims, left, top, vw, 2, line);
         rect(ctx, dims, left, top+vh-2, vw, 2, line);
         rect(ctx, dims, left, top, 2, vh, line);
         rect(ctx, dims, left+vw-2, top, 2, vh, line);
      }
   }
   if (frame->layers.open)
   {
      overlay_canvas_layers_draw(ctx, dims, rect, label, blend, frame);
      return;
   }
   if (frame->context.open && frame->context.gallery)
   {
      static const float full[] = {0, 0, 1, 1};
      struct canvas_panel p;
      unsigned cols = overlay_canvas_gallery_layout(dims, &p, &frame->context);
      unsigned count = overlay_canvas_gallery_count(&frame->context);
      int side = overlay_canvas_tile_side(&p);
      if (frame->context.custom)
      {
         overlay_canvas_color_draw(ctx, dims, rect, label, &frame->context);
         return;
      }
      for (i = 0; i <= count; i++)
      {
         bool focus = i == frame->context.tile;
         bool cancel = i == count;
         int left = p.x + (int)(i % cols) * p.row;
         int top = p.y + (int)(i / cols) * p.row;
         int width = cancel ? p.w : p.row;
         const struct canvas_control *tile = cancel ? NULL : &frame->tiles[i];
         if (cancel && frame->context.colors)
         {
            overlay_canvas_color_footer(ctx, dims, rect, label, &p, top,
                  frame->context.tile, count, MSG_OVERLAY_EDIT_CUSTOM_COLOR);
            break;
         }
         rect(ctx, dims, left, top, width, p.row, focus ? 0xff48dacc : 0xff343c47);
         if (!cancel && frame->context.colors)
         {
            uint32_t color = canvas_palette[i];
            int x = left + (width-side)/2, y = top + (p.row-side)/2;
            if (color & 255)
               rect(ctx, dims, x, y, side, side, 0xff000000u | (color >> 8));
            else
            {
               int half = side / 2;
               rect(ctx, dims, x, y, side, side, 0xffeeeeee);
               rect(ctx, dims, x, y, half, half, 0xff999999);
               rect(ctx, dims, x+half, y+half, side-half, side-half, 0xff999999);
            }
         }
         else if (frame->context.finishes && !cancel)
         {
            int cap = side * 3 / 4;
            if (tile->texture || tile->software)
               overlay_canvas_sprite(ctx, dims, rect, blend, full, tile,
                     left + (width-cap)/2, top + (p.row*4/5-cap)/2, cap, cap);
            label(ctx, dims, left + width/2, top + p.row*5/6,
                  MAX(1, width/9), input_overlay_v2_finish_name(i),
                  focus ? 0xff101418 : 0xffffffff);
         }
         else if (!frame->context.gradients && tile && (tile->texture || tile->software))
         {
            int height = !strcmp(canvas_shapes[i], "capsule") ? MAX(1, side/2) : side;
            overlay_canvas_sprite(ctx, dims, rect, blend, full, tile,
                  left + (width-side)/2, top + (p.row-height)/2, side, height);
         }
         else
            label(ctx, dims, left + width/2, top + p.row/2, MAX(1,p.row/7),
                  cancel ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL)
                         : frame->context.gradients ? input_overlay_v2_gradient_name(i)
                         : canvas_shapes[i], focus ? 0xff101418 : 0xffffffff);
      }
      return;
   }
   if (frame->context.open)
   {
      struct canvas_panel panel;
      overlay_canvas_panel(dims, &frame->context, &panel);
      if (frame->context.stick_test)
      {
         if (frame->twin_index < frame->count)
         {
            bool left = frame->context.x <= frame->twin.x;
            panel.w /= 2;
            overlay_canvas_stick_plot(ctx, dims, rect, label,
                  left ? &frame->context : &frame->twin, &panel);
            panel.x += panel.w;
            overlay_canvas_stick_plot(ctx, dims, rect, label,
                  left ? &frame->twin : &frame->context, &panel);
         }
         else
            overlay_canvas_stick_plot(ctx, dims, rect, label, &frame->context, &panel);
         return;
      }
      i = 0;
      if (panel.group_grid)
      {
         overlay_canvas_draw_groups(ctx, dims, rect, label, blend, frame, &panel);
         i = OVERLAY_EDITOR_GROUP_SLOTS;
      }
      else if (overlay_canvas_page_cards(&frame->context) && !frame->context.confirm_page)
      {
         overlay_canvas_draw_pages(ctx, dims, rect, label, &frame->context, &panel);
         panel.y += 2 * panel.row;
         i = 2;
      }
      for (; i < panel.count; i++)
      {
         int top = panel.y + i * panel.row;
         bool focus = i == frame->context.focus;
         enum msg_hash_enums choice = overlay_canvas_choice(&frame->context, i);
         char prompt[128];
         int size = MIN(panel.row / 2, panel.w / 9);
         const char *text = msg_hash_to_str(choice);
         if (panel.group_grid && frame->context.group_operation != MSG_UNKNOWN)
         {
            snprintf(prompt, sizeof(prompt), "%s   /   %s",
                  msg_hash_to_str(frame->context.group_operation), text);
            text = prompt;
         }
         else if (choice == MSG_OVERLAY_EDIT_GROUP_DELETE_CONFIRM ||
               (choice >= MSG_OVERLAY_EDIT_GROUP_SLOT && choice <= MSG_OVERLAY_EDIT_GROUP_CONFIRM))
         {
            unsigned slot = frame->context.group_menu == CANVAS_GROUP_LIST ? i : frame->context.group_slot;
            snprintf(prompt, sizeof(prompt), text, slot + 1);
            text = prompt;
         }
         else if (choice == MSG_OVERLAY_EDIT_PAGE || choice == MSG_OVERLAY_EDIT_LINK_TO
               || choice == MSG_OVERLAY_EDIT_PAIR_WITH
               || choice == MSG_OVERLAY_EDIT_COPY_TO || choice == MSG_OVERLAY_EDIT_MOVE_TO)
            text = canvas_labels_pool[frame->context.label_slot].rows[i];
         else if (choice == MSG_OVERLAY_EDIT_CONFIRM_PAGE || choice == MSG_OVERLAY_EDIT_REMOVE_PAGE
               || choice == MSG_OVERLAY_EDIT_DUPLICATE_PAGE || choice == MSG_OVERLAY_EDIT_FOLLOW_PAGE)
         {
            snprintf(prompt, sizeof(prompt), text, choice == MSG_OVERLAY_EDIT_FOLLOW_PAGE
                  ? frame->context.destination + 1 : frame->context.page_current + 1);
            text = prompt;
         }
         if (choice == MSG_OVERLAY_EDIT_TEST)
            text = msg_hash_to_str(frame->context.quick_test);
         else if (choice == MSG_OVERLAY_EDIT_TEST_STICK)
            text = msg_hash_to_str(choice);
         else if (choice == MSG_OVERLAY_EDIT_TEST_TOGGLE)
         {
            snprintf(prompt, sizeof(prompt), "%s  %s", msg_hash_to_str(choice),
                  msg_hash_to_str(frame->context.toggle_on
                     ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
            text = prompt;
         }
         else if (choice == MSG_OVERLAY_EDIT_TEST_TRAVEL)
         {
            snprintf(prompt, sizeof(prompt), "%.108s  %u%%", msg_hash_to_str(choice), frame->context.travel);
            text = prompt;
         }
         else if (frame->context.style && i + 1 < panel.count && choice != MSG_OVERLAY_EDIT_MATCH_TOUCH)
            text = canvas_labels_pool[frame->context.label_slot].rows[i];
         if (frame->context.bindings && choice == MSG_OVERLAY_EDIT_BINDING)
         {
            const char *name = overlay_editor_binding_label(frame->context.binding_first + i);
            overlay_canvas_binding_text(prompt, sizeof(prompt), name,
                  !strcmp(name, frame->context.current_binding));
            text = prompt;
         }
         if (frame->context.pages || frame->context.tool_count)
            size = MIN(size, MAX(1, (int)(panel.w * 3 / (2 * (strlen(text) + 1)))));
         rect(ctx, dims, panel.x, top, panel.w, panel.row,
               focus ? 0xff48dacc : 0xff343c47);
         if (choice == MSG_OVERLAY_EDIT_TEST_TRAVEL)
         {
            int line = MAX(1, panel.row / 16);
            int y = top + panel.row - 2 * line;
            int fill = panel.w * frame->context.travel / 100;
            rect(ctx, dims, panel.x, y, panel.w, line, 0xff172028);
            if (fill)
               rect(ctx, dims, panel.x, y, fill, line,
                     frame->context.digital_pressed ? 0xff4874ff :
                     frame->context.latched ? 0xffffce54 : 0xffeefaff);
            if (frame->context.digital)
               rect(ctx, dims, panel.x + (panel.w - line) * frame->context.digital / 100,
                     y - line, line, line * 3, 0xff4874ff);
            if (frame->context.threshold)
               rect(ctx, dims, panel.x + panel.w * frame->context.threshold / 100,
                     y - line, line, line * 3, 0xffff953c);
         }
         if (choice == MSG_OVERLAY_EDIT_TEST && frame->pressed)
            rect(ctx, dims, panel.x + panel.row / 4, top + panel.row * 3 / 8,
                  panel.row / 4, panel.row / 4, focus ? 0xff101418 : 0xff48dacc);
         label(ctx, dims, panel.x + panel.w / 2, top + panel.row / 2,
               size, text,
               focus ? 0xff101418 : 0xffffffff);
      }
   }
}

static bool overlay_canvas_try_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend)
{
   bool visible;
   if (!menu_overlay_canvas_visible())
      return false;
   visible = (retro_atomic_fetch_add_int(&canvas_visible, 2) & 1) != 0;
   if (visible)
      overlay_canvas_draw(ctx, dims, rect, label, blend,
            (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange), false);
   retro_atomic_fetch_sub_int(&canvas_visible, 2);
   return visible;
}
