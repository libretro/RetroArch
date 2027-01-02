/* SPDX-License-Identifier: GPL-3.0-or-later
 * Exercise the shipping menu canvas with a software display and fake
 * pointer, geometry model and clock. No platform window is required. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_math.h>
#include <features/features_cpu.h>
#include "../../../menu/menu_driver.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_surface.h"
#include "../../../tasks/tasks_internal.h"

struct grid_gpu_ctx
{
   font_data_t *font;
   gfx_display_t *disp;
   void *userdata;
};
#ifdef HAVE_RPNG
#include "../../../frontend/clipboard.h"
#include <streams/image_texture_file.h>
static enum image_type_enum menu_drop_image_type(const char *src, size_t len)
{
   return IMAGE_TYPE_PNG;
}
#endif
static enum msg_hash_enums last_message;
#define runloop_msg_queue_push(msg, ...) ((void)(msg), assert(overlay_editor_busy() || last_message == MSG_OVERLAY_EDIT_BATCH_COMPLETE || last_message == MSG_OVERLAY_EDIT_SEQUENCE_SAVED || last_message == MSG_OVERLAY_EDIT_GROUP_SAVED || last_message == MSG_OVERLAY_EDIT_TRACED || last_message == MSG_OVERLAY_EDIT_TRACE_FAILED || last_message == MSG_OVERLAY_QR_MISSING_PAGE || (last_message >= MSG_OVERLAY_STYLE_SAVED && last_message <= MSG_OVERLAY_STYLE_TARGET)))
static unsigned capture_code;
static bool mapping_blocked;
bool input_driver_has_device_state(void) { return true; }
void input_driver_bind_capture_keys(unsigned port, uint32_t *keys)
{
   assert(port == 0);
   if (capture_code)
      keys[capture_code/32] |= 1u << (capture_code%32);
}
enum retro_key input_config_translate_str_to_rk(const char *name, size_t len)
{
   assert(len == strlen(name));
   return !strcmp(name, "z") ? RETROK_z : RETROK_UNKNOWN;
}
void input_driver_set_keyboard_mapping_blocked(bool blocked)
{
   assert(mapping_blocked != blocked);
   mapping_blocked = blocked;
}
static unsigned preview_ticks;
void input_driver_keypress_vibrate(void) { preview_ticks++; }
#include <compat/strcasestr.h>
#include "../../../menu/menu_overlay_canvas.inc"
#include "../../../menu/menu_overlay_blend.h"

static float center_x = 0.5f;
static float center_y = 0.5f;
static float radius = 0.1f;
static unsigned begins, ends, draws;
static bool suspended;
static unsigned copies, pastes, clipboard_size;
static unsigned control_count = 1;
static bool marquee_fixture;
static float group_x[5] = {0.20f, 0.47f, 0.84f};
static float group_y[5] = {0.50f, 0.50f, 0.50f};
static float large_radius[5] = {0.10f, 0.10f, 0.10f};

float overlay_editor_aspect(void) { return 600.0f / 367.0f; }
unsigned overlay_editor_count(void) { return control_count; }
static bool raster, match_shape;
static unsigned art_reads, bounds_reads;
static const char *edited_art[64];
const char *overlay_editor_art(unsigned i)
{
   static const char *names[] = {"@shape/ring", "@shape/dpad_up", "@shape/hotkey_menu"};
   art_reads++;
   if (i < ARRAY_SIZE(edited_art) && edited_art[i])
      return edited_art[i];
   return raster && i == 1 ? "import.png" : names[i % 3];
}
static bool linked_layers;
unsigned overlay_editor_group_parent(unsigned i) { return linked_layers ? 0 : i; }

static settings_t stick_settings;
settings_t *config_get_ptr(void) { return &stick_settings; }
static bool stick_fixture, pedal_fixture;
bool overlay_editor_stick_right(unsigned index) { return index == 1; }
void overlay_editor_stick(unsigned index, struct overlay_stick_settings *s, float *saturation)
{
   s->deadzone = 15;
   s->sensitivity = s->travel = 100;
   s->floating = true;
   *saturation = 1.0f;
}

static bool toggle_fixture;
bool overlay_editor_is_toggle(unsigned i) { return toggle_fixture; }
float overlay_editor_switch_offset(unsigned i)
{
   return toggle_fixture ? -0.05f : 0.0f;
}

bool overlay_editor_bounds(unsigned i, bool visual, float *x, float *y,
      float *w, float *h)
{
   bounds_reads++;
   *x = marquee_fixture ? group_x[i] : center_x;
   *y = marquee_fixture ? group_y[i] : center_y;
   *w = control_count == 1 ? radius : large_radius[i];
   *h = control_count == 1 ? radius : 0.14f;
   return i < control_count;
}

bool overlay_editor_hitbox(unsigned i, float *x, float *y, float *w, float *h)
{
   *x = marquee_fixture ? group_x[i] : center_x;
   *y = marquee_fixture ? group_y[i] : center_y;
   *w = *h = 0.1f + i * 0.001f;
   return i < control_count;
}

static bool lab_fixture;

unsigned overlay_editor_lab_mask(const char *desc)
{
   return !strcmp(desc, "a") ? 1u << 8 : !strcmp(desc, "b") ? 1u : 0;
}

void overlay_editor_lab_binding(unsigned i, struct overlay_lab_binding *binding)
{
   memset(binding, 0, sizeof(*binding));
   if (!lab_fixture)
      return;
   if (i < 3)
      binding->mask = 1u << i;
   else
   {
      binding->area = true;
      binding->bounds[0] = i == 3 ? 0.25f : 0.75f;
      binding->bounds[1] = 0.5f;
      binding->bounds[2] = binding->bounds[3] = 0.2f;
      binding->directions[0] = 1;
      binding->directions[3] = i == 3 ? 2 : 4;
      input_overlay_get_eightway_slope_limits(80, &binding->low, &binding->high);
   }
}

bool overlay_editor_lab_box(unsigned i, float b[4], bool *radial)
{
   if (lab_fixture)
   {
      *radial = false;
      b[0] = i == 3 ? 0.25f : 0.75f;
      b[1] = 0.5f;
      b[2] = b[3] = 0.25f;
      return i >= 3;
   }
   *radial = true;
   return overlay_editor_hitbox(i, b, b+1, b+2, b+3);
}

bool overlay_editor_lab_binding_box(unsigned index, const char *binding,
      float box[4], bool *radial)
{
   return strcmp(binding, "nul") && overlay_editor_lab_box(index, box, radial);
}

bool overlay_editor_place(unsigned i, float x, float y)
{
   if (marquee_fixture)
   {
      group_x[i] = x;
      group_y[i] = y;
      return true;
   }
   center_x = x;
   center_y = y;
   return true;
}

bool overlay_editor_move_selection(const bool *selected, unsigned count,
      float dx, float dy)
{
   unsigned i;
   assert(marquee_fixture && count == control_count);
   for (i = 0; i < count; i++)
      if (selected[i])
      {
         group_x[i] += dx;
         group_y[i] += dy;
      }
   return true;
}

bool overlay_editor_copy(unsigned i)
{
   assert(i < control_count);
   copies++;
   clipboard_size = 1;
   return true;
}

bool overlay_editor_copy_selection(const bool *selected, unsigned count)
{
   assert(count == 3 && selected[0] && selected[1] && !selected[2]);
   copies++;
   clipboard_size = 2;
   return true;
}

static struct overlay_sequence_preset saved_sequence;
static unsigned sequence_writes;
bool overlay_editor_sequence_exists(unsigned slot)
{
   return slot == 0 && sequence_writes;
}
bool overlay_editor_load_sequence(unsigned slot, struct overlay_sequence_preset *p)
{
   if (!overlay_editor_sequence_exists(slot))
      return false;
   *p = saved_sequence;
   return true;
}
bool overlay_editor_store_sequence(unsigned slot, const struct overlay_sequence_preset *p)
{
   assert(!slot);
   saved_sequence = *p;
   sequence_writes++;
   return true;
}

bool overlay_editor_can_sequence(unsigned i) { return !linked_layers; }

bool overlay_editor_repeat(const bool *selected, unsigned count,
      const struct overlay_repeat_offset *offsets, unsigned copies,
      const struct overlay_repeat_sequence *sequence)
{
   assert(!sequence && count == 1 && selected[0] && copies == 1 && offsets[0].x > 0);
   control_count++;
   return true;
}

bool overlay_editor_paste(float x, float y, unsigned *index)
{
   if (!copies)
      return false;
   assert(control_count + clipboard_size <= 5);
   *index = control_count;
   if (clipboard_size == 2)
   {
      group_x[control_count] = x;
      group_x[control_count + 1] = x + 0.1f;
      group_y[control_count] = group_y[control_count + 1] = y;
      large_radius[control_count] = large_radius[control_count + 1] = 0.04f;
   }
   control_count += clipboard_size;
   center_x = x;
   center_y = y;
   pastes++;
   return true;
}

bool overlay_editor_remove_selection(const bool *selected, unsigned count)
{
   unsigned i, kept = 0;
   assert(marquee_fixture && count == control_count);
   for (i = 0; i < count; i++)
      if (!selected[i])
      {
         group_x[kept] = group_x[i];
         group_y[kept++] = group_y[i];
      }
   control_count = kept;
   return kept < count;
}

bool overlay_editor_remove(unsigned i)
{
   assert(i < control_count);
   control_count--;
   return true;
}

bool overlay_editor_add_at(float x, float y, unsigned *index)
{
   assert(marquee_fixture && control_count < 5);
   *index = control_count++;
   return overlay_editor_place(*index, x, y);
}

bool overlay_editor_add_control_at(enum overlay_editor_control kind,
      float x, float y, unsigned *index)
{
   if (kind == OVERLAY_EDITOR_FACE_DIAMOND)
   {
      *index = control_count;
      control_count += 4;
      return true;
   }
   assert(kind == OVERLAY_EDITOR_KNOB);
   return overlay_editor_add_at(x, y, index);
}

bool overlay_editor_add_led_at(float x, float y, unsigned *index)
{
   return overlay_editor_add_at(x, y, index);
}

static bool saving;
static unsigned saves;
bool overlay_editor_save(void)
{
   assert(!saving);
   saves++;
   saving = true;
   return true;
}
bool overlay_editor_draft(void) { return false; }
bool overlay_editor_busy(void) { return saving; }
bool overlay_editor_save_as(const char *name)
{
   assert(!strcmp(name, "Custom"));
   assert(!saving);
   saving = true;
   return true;
}
static unsigned discards;
bool overlay_editor_discard(void)
{
   discards++;
   control_count = 2;
   return true;
}
static bool can_redo, edited;
bool overlay_editor_can_undo(void) { return edited && !can_redo; }
bool overlay_editor_can_discard(void) { return edited; }
bool overlay_editor_can_redo(void) { return can_redo; }
bool overlay_editor_undo(void)
{
   assert(!can_redo);
   can_redo = true;
   return true;
}
bool overlay_editor_redo(void)
{
   assert(can_redo);
   can_redo = false;
   return true;
}

bool overlay_editor_resize(unsigned i, float w, float h)
{
   if (control_count == 1)
      radius = w;
   else
      large_radius[i] = w;
   return true;
}

static const char *picked_shape;
bool overlay_editor_choose_shape(unsigned index, const char *name)
{
   picked_shape = name;
   return true;
}
static unsigned style_pastes;
bool overlay_editor_builtin_preview(enum overlay_editor_control kind, struct overlay_group_preview *preview)
{
   memset(preview, 0, sizeof(*preview));
   return true;
}
static bool group_stored;
static bool group_named;
static unsigned group_copies, group_moves, group_deletes;
bool overlay_editor_transfer_group(unsigned src, unsigned dst, bool duplicate)
{
   assert(src == 0 && dst == 1);
   if (duplicate)
      group_copies++;
   else
      group_moves++;
   return true;
}
bool overlay_editor_delete_group(unsigned slot)
{
   assert(slot == 0);
   group_deletes++;
   return true;
}
bool overlay_editor_group_preview(unsigned slot, struct overlay_group_preview *preview)
{
   memset(preview, 0, sizeof(*preview));
   if (slot || !group_stored)
      return false;
   preview->count = 1;
   strcpy(preview->art[0], "@shape/circle");
   preview->bounds[0][0] = preview->bounds[0][1] = 0.5f;
   preview->bounds[0][2] = preview->bounds[0][3] = 0.25f;
   if (group_named)
      strcpy(preview->name, "Arcade");
   return true;
}
bool overlay_editor_rename_group(unsigned slot, const char *name)
{
   group_named = !slot && !strcmp(name, "Arcade");
   return group_named;
}
bool overlay_editor_store_group(unsigned slot, unsigned index,
      const bool *marked, unsigned count, bool replace)
{
   assert(!slot && index < count && replace == group_stored);
   group_stored = true;
   return true;
}
bool overlay_editor_insert_group(unsigned slot, float x, float y, unsigned *index)
{
   assert(!slot && group_stored);
   *index = control_count;
   control_count += 2;
   return true;
}
bool overlay_editor_store_style(unsigned index, unsigned slot) { return slot < 3; }
bool overlay_editor_load_style(unsigned slot, struct overlay_v2_style *style)
{
   return slot == 1 && input_overlay_v2_style_parse("circle", style);
}
bool overlay_editor_paste_style(unsigned index, const bool *marked, unsigned count,
      const struct overlay_v2_style *source, bool *applied, bool *modified)
{
   assert(index < count && *source->kind);
   *applied = true;
   if (marked)
   {
      modified[0] = false;
      modified[1] = true;
   }
   style_pastes += marked ? 2 : 1;
   return true;
}
static uint32_t picked_color;
bool overlay_editor_choose_color(unsigned i, enum overlay_editor_property prop, uint32_t color)
{
   assert(prop == OVERLAY_EDIT_FILL || prop == OVERLAY_EDIT_STROKE);
   picked_color = color;
   return true;
}
bool overlay_editor_selection_style(unsigned index, const bool *marked, unsigned count,
      enum overlay_editor_property prop, uint32_t color, int delta, bool *modified)
{
   assert(count == 3 && marked[index] && marked[0] && marked[1] && !marked[2]);
   modified[0] = modified[1] = true;
   if (prop == OVERLAY_EDIT_SHAPE)
   {
      static const char *const shapes[] = {OVERLAY_EDITOR_SHAPES};
      assert(!delta && color < ARRAY_SIZE(shapes));
      return overlay_editor_choose_shape(index, shapes[color]);
   }
   if (prop == OVERLAY_EDIT_OPACITY || prop == OVERLAY_EDIT_STROKE_WIDTH)
      return overlay_editor_adjust(index, prop, delta);
   return overlay_editor_choose_color(index, prop, color);
}
static int style_delta;
static unsigned matched_touch;
bool overlay_editor_match_touch(unsigned i)
{
   matched_touch++;
   return true;
}
static unsigned bound_option;
bool overlay_editor_can_bind(unsigned i) { return true; }
bool overlay_editor_grouped(unsigned i) { return false; }
static enum overlay_arrange_action arranged;
static bool layer_hidden, layer_locked;
static char layer_name[96], layer_group_name[96];
static unsigned bulk_count;
const char *overlay_editor_layer_group_name(unsigned index) { return layer_group_name; }
bool overlay_editor_name_layer_group(unsigned index, const char *name)
{
   snprintf(layer_group_name, sizeof(layer_group_name), "%s", name);
   return true;
}
bool overlay_editor_set_layers(const bool *marked, unsigned count, bool visibility, bool on)
{
   unsigned i;
   bulk_count = 0;
   for (i = 0; i < count; i++)
      if (marked[i])
         bulk_count++;
   if (visibility) layer_hidden = on;
   else layer_locked = on;
   return bulk_count > 0;
}
const char *overlay_editor_control_label(unsigned i) { return layer_name; }
const char *overlay_editor_name(unsigned i) { return *layer_name ? layer_name : "Button"; }
static unsigned layout_style, page_style, control_style;
unsigned overlay_editor_control_style(unsigned index)
{
   return index == 2 ? control_style : 0;
}
bool overlay_editor_set_control_style(unsigned index, unsigned style)
{
   assert(index == 2);
   control_style = style;
   return true;
}
unsigned overlay_editor_page_style(void) { return page_style; }
bool overlay_editor_set_page_style(unsigned style)
{
   page_style = style;
   return true;
}
unsigned overlay_editor_layout_style(void) { return layout_style; }
bool overlay_editor_set_layout_style(unsigned style)
{
   layout_style = style;
   return true;
}
bool overlay_editor_rename_layer(unsigned i, const char *name)
{
   snprintf(layer_name, sizeof(layer_name), "%s", name);
   return true;
}
bool overlay_editor_move_layer(unsigned i, unsigned target, unsigned *selected)
{
   *selected = target;
   return i != target;
}
bool overlay_editor_hidden(unsigned i) { return layer_hidden; }
bool overlay_editor_toggle_layer(unsigned i, bool visibility)
{
   if (visibility) layer_hidden = !layer_hidden;
   else layer_locked = !layer_locked;
   return true;
}
bool overlay_editor_locked(unsigned i) { return layer_locked; }
bool overlay_editor_can_adjust(unsigned i, enum overlay_editor_property prop) {
   if (prop == OVERLAY_EDIT_DIGITAL_THRESHOLD)
      return pedal_fixture;
   if (prop == OVERLAY_EDIT_STICK_DEADZONE)
      return stick_fixture;
   if (prop == OVERLAY_EDIT_RADIUS)
      return picked_shape && !strcmp(picked_shape, "rounded-rect");
   return prop != OVERLAY_EDIT_SHAPE || !raster;
}
unsigned overlay_editor_binding_count(void) { return 7; }
const char *overlay_editor_binding_label(unsigned i) { return i == 6 ? "start" : "a"; }
const char *overlay_editor_value(unsigned i, enum overlay_editor_property prop, char *buf, size_t size)
{
   strcpy(buf, prop == OVERLAY_EDIT_BINDING && marquee_fixture && i == 2 ? "b" :
         prop == OVERLAY_EDIT_BINDING && i == 1 ? "analog_left" : "a");
   return buf;
}
static char named_binding[96];
bool overlay_editor_bind_batch(const struct overlay_binding_edit *edits, unsigned count)
{
   assert(count == 3 && edits[0].index == 2 && edits[1].index == 0);
   assert(!strcmp(edits[0].binding, "a") && !strcmp(edits[1].binding, "retrok_z"));
   assert(!*edits[2].binding);
   return true;
}

bool overlay_editor_bind_named(unsigned i, const char *binding)
{
   snprintf(named_binding, sizeof(named_binding), "%s", binding);
   return true;
}
bool overlay_editor_bind(unsigned i, unsigned option) { bound_option = option; return true; }
static float last_factor;
bool overlay_editor_space_selection(unsigned index, const bool *marked,
      unsigned count, bool horizontal, float factor)
{
   last_factor = factor;
   arranged = horizontal ?
         (factor > 1 ? OVERLAY_ARRANGE_WIDEN : OVERLAY_ARRANGE_NARROW) :
         (factor > 1 ? OVERLAY_ARRANGE_TALLER : OVERLAY_ARRANGE_SHORTER);
   return true;
}

bool overlay_editor_scale_selection(unsigned i, const bool *marked,
      unsigned count, float factor)
{
   assert(marked && count == control_count && factor > 0);
   last_factor = factor;
   arranged = factor > 1 ? OVERLAY_ARRANGE_GROW : OVERLAY_ARRANGE_SHRINK;
   return true;
}

bool overlay_editor_arrange_preview(unsigned i, const bool *marked, unsigned count,
      enum overlay_arrange_action op, struct overlay_arrange_preview *preview)
{
   assert(count == control_count && marked && preview);
   memset(preview, 0, count * sizeof(*preview));
   preview[0].included = true;
   preview[0].dx = 0.02f;
   return op < OVERLAY_ARRANGE_GAP_X && op > OVERLAY_ARRANGE_SPACE_Y;
}

bool overlay_editor_arrange(unsigned i, const bool *marked, unsigned count,
      enum overlay_arrange_action op, unsigned *first, unsigned *total)
{
   assert(count == control_count);
   arranged = op;
   if (op == OVERLAY_ARRANGE_FRONT || op == OVERLAY_ARRANGE_BACK)
      *first = op == OVERLAY_ARRANGE_FRONT ? count - 1 : 0;
   *total = 1;
   return true;
}

bool overlay_editor_adjust(unsigned i, enum overlay_editor_property prop, int delta)
{
   if (prop == OVERLAY_EDIT_ANALOG_OUTPUT || prop == OVERLAY_EDIT_TURN_LIMIT ||
         prop == OVERLAY_EDIT_HOLD_POSITION || prop == OVERLAY_EDIT_TRACK_WIDTH ||
         prop == OVERLAY_EDIT_DETENTS || prop == OVERLAY_EDIT_TRACK_LIGHT)
      return true;
   if (prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION ||
         prop == OVERLAY_EDIT_GRADIENT_STRENGTH || prop == OVERLAY_EDIT_GRADIENT || prop == OVERLAY_EDIT_PULSE ||
         prop == OVERLAY_EDIT_EFFECT_SPEED ||
         prop == OVERLAY_EDIT_OPACITY || prop == OVERLAY_EDIT_DEPTH ||
         prop == OVERLAY_EDIT_RADIUS || prop == OVERLAY_EDIT_STROKE_WIDTH || prop == OVERLAY_EDIT_SHAPE || prop == OVERLAY_EDIT_WIDTH ||
         prop == OVERLAY_EDIT_HIT_WIDTH || prop == OVERLAY_EDIT_HIT_HEIGHT)
   {
      style_delta = delta;
      return true;
   }
   assert(prop == OVERLAY_EDIT_X);
   center_x += delta * 0.01f;
   return true;
}

static unsigned effect_edits;
bool overlay_editor_adjust_effect(unsigned index, const bool *marked, unsigned count,
      enum overlay_editor_property prop, int delta, bool *at_limit, bool *modified)
{
   assert(count == 3 && marked[index] && marked[0] && marked[1] && !marked[2]);
   modified[0] = true;
   modified[1] = false;
   effect_edits++;
   *at_limit = false;
   return overlay_editor_adjust(index, prop, delta);
}

static bool radius_limit;
bool overlay_editor_adjust_step(unsigned index, enum overlay_editor_property prop,
      int delta, bool *at_limit)
{
   *at_limit = prop == OVERLAY_EDIT_RADIUS && radius_limit;
   return !*at_limit && overlay_editor_adjust(index, prop, delta);
}

static bool hold_preview;
bool overlay_editor_track_light(unsigned i) { return hold_preview; }
unsigned overlay_editor_detents(unsigned i) { return hold_preview ? 4 : 0; }
bool overlay_editor_holds_position(unsigned index) { return hold_preview; }

void overlay_editor_pedal_offset(unsigned index, float *dx, float *dy)
{
   *dx = 0;
   *dy = -0.025f;
}

void overlay_editor_feel(unsigned index, unsigned *depth, unsigned *threshold,
      unsigned *digital)
{
   *depth = 20;
   *threshold = 50;
   *digital = edited_art[index] ? 0 : 90;
}

void overlay_editor_animation(unsigned i, unsigned *trigger, unsigned *ms,
      float *scale, float *opacity)
{
   *trigger = 1;
   *ms = 100;
   *scale = 1.2f;
   *opacity = 0.5f;
}

void overlay_editor_begin_gesture(void) { begins++; }
void overlay_editor_end_gesture(void) { ends++; }
void input_overlay_editor_suspend(bool suspend) { suspended = suspend; }
bool overlay_editor_image_path(unsigned i, char *p, size_t n) { return false; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { last_message = msg; return "Test Press"; }

retro_time_t cpu_features_get_time_usec(void)
{
   static retro_time_t time;
   return time += 50000;
}

bool task_push_image_load(const char *p, bool rgba, unsigned up, unsigned cap,
      retro_task_callback_t cb, void *userdata)
{
   assert(0);
   return false;
}

static unsigned blend_step;

void gfx_display_flush_batch(gfx_display_t *disp) { assert(blend_step++ == 0); }
void gfx_display_blend_begin(gfx_display_ctx_driver_t *disp, void *userdata)
{
   assert(blend_step++ == 1);
}
void gfx_display_draw(gfx_display_ctx_driver_t *disp, gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   assert(blend_step++ == 2 && draw->texture == 1);
   assert(draw->coords->color[3] == 0.5f);
   assert(draw->coords->tex_coord[0] == 0.5f && draw->coords->tex_coord[2] == 1.0f);
}
void gfx_display_blend_end(gfx_display_ctx_driver_t *disp, void *userdata)
{
   assert(blend_step++ == 3);
}
static bool simulate_upload;
void gfx_surface_free(gfx_surface_t *surface)
{
   assert(!surface || simulate_upload);
   free(surface);
}
gfx_surface_t *gfx_surface_still(gfx_surface_t **slot, enum texture_filter_type filter)
{
   assert(simulate_upload && !*slot);
   return *slot = (gfx_surface_t*)calloc(1, sizeof(**slot));
}
bool gfx_surface_take_image(gfx_surface_t *s, struct texture_image *img)
{
   assert(simulate_upload && s && img->pixels);
   free(img->pixels);
   img->pixels = NULL;
   s->inflight = 1;
   return true;
}
bool gfx_surface_wants_rgba(void) { return false; }
void image_texture_free(struct texture_image *img) { free(img->pixels); }

static void paint(void *p, unsigned dims, int x, int y, unsigned w,
      unsigned h, uint32_t color)
{
   assert(x >= 0 && y >= 0);
   assert(x + w <= VIDEO_SCALE_W(dims) && y + h <= VIDEO_SCALE_H(dims));
   draws++;
}

static void label(void *p, unsigned dims, int x, int y, int h,
      const char *text, uint32_t color) { }
static uint16_t rgba4444(uint32_t color)
{
   return (uint16_t)(((color >> 8) & 0xf000) | ((color >> 4) & 0xf00)
         | (color & 0xf0) | (color >> 28));
}

static uint16_t canvas_pixel;

static void paint_pixel(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t argb)
{
   canvas_pixel = rgba4444(argb);
}

static void blend_pixel(void *ctx, unsigned dims, int x, int y,
      unsigned w, uint32_t argb)
{
   assert(w == 1);
   menu_overlay_blend(&canvas_pixel, w, argb, rgba4444);
}

static void check_clipped_overlap(void)
{
   uint32_t row[2] = {0xff00ff00, 0xff0000ff};
   struct texture_image image = {0};
   struct canvas_control control = {0};
   /* Only the right half falls within the page. Blue must be visible. */
   float crop[] = {0.5f, 0, 1, 1};
   image.width = 2;
   image.height = 1;
   image.pixels = row;
   control.software = &image;
   control.opacity = 1;
   overlay_canvas_sprite(NULL, VIDEO_SCALE_PACK(1,1), paint_pixel, blend_pixel,
         crop, &control, 0, 0, 1, 1);
   assert(canvas_pixel == rgba4444(0xff0000ff));
   /* An overlaid 50% red mixes with blue already in the framebuffer. */
   row[1] = 0x80ff0000;
   overlay_canvas_sprite(NULL, VIDEO_SCALE_PACK(1,1), paint_pixel, blend_pixel,
         crop, &control, 0, 0, 1, 1);
   assert(canvas_pixel == 0x807f);
   {
      gfx_display_ctx_driver_t driver = {0};
      gfx_display_t display = {0};
      struct grid_gpu_ctx gpu = {0};
      gpu.disp = &display;
      display.dispctx = &driver;
      control.texture = 1;
      control.opacity = 0.5f;
      overlay_canvas_sprite(&gpu, VIDEO_SCALE_PACK(1,1), paint_pixel, NULL,
            crop, &control, 0, 0, 1, 1);
      assert(blend_step == 4);
   }
}

static void set_texture(void *data) { }

static void point(struct menu_state *menu, unsigned dims, int x, int y,
      bool down, enum menu_action action)
{
   menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(x, y);
   menu->input_pointer_hw_state.flags = down ? MENU_INP_PTR_FLG_PRESS_SELECT : 0;
   overlay_canvas_input(menu, action, dims);
}

static struct menu_state menu;

struct menu_state *menu_state_get_ptr(void) { return &menu; }

#ifdef HAVE_RQR
#define QR_ROWS 1
static bool qr_open, qr_ready, qr_missing;
static unsigned qr_added;
static char qr_sample[32];
bool menu_qr_active(void) { return qr_open; }
bool menu_qr_open(size_t (*write_text)(char *, size_t, void *), void *ctx)
{
   assert(!qr_open);
   if (write_text)
      assert(write_text(qr_sample, sizeof(qr_sample), ctx));
   return qr_open = true;
}
void menu_qr_close(void) { qr_open = false; }
void menu_qr_request_copy_image(void) { assert(qr_open); }
void menu_qr_request_paste(bool camera) { qr_ready = true; }
bool menu_qr_consume(void (*receive)(char *, void *), void *ctx)
{
   if (!qr_ready)
      return false;
   qr_ready = false;
   receive(qr_sample, ctx);
   return true;
}
size_t overlay_editor_qr_write(char *dst, size_t cap, unsigned i, const bool *marks, enum overlay_qr_error *error)
{
   assert(i == 1 && !marks && error);
   *error = OVERLAY_QR_OK;
   return snprintf(dst, cap, "selection");
}
size_t overlay_editor_qr_write_page(char *dst, size_t cap, enum overlay_qr_error *error)
{
   *error = OVERLAY_QR_OK;
   return snprintf(dst, cap, "page");
}
const char *overlay_editor_qr_page_name(const struct editor_clip_control *selection)
{
   return selection && !strcmp(qr_sample, "page") ? "portrait" : NULL;
}
struct editor_clip_control { int unused; };
static struct editor_clip_control pending;
static unsigned qr_count;
struct editor_clip_control *overlay_editor_qr_read(const char *text)
{
   assert(!strcmp(text, "selection") || !strcmp(text, "page"));
   return &pending;
}
unsigned overlay_editor_qr_page(const struct editor_clip_control *selection,
      unsigned first, overlay_qr_binding_t *rows, unsigned limit)
{
   unsigned i;
   assert(selection == &pending);
   for (i = 0; i < limit && i + first < qr_count; i++)
      snprintf(rows[i], sizeof(rows[i]), "button%u", first + i);
   return qr_count;
}
const char *overlay_editor_qr_missing_target(const struct editor_clip_control *p)
{
   assert(p == &pending);
   return qr_missing ? "missing-page" : NULL;
}
void overlay_editor_qr_free(struct editor_clip_control *p) { assert(!p || p == &pending); }
bool overlay_editor_qr_insert(struct editor_clip_control *p, float x, float y, unsigned *index)
{
   assert(p == &pending && x == 0.5f && y == 0.5f);
   qr_added++;
   *index = 1;
   return true;
}

static void check_qr_actions(unsigned dims)
{
   unsigned before = qr_added, i;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   for (i = 0; i < 5; i++)
   {
      unsigned j;
      qr_count = i == 2 ? 7 : 5;
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      for (j = 0; j < 8; j++)
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas.context.qr_options);
      if (i)
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      if (i && i != 3)
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(qr_open && overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      if (i == 1)
      {
         qr_missing = qr_ready = true;
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(last_message == MSG_OVERLAY_QR_MISSING_PAGE);
         assert(qr_open && overlay_canvas.qr.mode == CANVAS_QR_IMPORT);
         assert(!overlay_canvas.pending_qr && qr_added == before);
         qr_missing = false;
      }
      if (i && i != 3)
      {
         point(&menu, dims, w / 2, h - 4, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(!qr_open && overlay_canvas.qr.mode == CANVAS_QR_CONFIRM);
         assert(overlay_canvas_qr_buttons(&overlay_canvas.qr) == (i == 2 ? 3u : 2u));
         assert(overlay_canvas.qr.page == (i == 4));
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      }
      if (i == 4)
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      if (i == 2)
      {
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(!strcmp(overlay_canvas.qr.rows[1], "button6"));
         assert(qr_added == before && overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         point(&menu, dims, w / 2, h - 4, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(!strcmp(overlay_canvas.qr.rows[0], "button0"));
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      }
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!qr_open && !overlay_canvas.qr.mode && !overlay_canvas.pending_qr);
   }
   assert(qr_added == before + 2);
}
#else
#define QR_ROWS 0
#endif

static unsigned test_page, test_pages = 12;
static bool rotation_fixture;
static input_keyboard_line_complete_t rename_done;
static bool renamed;
bool menu_input_dialog_start(menu_input_ctx_line_t *line)
{
   assert(line->dialog_type == MENU_INPUT_DIALOG_TYPE_EDIT);
   assert(!*line->initial_text || !strcmp(line->initial_text, "Button") || !strcmp(line->initial_text, "landscape-digital"));
   rename_done = line->cb;
   return true;
}
bool menu_input_dialog_get_display_kb(void) { return rename_done != NULL; }
void menu_input_dialog_end(void) { rename_done = NULL; }
const char *overlay_editor_page_name(void)
{
   return rotation_fixture && test_page == 1 ? "portrait-digital" : "landscape-digital";
}
bool overlay_editor_rename_page(const char *name)
{
   renamed = !strcmp(name, "Custom");
   return renamed;
}
static unsigned destination = 99;
bool overlay_editor_can_link(unsigned index) { return index < control_count; }
unsigned overlay_editor_page_target(unsigned index) { return destination; }
bool overlay_editor_link_page(unsigned index, unsigned page)
{
   assert(index < control_count && page != test_page && page < test_pages);
   destination = page;
   return true;
}
bool overlay_editor_unlink_page(unsigned index) { destination = 99; return true; }
unsigned overlay_editor_page_count(void) { return test_pages; }
unsigned overlay_editor_page_index(void) { return test_page; }
const char *overlay_editor_page_label(unsigned page) { return "landscape-digital"; }
bool overlay_editor_select_page(unsigned page)
{
   assert(page < test_pages);
   test_page = page;
   return true;
}
static bool transferred;
bool overlay_editor_transfer(unsigned page, bool move, unsigned index,
      const bool *selected, unsigned count, unsigned *added)
{
   assert(count == control_count && page != test_page && page < test_pages);
   assert(index < count && (!move || (selected && selected[0] && selected[1])));
   test_page = page;
   *added = 1;
   control_count = move ? 3 : 2;
   transferred = move;
   return true;
}
static unsigned paired_page;
bool overlay_editor_rotation_candidate(unsigned page) { return (page ^ test_page) & 1; }
bool overlay_editor_has_rotation_override(void) { return paired_page != 0; }
bool overlay_editor_pair_rotation(unsigned page)
{
   assert(overlay_editor_rotation_candidate(page));
   paired_page = page;
   return true;
}
bool overlay_editor_clear_rotation(void) { paired_page = 0; return true; }
unsigned overlay_editor_rotation_partner(void)
{
   return paired_page ? paired_page : test_page == 0 ? 1 : rotation_fixture && test_page == 1 ? 0 : test_pages;
}
bool overlay_editor_duplicate_pair(void)
{
   test_page = test_pages;
   test_pages += 2;
   return true;
}
bool overlay_editor_fit_page(void) { test_page = test_pages++; return true; }
static bool new_portrait;
bool overlay_editor_new_page(bool portrait)
{
   new_portrait = portrait;
   test_page = test_pages++;
   control_count = 0;
   return true;
}
bool overlay_editor_duplicate_page(void) { test_page = test_pages++; return true; }
bool overlay_editor_page_linked(void) { return false; }
bool overlay_editor_remove_page(void) { test_page = --test_pages - 1; return true; }

static void choose_first_action(unsigned dims, bool target)
{
   struct canvas_panel panel;
   int x, y;
   overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
   assert(panel.count == (target ? 11u : 8u) + QR_ROWS);
   x = panel.x + panel.w / 2;
   y = panel.y + panel.row / 2;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   assert(overlay_canvas.context.open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   if (!target)
   {
      assert(overlay_canvas.context.open && overlay_canvas.context.style);
      assert(overlay_canvas.context.tools[0] == MSG_OVERLAY_EDIT_SHAPE);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   }
   assert(!overlay_canvas.context.open && suspended);
}

static void check_panel_size(void)
{
   struct canvas_context ctx = {0};
   struct canvas_panel panel;
   int corner;
   ctx.target = true;
   overlay_canvas_panel(VIDEO_SCALE_PACK(3840, 2160), &ctx, &panel);
   assert(panel.count == 9 + QR_ROWS && panel.w <= 800 && panel.row <= 120);
   assert(panel.x + panel.w / 2 == 3360 && panel.y == 180);
   ctx.history = ctx.preview = ctx.discard = true;
   overlay_canvas_panel(VIDEO_SCALE_PACK(800, 360), &ctx, &panel);
   assert(panel.row >= 330 / (12 + QR_ROWS) && panel.y + (12 + QR_ROWS) * panel.row <= 360);
   overlay_canvas_panel(VIDEO_SCALE_PACK(360, 800), &ctx, &panel);
   assert(panel.row >= 44 && panel.y + (12 + QR_ROWS) * panel.row == 800);
   ctx.at_pointer = true;
   for (corner = 0; corner < 4; corner++)
   {
      int x = (corner & 1) ? 799 : 0;
      int y = (corner & 2) ? 359 : 0;
      int bottom;
      ctx.anchor = VIDEO_POS_PACK(x, y);
      ctx.confirm_discard = false;
      overlay_canvas_panel(VIDEO_SCALE_PACK(800, 360), &ctx, &panel);
      bottom = panel.y + panel.row * panel.count;
      assert(panel.x >= 0 && panel.x + panel.w <= 800);
      assert(panel.y >= 30 && bottom <= 360);
      assert(x < panel.x || x >= panel.x + panel.w);
      ctx.confirm_discard = true;
      overlay_canvas_panel(VIDEO_SCALE_PACK(800, 360), &ctx, &panel);
      assert(panel.count == 2 && panel.y + 2 * panel.row == bottom);
   }
}

static void check_touch_comparison(unsigned dims, int x, int y)
{
   struct canvas_panel panel;
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   unsigned rotated = VIDEO_SCALE_PACK(h, w);
   int button_y = h - 40;
   int apply_x = 3 * w / 4;
   int cancel_x = w / 4;
   unsigned attempt;
   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   raster = match_shape = true;
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   for (attempt = 0; attempt < 2; attempt++)
   {
      /* Lift after the long press, then tap Convert to Procedural.
       * Touch drivers may report (0,0) on release. */
      point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
      menu.current_time_us += 600000;
      point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.open && overlay_canvas.context.trace);
      overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
      point(&menu, dims, panel.x + panel.w / 2, panel.y + 3 * panel.row / 2,
            true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.comparison && raster && !overlay_canvas.context.open);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      if (!attempt)
      {
         point(&menu, dims, apply_x, h - 5, true, MENU_ACTION_NOOP);
         point(&menu, rotated, 0, 0, false, MENU_ACTION_NOOP);
         assert(overlay_canvas.comparison && raster);
         assert(overlay_canvas_try_draw(NULL, rotated, paint, label, NULL));
         point(&menu, dims, cancel_x, button_y, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(!overlay_canvas.comparison && raster);
      }
      else
      {
         point(&menu, dims, apply_x, button_y, true, MENU_ACTION_NOOP);
         point(&menu, dims, cancel_x, button_y, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(overlay_canvas.comparison && raster);
         point(&menu, dims, apply_x, button_y, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(!overlay_canvas.comparison && !raster);
      }
   }
   match_shape = false;
}

static void check_context_menu(unsigned dims)
{
   struct canvas_view view;
   unsigned selected = 0;
   unsigned before = copies;
   unsigned initial_discards = discards;
   unsigned gestures = begins;
   int x, y;
   overlay_canvas_view(dims, overlay_editor_aspect(), &view);
   marquee_fixture = true;
   control_count = 2;
   group_x[0] = 0.20f;
   group_x[1] = 0.80f;
   group_y[0] = group_y[1] = 0.50f;
   x = view.x + (int)(view.w * group_x[1]);
   y = view.y + view.h / 2;
   menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   assert(menu_overlay_canvas_open(&selected));
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);

   edited = false;
   /* Right-click targets the pointed control even if another was selected.
    * Holding the button across frames must leave the menu open. */
   menu.input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_CANCEL;
   overlay_canvas_input(&menu, MENU_ACTION_NOOP, dims);
   assert(overlay_canvas.context.open && selected == 1);
   assert(overlay_canvas.context.at_pointer);
   assert(overlay_canvas_choice(&overlay_canvas.context, 1) == MSG_OVERLAY_EDIT_SHAPE);
   assert(overlay_canvas_choice(&overlay_canvas.context, 4) == MSG_OVERLAY_EDIT_ADD_CONTROL);
   assert(overlay_canvas_choice(&overlay_canvas.context, 6) == MSG_OVERLAY_EDIT_SAVE);
   assert(overlay_canvas_choice(&overlay_canvas.context, 7) == MSG_OVERLAY_EDIT_SAVE_COPY);
   assert(overlay_canvas_choice(&overlay_canvas.context, 8 + QR_ROWS) == MSG_OVERLAY_EDIT_TEST);
   overlay_canvas_input(&menu, MENU_ACTION_NOOP, dims);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.context.open);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.context.open && suspended);

#ifdef HAVE_RQR
   check_qr_actions(dims);
#endif
   /* A raster selection offers tracing just after Copy. A poor match
    * leaves the image available for another attempt via Ctrl+T. */
   assert(!overlay_canvas.context.trace);
   raster = true;
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   assert(overlay_canvas_choice(&overlay_canvas.context, 1) == MSG_OVERLAY_EDIT_TRACE);
   assert(overlay_canvas_choice(&overlay_canvas.context, 2) == MSG_OVERLAY_EDIT_REMOVE);
   point(&menu, dims, x, y, false, MENU_ACTION_DOWN);
   point(&menu, dims, x, y, false, MENU_ACTION_OK);
   assert(raster && last_message == MSG_OVERLAY_EDIT_TRACE_FAILED);
   match_shape = true;
   menu.overlay_clip_keys = CANVAS_TRACE;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(raster && overlay_canvas.comparison);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   assert(overlay_canvas_try_draw(NULL, VIDEO_SCALE_PACK(360, 800), paint, label, NULL));
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   assert(raster && !overlay_canvas.comparison);
   menu.overlay_clip_keys = CANVAS_TRACE;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_LEFT);
   point(&menu, dims, x, y, false, MENU_ACTION_OK);
   assert(raster && !overlay_canvas.comparison);
   menu.overlay_clip_keys = CANVAS_TRACE;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   point(&menu, dims, VIDEO_SCALE_W(dims) * 3 / 4, VIDEO_SCALE_H(dims) - 5, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, 10, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, 10, false, MENU_ACTION_NOOP);
   assert(raster && overlay_canvas.comparison);
   point(&menu, dims, VIDEO_SCALE_W(dims) * 3 / 4, VIDEO_SCALE_H(dims) - 5, true, MENU_ACTION_NOOP);
   assert(raster && overlay_canvas.comparison);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(!raster && last_message == MSG_OVERLAY_EDIT_TRACED);
   match_shape = false;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);

   check_touch_comparison(dims, x, y);

   /* Opening by touch must consume the release. */
   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   menu.current_time_us = 1000000;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   menu.current_time_us += 200000;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   assert(!overlay_canvas.context.open);
   menu.current_time_us += 400000;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.context.open && begins == gestures && begins == ends);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   choose_first_action(dims, true);
   assert(copies == before + 1);

   /* A deliberate drag can pause without turning into a long press. */
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x - 40, y, true, MENU_ACTION_NOOP);
   menu.current_time_us += 700000;
   point(&menu, dims, x - 40, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x - 40, y, false, MENU_ACTION_NOOP);
   assert(!overlay_canvas.context.open && group_x[1] < 0.80f);
   assert(begins == gestures + 1 && ends == begins);

   edited = true;
   saves = 0;
   /* Two independent contacts can press and release together. */
   point(&menu, dims, VIDEO_SCALE_W(dims) / 2, 10, true, MENU_ACTION_NOOP);
   point(&menu, dims, VIDEO_SCALE_W(dims) / 2, 10, false, MENU_ACTION_NOOP);
   assert(overlay_canvas_two_touches());
   overlay_canvas.second_down = true;
   overlay_canvas.second_pos = VIDEO_POS_PACK(view.x + (int)(view.w * group_x[0]),
         view.y + (int)(view.h * group_y[0]));
   point(&menu, dims, x - 40, y, true, MENU_ACTION_NOOP);
   assert(overlay_canvas.bank->sprites[0].lab_down && overlay_canvas.bank->sprites[1].lab_down);
   overlay_canvas.second_down = false;
   point(&menu, dims, x - 40, y, false, MENU_ACTION_NOOP);
   assert(!overlay_canvas.bank->sprites[0].lab_down && !overlay_canvas.bank->sprites[1].lab_down);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.lab && overlay_canvas_two_touches());

   /* A held disk press saves in place once, even after the task finishes. */
   x = VIDEO_SCALE_W(dims) * 5 / 8;
   y = view.bar / 2;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   assert(saving && saves == 1 && suspended && !overlay_canvas.context.open);
   saving = false;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(saves == 1 && !saving);

   /* The toolbar also works without waiting for a long press. */
   x = VIDEO_SCALE_W(dims) * 7 / 8;
   y = view.bar / 2;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.context.open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);

   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.context.preview);
   point(&menu, dims, x, y, false, MENU_ACTION_UP);
   point(&menu, dims, x, y, false, MENU_ACTION_UP);
   point(&menu, dims, x, y, false, MENU_ACTION_UP);
   point(&menu, dims, x, y, false, MENU_ACTION_UP);
   point(&menu, dims, x, y, false, MENU_ACTION_OK);
   assert(!overlay_canvas.context.open && overlay_canvas.test_press);
   point(&menu, dims, x, y, false, MENU_ACTION_START);
   assert(!overlay_canvas.test_press);

   overlay_canvas.bank->sprites[selected].motion.duration_ms = 0;
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   assert(overlay_canvas.context.target && overlay_canvas.context.preview);
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);

   /* A second tap in the same spot must never confirm discard. */
   {
      struct canvas_panel panel;
      int tap;
      point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
      overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
      x = panel.x + panel.w / 2;
      y = panel.y + panel.count * panel.row - panel.row / 2;
      for (tap = 0; tap < 2; tap++)
      {
         point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(overlay_canvas.context.open == (tap == 0));
      }
      assert(discards == initial_discards && suspended);
   }

   /* Touch release may reset both coordinates to zero. */
   point(&menu, dims, view.x + view.w / 20, view.y + view.h / 4, true, MENU_ACTION_NOOP);
   point(&menu, dims, view.x + view.w * 9 / 10, view.y + view.h * 3 / 4, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.bank->marked_count == 2);

   /* Add at the original click, even when the action is elsewhere. */
   menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   x = view.x + view.w / 4;
   y = view.y + view.h / 4;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   menu.input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_CANCEL;
   overlay_canvas_input(&menu, MENU_ACTION_NOOP, dims);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.context.open && !overlay_canvas.context.target);
   choose_first_action(dims, false);
   assert(selected == 2 && control_count == 3);
   assert(fabsf(group_x[2] - 0.25f) < 0.01f);
   assert(fabsf(group_y[2] - 0.25f) < 0.01f);

   menu.input_state.pointer.type = MENU_POINTER_DISABLED;
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   assert(overlay_canvas.context.open && selected == 2);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   assert(overlay_canvas.context.focus == 1 && selected == 2);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas.context.style && overlay_canvas.context.tools[0] == MSG_OVERLAY_EDIT_SHAPE);
   {
      struct canvas_panel p;
      unsigned cols = overlay_canvas_gallery_layout(dims, &p, &overlay_canvas.context);
      unsigned j;
      picked_shape = NULL;
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas.context.gallery && cols * p.count == CANVAS_SHAPE_COUNT);
      assert(overlay_canvas_shape_resolution(VIDEO_SCALE_PACK(3840, 2160),
               &overlay_canvas.context) == 264);
      for (j = 0; j < CANVAS_SHAPE_COUNT; j++)
      {
         const struct canvas_preview *tile = overlay_canvas.bank->tiles[j];
         assert(tile && tile->width == overlay_canvas_shape_resolution(dims, &overlay_canvas.context));
         assert(tile->height == (!strcmp(canvas_shapes[j], "capsule") ? tile->width / 2 : tile->width));
      }
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!overlay_canvas.context.gallery && !strcmp(picked_shape, "square"));
      for (j = 0; j < CANVAS_SHAPE_COUNT; j++)
      {
         int px = p.x + (j % cols) * p.row + p.row / 2;
         int py = p.y + (j / cols) * p.row + p.row / 2;
         menu.input_state.pointer.type = j & 1 ? MENU_POINTER_MOUSE : MENU_POINTER_TOUCHSCREEN;
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(overlay_canvas.context.gallery);
         point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
         point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
         assert(!overlay_canvas.context.gallery && !strcmp(picked_shape, canvas_shapes[j]));
         assert((overlay_canvas.context.tools[1] == MSG_OVERLAY_EDIT_RADIUS) ==
               !strcmp(picked_shape, "rounded-rect"));
         if (!strcmp(picked_shape, "rounded-rect"))
         {
            struct canvas_panel panel;
            int y;
            overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
            y = panel.y + panel.row + panel.row / 2;
            radius_limit = true;
            point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
            point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
            assert(overlay_canvas.context.open && overlay_canvas.context.focus == 1);
            radius_limit = false;
            menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
            point(&menu, dims, panel.x + 1, y, true, MENU_ACTION_NOOP);
            point(&menu, dims, panel.x + 1, y, false, MENU_ACTION_NOOP);
            assert(style_delta == -1 && overlay_canvas.context.open);
            menu.input_state.pointer.type = MENU_POINTER_MOUSE;
            point(&menu, dims, panel.x + panel.w - 1, y, true, MENU_ACTION_NOOP);
            point(&menu, dims, panel.x + panel.w - 1, y, false, MENU_ACTION_NOOP);
            assert(style_delta == 1 && overlay_canvas.context.open);
            point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
         }
      }
      menu.input_state.pointer.type = MENU_POINTER_DISABLED;
      picked_shape = NULL;
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!picked_shape && overlay_canvas.context.open && !overlay_canvas.context.gallery);
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   assert(style_delta == -1);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   assert(style_delta == 1);
   {
      struct canvas_panel panel;
      unsigned before_match = matched_touch;
      overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
      assert(panel.count == 8 && panel.x + panel.w <= (int)VIDEO_SCALE_W(dims));
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
      assert(style_delta == -1);
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      assert(matched_touch == before_match);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(matched_touch == before_match + 1 && overlay_canvas.context.open);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.context.open && suspended);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!overlay_canvas.context.open && copies == before + 2);
   /* Undo and Redo share the same row for the one-step history. */
   for (x = 0; x < 2; x++)
   {
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      for (y = 0; y < 6; y++)
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      assert(overlay_canvas.context.redo == (x == 1));
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(can_redo == (x == 0) && suspended && !overlay_canvas.context.open);
   }
   /* Save a copy without leaving the canvas or editing a lent document. */
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   for (x = 0; x < 8; x++)
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(rename_done && !saving);
   rename_done(NULL, "Custom");
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(saving && saves == 1 && suspended && !overlay_canvas.context.open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   assert(!overlay_canvas.context.open && selected == 2);
   saving = false;

   /* Discard requires explicit confirmation, with Cancel selected first. */
   for (x = 0; x < 2; x++)
   {
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas.context.open && overlay_canvas.context.confirm_discard);
      assert(overlay_canvas.context.focus == 1 && discards == initial_discards);
      if (x)
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!overlay_canvas.context.open && suspended);
   }
   assert(discards == initial_discards + 1 && selected == 1 && overlay_canvas.bank->count == 2);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!suspended && !overlay_canvas.selection && begins == ends);
   overlay_canvas_free();
   marquee_fixture = false;
}

static void choose_context_item(unsigned dims, enum msg_hash_enums id)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_panel panel;
   unsigned i;
   assert(ctx->open);
   overlay_canvas_panel(dims, ctx, &panel);
   for (i = 0; i < panel.count && overlay_canvas_choice(ctx, ctx->focus) != id; i++)
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   assert(i < panel.count);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
}

static void check_color_conversion(void)
{
   struct canvas_context c = {0};
   unsigned r, g, b;
   for (r = 0; r <= 255; r += 17)
      for (g = 0; g <= 255; g += 17)
         for (b = 0; b <= 255; b += 17)
         {
            c.color = (r << 24) | (g << 16) | (b << 8) | 127;
            overlay_canvas_color_sync(&c);
            assert(overlay_canvas_hsv_rgb(c.hue, c.saturation, c.brightness) ==
                  (c.color >> 8));
         }
   c.hsv = true;
   c.color = 0x80808060;
   overlay_canvas_color_sync(&c);
   overlay_canvas_color_set(&c, 0, 120);
   assert(c.color == 0x80808060);
   overlay_canvas_color_set(&c, 1, 100);
   assert(c.color == 0x00800060);
   overlay_canvas_color_set(&c, 2, 0);
   overlay_canvas_color_set(&c, 0, 240);
   overlay_canvas_color_set(&c, 2, 100);
   assert(c.color == 0x0000ff60);
}

static void check_tools(unsigned dims, bool touch)
{
   unsigned selected = 0, tap;
   struct canvas_view view;
   int x, y;
   menu.input_state.pointer.type = touch ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
   control_count = 1;
   center_x = center_y = 0.5f;
   assert(menu_overlay_canvas_open(&selected));
   overlay_canvas_view(dims, overlay_editor_aspect(), &view);
   x = view.x + view.w / 2;
   y = view.y + view.h / 2;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   for (tap = 0; tap < 2; tap++)
   {
      menu.current_time_us += 125000;
      point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
      point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   }
   assert(overlay_canvas.context.open && overlay_canvas.context.tool_count);
   choose_context_item(dims, MSG_OVERLAY_EDIT_BINDING);
   assert(overlay_canvas.repeat.direct && overlay_canvas.repeat.picking);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, VIDEO_SCALE_W(dims)/8, VIDEO_SCALE_H(dims)*15/16, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   choose_context_item(dims, MSG_OVERLAY_EDIT_MORE_BINDS);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   choose_context_item(dims, MSG_OVERLAY_EDIT_BINDING);
   assert(bound_option == 6 && !overlay_canvas.context.open);
   {
      struct canvas_pick_key keys[CANVAS_PICK_CAPACITY];
      int width = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims), bottom = height*15/16;
      overlay_canvas_picker_keys(0, width, height, keys);
      point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
      choose_context_item(dims, MSG_OVERLAY_EDIT_BINDING);
      point(&menu, dims, keys[0].x, keys[0].y, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      point(&menu, dims, width*3/8, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      point(&menu, dims, keys[1].x, keys[1].y, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!strcmp(overlay_canvas.repeat.binding, "a|b"));
      point(&menu, dims, width*5/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.repeat.test_until && overlay_canvas_two_touches());
      if (touch)
      {
         overlay_canvas.second_pos = VIDEO_POS_PACK(keys[1].x, keys[1].y);
         overlay_canvas.second_down = true;
         point(&menu, dims, keys[0].x, keys[0].y, true, MENU_ACTION_NOOP);
         assert(overlay_canvas.repeat.held_mask == overlay_canvas.repeat.selected_mask);
         overlay_canvas.second_down = false;
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      }
      menu.legend_held[0] = 1u | (1u<<24);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(overlay_canvas.repeat.held_mask == overlay_canvas.repeat.selected_mask);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      menu.legend_held[0] = 0;
      menu.current_time_us += 6100000;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.repeat.test_until && !overlay_canvas_two_touches());
      point(&menu, dims, width*7/8, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.repeat.direct && !strcmp(named_binding, "a|b"));
      /* The button opening Capture must be released. A held chord
       * includes both OK and Back without applying or cancelling. */
      point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
      choose_context_item(dims, MSG_OVERLAY_EDIT_BINDING);
      point(&menu, dims, width*3/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      menu.legend_held[0] = 1u << 8;
      point(&menu, dims, width*7/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(mapping_blocked && !overlay_canvas.repeat.capture_ready);
      menu.legend_held[0] = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.repeat.capture_ready);
      menu.legend_held[0] = 1;
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      menu.legend_held[0] |= (1u<<8) | (1u<<12);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      menu.legend_held[0] = 1;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      menu.legend_held[0] = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!mapping_blocked && !strcmp(overlay_canvas.repeat.binding, "a|b|l2"));
      point(&menu, dims, width*7/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      capture_code = RETROK_F12;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(mapping_blocked && overlay_canvas.repeat.capture_invalid);
      capture_code = RETROK_z;
      menu.legend_held[0] = 1u << 16;
      assert(menu_overlay_canvas_key(true, RETROK_z, true, false));
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      capture_code = menu.legend_held[0] = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!mapping_blocked && !strcmp(overlay_canvas.repeat.binding, "retrok_z"));
      point(&menu, dims, width*7/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      menu.current_time_us += 10000001;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!mapping_blocked && !strcmp(overlay_canvas.repeat.binding, "retrok_z"));
      point(&menu, dims, width*7/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      capture_code = RETROK_ESCAPE;
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      capture_code = 0;
      assert(!mapping_blocked && overlay_canvas.repeat.direct);
      point(&menu, dims, width*7/10, bottom, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      menu.legend_held[0] = 1u << RETRO_DEVICE_ID_JOYPAD_R2;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      menu.legend_held[0] = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!mapping_blocked && !strcmp(overlay_canvas.repeat.binding, "r2"));
      assert(overlay_canvas.repeat.pick_tab == 0 && overlay_canvas.repeat.pick_key == 7);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!overlay_canvas.repeat.direct && !strcmp(named_binding, "a|b"));
      point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
      choose_context_item(dims, MSG_OVERLAY_EDIT_BINDING);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!overlay_canvas.repeat.direct && !strcmp(named_binding, "a|b"));
      overlay_canvas_binding_open(selected);
      point(&menu, dims, width*7/10, bottom, true, MENU_ACTION_NOOP);
      assert(mapping_blocked);
      overlay_canvas_close();
      assert(!mapping_blocked);
      assert(menu_overlay_canvas_open(&selected));
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   }
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_REPEAT_OPEN);
   assert(overlay_canvas.repeat.copies == 1 && overlay_canvas.repeat.fits);
   {
      struct overlay_repeat_sequence seq;
      float old = radius;
      radius = 0.045f;
      overlay_canvas_repeat_open(0);
      point(&menu, dims, 15*VIDEO_SCALE_W(dims)/20, 5, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.repeat.sequence == 1 && overlay_canvas.repeat.copies == 5);
      assert(overlay_canvas.repeat.columns == 3 && overlay_canvas.repeat.fits);
      seq = overlay_canvas_sequence(&overlay_canvas.repeat);
      assert(!strcmp(seq.buttons[0], "y") && !strcmp(seq.buttons[5], "r"));
      sequence_writes = 0;
      point(&menu, dims, 17*VIDEO_SCALE_W(dims)/22, 5, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.repeat.editing);
      point(&menu, dims, x, y, false, MENU_ACTION_DOWN);
      {
         struct canvas_pick_key keys[CANVAS_PICK_CAPACITY];
         unsigned tab;
         assert(overlay_canvas.repeat.picking && overlay_canvas.repeat.pick_key == 3);
         for (tab = 0; tab < 4; tab++)
         {
            unsigned j, n = overlay_canvas_picker_keys(tab, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), keys);
            for (j = 0; j < n; j++)
            {
               struct canvas_repeat probe = overlay_canvas.repeat;
               overlay_canvas_picker_input(&probe, MENU_ACTION_NOOP, true, false, false,
                     keys[j].x, keys[j].y, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
               assert(!probe.picking && !strcmp(probe.custom.buttons[0], canvas_sequence_buttons[keys[j].id]));
               overlay_canvas_picker_open(&probe);
               assert(probe.pick_tab == (tab == 0 && j >= 12 ? 1 : tab));
            }
            assert(overlay_canvas.repeat.pick_tab == tab);
            assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
            point(&menu, dims, x, y, false, MENU_ACTION_SCROLL_DOWN);
         }
         point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
         assert(!overlay_canvas.repeat.picking && !strcmp(overlay_canvas.repeat.custom.buttons[0], "y"));
         point(&menu, dims, x, y, false, MENU_ACTION_OK);
         overlay_canvas_picker_keys(0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), keys);
         point(&menu, dims, keys[4].x, keys[4].y, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      }
      assert(!strcmp(overlay_canvas.repeat.custom.buttons[0], "l"));
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 13*VIDEO_SCALE_W(dims)/16, 5, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(sequence_writes == 1);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(overlay_canvas.repeat.confirm && sequence_writes == 1);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(sequence_writes == 2);
      point(&menu, dims, x, y, false, MENU_ACTION_UP);
      point(&menu, dims, x, y, false, MENU_ACTION_SCROLL_UP);
      point(&menu, dims, x, y, false, MENU_ACTION_RIGHT);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(!strcmp(overlay_canvas.repeat.custom.buttons[0], "retrok_num2"));
      point(&menu, dims, 11*VIDEO_SCALE_W(dims)/16, 5, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!strcmp(overlay_canvas.repeat.custom.buttons[0], "l"));
      point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
      assert(!overlay_canvas.repeat.editing && overlay_canvas.repeat.sequence == 1);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      {
         int px = x + (int)(view.w * overlay_canvas.repeat.offsets[0].x);
         point(&menu, dims, px, y, true, MENU_ACTION_NOOP);
         point(&menu, dims, px, y, false, MENU_ACTION_NOOP);
         assert(overlay_canvas.repeat.cell == 1);
         point(&menu, dims, px, y, true, MENU_ACTION_NOOP);
         point(&menu, dims, px, y, false, MENU_ACTION_NOOP);
         assert(overlay_canvas.repeat.picking);
         point(&menu, dims, x, y, false, MENU_ACTION_LEFT);
         point(&menu, dims, x, y, false, MENU_ACTION_OK);
         assert(!strcmp(overlay_canvas.repeat.custom.buttons[1], "y"));
      }
      point(&menu, dims, 15*VIDEO_SCALE_W(dims)/16, 5, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.repeat.editing);
      seq = overlay_canvas_sequence(&overlay_canvas.repeat);
      assert(!strcmp(seq.buttons[1], "y") && control_count == 1);
      point(&menu, dims, x, y, false, MENU_ACTION_LEFT);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      overlay_canvas.repeat.direction = 2;
      seq = overlay_canvas_sequence(&overlay_canvas.repeat);
      assert(!strcmp(seq.buttons[0], "r") && !strcmp(seq.buttons[5], "y"));
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(overlay_canvas.repeat.copies == 7 && overlay_canvas.repeat.columns == 4);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(overlay_canvas.repeat.copies == 3 && overlay_canvas.repeat.columns == 2);
      point(&menu, dims, x, y, false, MENU_ACTION_OK);
      assert(overlay_canvas.repeat.copies == 1 && !overlay_canvas.repeat.mode);
      radius = old;
      overlay_canvas_repeat_open(0);
   }
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, x, y, false, MENU_ACTION_OK);
   assert(overlay_canvas.repeat.mode == 1);
   point(&menu, dims, 7*VIDEO_SCALE_W(dims)/22, 5, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.repeat.copies == 2 && overlay_canvas.repeat.offsets[1].y > 0);
   point(&menu, dims, 19*VIDEO_SCALE_W(dims)/22, 5, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.repeat.columns == 3 && !overlay_canvas.repeat.offsets[1].y);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, 3*VIDEO_SCALE_W(dims)/22, 5, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.repeat.mode == 2 && overlay_canvas.repeat.offsets[1].y < 0);
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.repeat.copies && control_count == 1);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_REPEAT_OPEN);
   point(&menu, dims, 15*VIDEO_SCALE_W(dims)/16, 5, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(!overlay_canvas.repeat.copies && control_count == 2 && selected == 1);
   control_count = 1;
   selected = 0;
   assert(menu_overlay_canvas_open(&selected));
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_GROW);
   assert(arranged == OVERLAY_ARRANGE_GROW);
   style_pastes = 0;
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_LOAD_STYLE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SLOT_2);
   assert(style_pastes == 1 && !overlay_canvas.bank->draft && !overlay_canvas.context.open);
   style_pastes = 0;
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_COPY_STYLE);
   assert(!overlay_canvas.context.open && *overlay_canvas.copied_style.kind);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PASTE_STYLE);
   assert(!overlay_canvas.context.open && style_pastes == 1);
   assert(last_message == MSG_OVERLAY_STYLE_APPLIED);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STORE_STYLE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SLOT_2);
   assert(overlay_canvas.context.open && overlay_canvas.context.focus == 1);
   choose_context_item(dims, MSG_OVERLAY_EDIT_CONFIRM_STYLE);
   assert(!overlay_canvas.context.open && last_message == MSG_OVERLAY_STYLE_SAVED);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_LOAD_STYLE);
   assert(overlay_canvas.context.tool_count == 2 && overlay_canvas.bank->draft);
   assert(overlay_canvas.context.tools[0] == MSG_OVERLAY_EDIT_SLOT_2);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   assert(!overlay_canvas.bank->draft && style_pastes == 1);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   assert(overlay_canvas.bank->draft && overlay_canvas.bank->draft_value == 1);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.bank->draft && style_pastes == 1);
   overlay_canvas.copied_style.kind[0] = 0;
   menu.overlay_clip_keys = CANVAS_PASTE_STYLE;
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(last_message == MSG_OVERLAY_STYLE_EMPTY && style_pastes == 1);
   assert(!menu_overlay_canvas_key(true, RETROK_c, false, true));
   assert(menu_overlay_canvas_key(true, RETROK_c, true, true));
   assert(menu.overlay_clip_keys == CANVAS_COPY_STYLE);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(*overlay_canvas.copied_style.kind && last_message == MSG_OVERLAY_STYLE_COPIED);
   assert(menu_overlay_canvas_key(true, RETROK_c, true, false));
   assert(!menu.overlay_clip_keys);
   menu_overlay_canvas_key(false, RETROK_c, false, false);
   assert(menu_overlay_canvas_key(true, RETROK_v, true, true));
   menu_overlay_canvas_key(false, RETROK_v, false, false);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(style_pastes == 2);
   assert(menu_overlay_canvas_key(true, RETROK_v, true, false));
   assert(menu.overlay_clip_keys == CANVAS_PASTE);
   menu.overlay_clip_keys = 0;
   menu_overlay_canvas_key(false, RETROK_v, false, false);
   toggle_fixture = true;
   point(&menu, dims, x, y, false, MENU_ACTION_START);
   assert(overlay_canvas.context.open && overlay_canvas.context.toggle_on);
   point(&menu, dims, x, y, false, MENU_ACTION_START);
   assert(!overlay_canvas.context.open && !overlay_canvas.context.toggle_on);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TEST_TOGGLE);
   assert(overlay_canvas.context.open && overlay_canvas.context.toggle_on);
   assert(overlay_canvas.context.toggle_dx == 0.1f);
   {
      struct canvas_panel panel;
      int px, py;
      overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
      px = panel.x + panel.w / 2;
      py = panel.y + overlay_canvas.context.focus * panel.row + panel.row / 2;
      preview_ticks = 0;
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
      assert(preview_ticks == 1 && !overlay_canvas.context.toggle_on);
      point(&menu, dims, px, py, false, MENU_ACTION_OK);
      assert(preview_ticks == 2 && overlay_canvas.context.toggle_on);
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   assert(!overlay_canvas.context.toggle_on);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   assert(overlay_canvas.context.toggle_on);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.context.toggle_on);
   toggle_fixture = false;
   pedal_fixture = true;
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   assert(overlay_canvas.context.quick_test == MSG_OVERLAY_EDIT_TEST_TRAVEL);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TEST);
   assert(overlay_canvas.context.tools[0] == MSG_OVERLAY_EDIT_TEST_TRAVEL);
   point(&menu, dims, x, y, false, MENU_ACTION_RIGHT);
   assert(overlay_canvas.context.travel == 5);
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.context.open);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   pedal_fixture = true;
   choose_context_item(dims, MSG_OVERLAY_EDIT_FEEL);
   assert(overlay_canvas.context.tools[0] == MSG_OVERLAY_EDIT_DEPTH);
   point(&menu, dims, x, y, false, MENU_ACTION_RIGHT);
   assert(style_delta == 1 && overlay_canvas.context.open);
   {
      struct canvas_panel panel;
      int row, mid;
      preview_ticks = 0;
      overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
      assert(overlay_canvas.context.tools[2] == MSG_OVERLAY_EDIT_DIGITAL_THRESHOLD);
      row = panel.y + 3 * panel.row + panel.row / 2;
      mid = panel.x + (panel.w + 1) / 2;
      point(&menu, dims, mid, row, true, MENU_ACTION_NOOP);
      assert(preview_ticks == 1 && overlay_canvas.context.latched);
      assert(overlay_canvas.context.testing_travel && overlay_canvas.context.pedal_y < 0);
      point(&menu, dims, panel.x + panel.w * 45 / 100, row, true, MENU_ACTION_NOOP);
      assert(preview_ticks == 1 && overlay_canvas.context.latched);
      point(&menu, dims, mid + panel.w, row, true, MENU_ACTION_NOOP);
      assert(preview_ticks == 2 && overlay_canvas.context.travel == 100 &&
            overlay_canvas.context.digital_pressed);
      point(&menu, dims, mid, row, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.testing_travel);
      assert(!overlay_canvas.context.travel && !overlay_canvas.context.latched &&
            !overlay_canvas.context.digital_pressed);
      point(&menu, dims, mid, row, false, MENU_ACTION_OK);
      assert(preview_ticks == 3 && overlay_canvas.context.travel == 100);
      point(&menu, dims, mid, row, false, MENU_ACTION_LEFT);
      assert(overlay_canvas.context.travel == 95 && preview_ticks == 3);
      hold_preview = true;
      overlay_canvas_style_values(&overlay_canvas.context, selected);
      point(&menu, dims, mid, row, true, MENU_ACTION_NOOP);
      point(&menu, dims, mid, row, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.testing_travel && overlay_canvas.context.travel == 50);
      point(&menu, dims, mid, row, false, MENU_ACTION_RIGHT);
      assert(overlay_canvas.context.travel == 75);
      hold_preview = false;
      pedal_fixture = false;
   }
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ANALOG_SETTINGS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ANALOG_OUTPUT);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TURN_LIMIT);
   choose_context_item(dims, MSG_OVERLAY_EDIT_HOLD_POSITION);
   choose_context_item(dims, MSG_OVERLAY_EDIT_DETENTS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TRACK_WIDTH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TRACK_LIGHT);
   assert(overlay_canvas.context.open);
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   stick_fixture = true;
   point(&menu, dims, x, y, false, MENU_ACTION_START);
   assert(overlay_canvas.context.open && overlay_canvas.context.stick_test);
   point(&menu, dims, x, y, false, MENU_ACTION_START);
   assert(!overlay_canvas.context.open && !overlay_canvas.context.stick_test);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ANALOG_SETTINGS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TEST_STICK);
   assert(overlay_canvas.context.stick_test);
   {
      struct canvas_panel p;
      struct canvas_context *test = &overlay_canvas.context;
      unsigned portrait_dims = VIDEO_SCALE_PACK(360, 800);
      int bx, by;
      overlay_canvas_panel(portrait_dims, test, &p);
      assert(p.w <= 360 && p.row * p.count <= 400);
      overlay_canvas_stick_plot(NULL, portrait_dims, paint, label, test, &p);
      overlay_canvas_panel(dims, test, &p);
      if (VIDEO_SCALE_W(dims) >= VIDEO_SCALE_H(dims))
         assert(p.w <= VIDEO_SCALE_W(dims) / 2);
      else
         assert(p.row * p.count <= VIDEO_SCALE_H(dims) / 2);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      bx = p.x + p.w / 2;
      by = p.y + 5 * p.row + p.row / 2;
      point(&menu, dims, bx, by, true, MENU_ACTION_NOOP);
      point(&menu, dims, bx, by, false, MENU_ACTION_NOOP);
      assert(!test->stick_test && test->open);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TEST_STICK);
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   assert(!overlay_canvas.context.stick_out_x);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   assert(overlay_canvas.context.stick_out_x > 0);
   overlay_canvas.context.stick.spring = 50;
   overlay_canvas.context.stick.damping = 100;
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
   assert(!overlay_canvas.context.stick_out_x && overlay_canvas.context.stick_dx > 0);
   {
      unsigned tick;
      for (tick = 0; tick < 6; tick++)
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_dx);
   }
   overlay_canvas.context.stick.spring = 0;
   {
      struct canvas_context saved = overlay_canvas.context;
      unsigned old_count = control_count;
      const char *old0 = edited_art[0], *old1 = edited_art[1];
      unsigned bank_count = overlay_canvas.bank->count;
      control_count = overlay_canvas.bank->count = 2;
      marquee_fixture = true;
      edited_art[0] = edited_art[1] = "@shape/stick-handle";
      overlay_canvas.context.x = group_x[0];
      overlay_canvas.context.y = group_y[0];
      overlay_canvas_stick_art(&overlay_canvas.context, 0);
      overlay_canvas_pair_grip(&overlay_canvas.context, 0);
      assert(overlay_canvas_twin_active());
      menu.overlay_stick_axes[0][0] = -16384;
      menu.overlay_stick_axes[1][1] = 24576;
      menu.legend_held[0] = 1u << RETRO_DEVICE_ID_JOYPAD_R2;
      overlay_canvas_test_twins(0, 0, 0, false, false, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.stick_out_x < 0 && !overlay_canvas.context.grip_pressed);
      assert(overlay_canvas.twin.stick_out_y > 0 && overlay_canvas.twin.grip_pressed);
      overlay_canvas_test_twins(0, group_x[0], group_y[0], true, false,
            0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.stick_drag && !overlay_canvas.context.stick_out_x);
      assert(overlay_canvas.twin.stick_out_y > 0 && overlay_canvas.twin.grip_pressed);
      overlay_canvas_test_twins(0, 0, 0, false, false, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_drag && overlay_canvas.context.stick_out_x < 0);
      memset(menu.overlay_stick_axes, 0, sizeof(menu.overlay_stick_axes));
      menu.legend_held[0] = 0;
      overlay_canvas_test_twins(0, 0, 0, false, false, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_out_x && !overlay_canvas.twin.stick_out_y &&
            !overlay_canvas.twin.grip_pressed);
      overlay_canvas_test_twins(0, group_x[1], group_y[1]-.07f, true, false,
            0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.twin.grip_pressed && !overlay_canvas.context.stick_drag);
      overlay_canvas_test_twins(0, group_x[1]+.06f, group_y[1], true, true,
            group_x[0], group_y[0], false, MENU_ACTION_NOOP);
      assert(overlay_canvas.twin.stick_out_x > 0 && overlay_canvas.context.stick_drag);
      overlay_canvas_test_twins(0, group_x[0]-.05f, group_y[0], true, false,
            0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.twin.grip_pressed && overlay_canvas.context.stick_out_x < 0);
      overlay_canvas_test_twins(0, group_x[0], group_y[0], true, true,
            group_x[1], group_y[1]-.07f, false, MENU_ACTION_NOOP);
      overlay_canvas_test_twins(0, group_x[1], group_y[1]-.02f, true, false,
            0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_drag && overlay_canvas.twin.grip_pressed &&
            overlay_canvas.twin.stick_out_y > 0);
      overlay_canvas_test_twins(0, 0, 0, false, false, 0, 0, true, MENU_ACTION_NOOP);
      assert(!overlay_canvas_twin_active());
      edited_art[0] = old0;
      edited_art[1] = old1;
      control_count = old_count;
      overlay_canvas.bank->count = bank_count;
      marquee_fixture = false;
      overlay_canvas.context = saved;
   }
   {
      struct canvas_view v;
      int px, py;
      overlay_canvas_view(dims, overlay_editor_aspect(), &v);
      px = v.x + (int)((center_x + 0.02f) * v.w);
      py = v.y + (int)(center_y * v.h);
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.stick_drag && overlay_canvas.context.stick_base_x > 0);
      assert(!overlay_canvas.context.stick_out_x);
      preview_ticks = 0;
      overlay_canvas.context.stick.haptics = true;
      overlay_canvas.context.stick.reactive = true;
      point(&menu, dims, px - v.w / 4, py, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.stick_out_x < 0);
      point(&menu, dims, px - v.w / 4, py, true, MENU_ACTION_NOOP);
      assert(preview_ticks == 1);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_out_x && !overlay_canvas.context.stick_base_x);
      assert(preview_ticks == 1);
      overlay_canvas.context.stick.floating = false;
      stick_settings.uints.input_overlay_analog_recenter_zone = 100;
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_out_x && !overlay_canvas.context.stick_base_x);
      point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
      stick_settings.uints.input_overlay_analog_recenter_zone = 0;
      px = v.x + (int)((center_x + 0.09f) * v.w);
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.context.stick_out_x > 0);
      point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
      py = v.y + (int)((center_y + 0.09f) * v.h);
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      assert(!overlay_canvas.context.stick_test && !overlay_canvas.context.stick_drag);
      point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TEST_STICK);
   }
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.context.stick_test && overlay_canvas.context.open);
   stick_fixture = false;
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLE);
   {
      struct canvas_panel panel;
      struct canvas_bank *bank = overlay_canvas.bank;
      overlay_canvas_panel(dims, &overlay_canvas.context, &panel);
      assert(panel.count == 13 && overlay_canvas.context.tools[4] == MSG_OVERLAY_EDIT_STROKE_WIDTH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_GLOSS);
      point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
      assert(style_delta == -1);
      choose_context_item(dims, MSG_OVERLAY_EDIT_ILLUMINATION);
      assert(style_delta == 1);
      choose_context_item(dims, MSG_OVERLAY_EDIT_FINISH);
      assert(overlay_canvas.context.finishes && overlay_canvas.context.gallery);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      assert(bank->draft && bank->draft_value == OVERLAY_FINISH_CONVEX);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!bank->draft && !overlay_canvas.context.gallery);
      choose_context_item(dims, MSG_OVERLAY_EDIT_FILL);
      assert(overlay_canvas.context.gallery && overlay_canvas.context.colors);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!overlay_canvas.context.gallery && picked_color == canvas_palette[overlay_canvas.context.tile]);
      for (tap = 0; tap < 2; tap++)
      {
         struct canvas_panel swatches;
         int sx, sy;
         choose_context_item(dims, MSG_OVERLAY_EDIT_STROKE);
         overlay_canvas_gallery_layout(dims, &swatches, &overlay_canvas.context);
         menu.input_state.pointer.type = tap ? MENU_POINTER_MOUSE : MENU_POINTER_TOUCHSCREEN;
         sx = swatches.x + swatches.row / 2 + tap * swatches.row;
         sy = swatches.y + swatches.row * 2 + swatches.row / 2;
         point(&menu, dims, sx, sy, true, MENU_ACTION_NOOP);
         point(&menu, dims, sx, sy, false, MENU_ACTION_NOOP);
         assert(!overlay_canvas.context.gallery && picked_color == canvas_palette[6 + tap]);
      }
      {
         struct canvas_context *c = &overlay_canvas.context;
         struct canvas_panel picker;
         uint32_t previous = picked_color, initial;
         int sx, sy;
         choose_context_item(dims, MSG_OVERLAY_EDIT_FILL);
         initial = c->color;
         for (tap = 0; tap < 3 && c->tile < ARRAY_SIZE(canvas_palette); tap++)
            point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(c->custom && c->channel == 0);
         point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(c->hsv && c->channel == 6 && c->color == initial);
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
         assert(c->hue == 359 && c->color == initial);
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
         assert(c->hue == 0 && c->color == initial);
         point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         assert(!c->hsv && c->channel == 0 && c->color == initial);
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
         assert(c->color == initial + 0x01000000u && picked_color == previous);
         point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
         assert(!c->custom && c->gallery && c->color == initial && picked_color == previous);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(!c->gallery && picked_color == initial + 0x01000000u);
         choose_context_item(dims, MSG_OVERLAY_EDIT_STROKE);
         menu.input_state.pointer.type = touch ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
         overlay_canvas_gallery_layout(dims, &picker, &overlay_canvas.context);
         sx = picker.x + picker.w / 4;
         sy = picker.y + 3 * picker.row + picker.row / 2;
         point(&menu, dims, sx, sy, true, MENU_ACTION_NOOP);
         point(&menu, dims, sx, sy, false, MENU_ACTION_NOOP);
         assert(c->custom);
         initial = c->color;
         overlay_canvas_color_layout(dims, &picker, &overlay_canvas.context);
         sx = picker.x + picker.w / 6;
         sy = picker.y + picker.row / 2;
         point(&menu, dims, sx, sy, true, MENU_ACTION_NOOP);
         point(&menu, dims, sx, sy, false, MENU_ACTION_NOOP);
         assert(c->hsv && c->color == initial);
         sx = picker.x + picker.w / 2;
         sy = picker.y + 4 * picker.row + picker.row / 2;
         point(&menu, dims, sx, sy, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(c->custom && c->color == (initial & 0xffffff00u));
         sx = picker.x + picker.w / 4;
         sy += picker.row;
         point(&menu, dims, sx, sy, true, MENU_ACTION_NOOP);
         point(&menu, dims, sx, sy, false, MENU_ACTION_NOOP);
         assert(!c->gallery && picked_color == (initial & 0xffffff00u));
      }
      choose_context_item(dims, MSG_OVERLAY_EDIT_GRADIENT);
      assert(overlay_canvas.context.gallery && overlay_canvas.context.gradients);
      point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      assert(overlay_canvas.bank->draft && overlay_canvas.bank->draft_value == 1);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!overlay_canvas.context.gallery && !overlay_canvas.bank->draft);
      assert(overlay_canvas.context.open);
      choose_context_item(dims, MSG_OVERLAY_EDIT_PULSE);
      assert(overlay_canvas.context.open);
      choose_context_item(dims, MSG_OVERLAY_EDIT_EFFECT_SPEED);
      assert(overlay_canvas.context.open);
      for (tap = 0; tap < 2; tap++)
      {
         point(&menu, dims, panel.x + (tap ? 3 : 1) * panel.w / 4,
               panel.y + 3 * panel.row + panel.row / 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(style_delta == (tap ? 1 : -1));
         assert(overlay_canvas.context.open && overlay_canvas.bank == bank);
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      }
   }
   point(&menu, dims, x, y, false, MENU_ACTION_CANCEL);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SNAPPING);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SNAP_BAR);
   assert(overlay_canvas.snap_bar && !overlay_canvas.context.open);
   point(&menu, dims, VIDEO_SCALE_W(dims)*11/12, 4, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.layers.open && !overlay_canvas.snap_bar);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(layer_hidden);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!layer_hidden);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(layer_locked);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!layer_locked);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SNAPPING);
   choose_context_item(dims, MSG_OVERLAY_EDIT_GRID);
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x + view.w * 11 / 100, y, true, MENU_ACTION_NOOP);
   assert(fabsf(center_x - 0.6f) < 0.0001f);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.guide_x < 0);
   point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SNAPPING);
   choose_context_item(dims, MSG_OVERLAY_EDIT_SNAP);
   point(&menu, dims, x + view.w / 10, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x + 2, y, true, MENU_ACTION_NOOP);
   assert(fabsf(center_x - 0.5f) < 0.0001f && overlay_canvas.guide_x == 0.5f);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   overlay_canvas.snap = 0;
   {
      unsigned before = begins;
      int px = view.x + view.w/2, py = view.y + view.h/2;
      point(&menu, dims, x, y, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TOOLS);
      choose_context_item(dims, MSG_OVERLAY_EDIT_ZOOM);
      assert(overlay_canvas.navigating && overlay_canvas.camera.scale == 2);
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, px-view.w/8, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.camera.x > 0.6f && begins == before);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!overlay_canvas.navigating && overlay_canvas.camera.scale == 2);
      px -= view.w/8;
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, px+view.w/10, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, px+view.w/10, py, false, MENU_ACTION_NOOP);
      assert(fabsf(center_x - 0.55f) < 0.003f && begins == before+1);
      overlay_canvas_snap_open();
      point(&menu, dims, VIDEO_SCALE_W(dims)*3/4, 4, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.navigating && !overlay_canvas.snap_bar);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCROLL_UP);
      assert(overlay_canvas.camera.scale == 2.5f);
      {
         struct canvas_map map;
         stick_settings.uints.input_overlay_editor_map_size = 20;
         if (overlay_canvas_map(&view, &map, 20, 0))
         {
            point(&menu, dims, map.x+1, map.y+1, true, MENU_ACTION_NOOP);
            assert(overlay_canvas.map_drag && overlay_canvas.camera.x == 0);
            point(&menu, dims, map.x+map.w, map.y+map.h, true, MENU_ACTION_NOOP);
            assert(overlay_canvas.camera.x == 1.5f && overlay_canvas.camera.y == 1.5f);
            point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
            assert(!overlay_canvas.map_drag);
         }
      }
      point(&menu, dims, 0, 0, false, MENU_ACTION_START);
      assert(overlay_canvas.camera.scale == 1 && overlay_canvas.camera.x == 0 &&
            overlay_canvas.camera.y == 0);
      {
         int k;
         struct canvas_map map;
         unsigned edits = begins;
         menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
         for (k = 0; k < 6; k++)
         {
            menu.current_time_us += 100000;
            point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
            point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
            if (k == 1) assert(overlay_canvas.camera.scale == 2);
            if (k == 3) assert(overlay_canvas.camera.scale == 4);
         }
         assert(overlay_canvas.camera.scale == 1 && begins == edits);
         point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
         assert(overlay_canvas.camera.scale > 1 && begins == edits);
         point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
         assert(overlay_canvas.map_settings);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(overlay_canvas_map_size() == 30);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(!overlay_canvas_map(&view, &map, overlay_canvas_map_size(), 0));
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(overlay_canvas_map_size() == 15);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
         for (k = 1; k <= 4; k++)
         {
            point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
            assert(overlay_canvas_map_corner() == (unsigned)k%4);
            assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         }
         point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
         assert(!overlay_canvas.map_settings && overlay_canvas.navigating);
         point(&menu, dims, 0, 0, false, MENU_ACTION_START);
      }
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      px = view.x + view.w/2;
      before = begins;
      overlay_canvas.second_down = true;
      overlay_canvas.second_pos = VIDEO_POS_PACK(px+20, py);
      point(&menu, dims, px-20, py, true, MENU_ACTION_NOOP);
      overlay_canvas.second_pos = VIDEO_POS_PACK(px+40, py);
      point(&menu, dims, px-40, py, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.pinching && overlay_canvas.camera.scale == 2);
      assert(fabsf(overlay_canvas.camera.x-0.5f) < 0.01f);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      overlay_canvas.second_down = false;
      point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, px+40, py, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!overlay_canvas.pinching && !overlay_canvas.dragging && begins == before);
      menu.input_state.pointer.type = MENU_POINTER_MOUSE;
      overlay_canvas_zoom(1);
      menu.input_pointer_hw_state.pos = VIDEO_POS_PACK(view.x+view.w/4, py);
      menu.input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_UP;
      overlay_canvas_input(&menu, MENU_ACTION_NOOP, dims);
      assert(overlay_canvas.camera.scale == 1.5f);
      assert(fabsf(overlay_canvas.camera.x - 0.125f) < 0.01f);
      menu.input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_DOWN;
      overlay_canvas_input(&menu, MENU_ACTION_NOOP, dims);
      assert(overlay_canvas.camera.scale == 1 && overlay_canvas.camera.x == 0);
      menu.input_pointer_hw_state.flags = 0;
      center_x = 0.5f;
   }
   overlay_canvas_free();
}

static void check_saved_groups(unsigned dims)
{
   unsigned selected = 0, step;
   struct canvas_context *ctx = &overlay_canvas.context;
   control_count = 1;
   assert(menu_overlay_canvas_open(&selected));
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ADD_CONTROL);
   choose_context_item(dims, MSG_OVERLAY_EDIT_BUILTIN_GROUPS);
   assert(ctx->builtin_groups && ctx->group_mask == CANVAS_GROUP_FULL);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(control_count == 5 && selected == 1 && overlay_canvas.bank->marked_count == 4);
   overlay_canvas_free();
   selected = 0;
   group_copies = group_moves = group_deletes = 0;
   group_stored = group_named = false;
   control_count = 1;
   assert(menu_overlay_canvas_open(&selected));
   for (step = 0; step < 3; step++)
   {
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_ADD_CONTROL);
      choose_context_item(dims, MSG_OVERLAY_EDIT_GROUPS);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      if (!step)
      {
         struct canvas_panel panel;
         unsigned k;
         overlay_canvas_panel(dims, ctx, &panel);
         assert(panel.group_grid && panel.count == 10);
         for (k = 0; k < 9; k++)
            assert(overlay_canvas_panel_hit(&panel, false,
                     panel.x + (2 * (k % 3) + 1) * panel.w / 6,
                     panel.y + (k / 3 * 3 + 1) * panel.row) == k);
         point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         assert(ctx->focus == 8);
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         assert(ctx->focus == 9);
         point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
         assert(ctx->focus == 0);
      }
      choose_context_item(dims, step ? MSG_OVERLAY_EDIT_GROUP_SLOT : MSG_OVERLAY_EDIT_GROUP_EMPTY);
      if (!step)
      {
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_SAVE);
         assert(group_stored && !ctx->open);
      }
      else if (step == 1)
      {
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_RENAME);
         assert(rename_done && !menu_overlay_canvas_visible());
         rename_done(NULL, "Arcade");
         point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         assert(group_named && ctx->open && ctx->group_menu == CANVAS_GROUP_LIST);
         assert(!strcmp(canvas_labels_pool[ctx->label_slot].groups[0].name, "Arcade"));
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_SLOT);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_DUPLICATE);
         assert(ctx->focus == 1 && ctx->group_menu == CANVAS_GROUP_LIST);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(group_copies == 1 && ctx->focus == 1);
         point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_SLOT);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_MOVE);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(group_moves == 1);
         point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_SLOT);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_DELETE);
         assert(ctx->focus == 1 && !group_deletes);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_DELETE_CONFIRM);
         assert(group_deletes == 1);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_SLOT);
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_REPLACE);
         assert(ctx->group_menu == CANVAS_GROUP_CONFIRM && ctx->focus == 1);
         point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         assert(!ctx->open && control_count == 1);
      }
      else
      {
         choose_context_item(dims, MSG_OVERLAY_EDIT_GROUP_INSERT);
         assert(control_count == 3 && selected == 1 && overlay_canvas.bank->marked_count == 2);
      }
   }
   overlay_canvas_free();
}

static void check_page_cards(unsigned dims)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_panel panel;
   unsigned selected = 0;
   int x, y;
   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   test_page = 0;
   test_pages = 1;
   control_count = 2;
   assert(menu_overlay_canvas_open(&selected));
   stick_settings.bools.input_overlay_editor_labels = true;
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   x = VIDEO_SCALE_W(dims) * 51 / 64;
   y = overlay_canvas_bar(VIDEO_SCALE_H(dims)) / 2;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.snap_bar && overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, VIDEO_SCALE_W(dims)*11/12, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.layers.open && selected == 0);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   assert(selected == 1);
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(arranged == OVERLAY_ARRANGE_BACK && selected == 0 && overlay_canvas.layers.open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(arranged == OVERLAY_ARRANGE_FRONT && selected == 1 && overlay_canvas.layers.open);
   {
      struct canvas_layer_panel p;
      int lx, ly;
      overlay_canvas_layer_layout(dims, overlay_canvas.layers.left, &p);
      lx = p.x + p.w/2;
      ly = p.bar + p.row/2;
      point(&menu, dims, lx, ly, true, MENU_ACTION_NOOP);
      point(&menu, dims, lx, ly+p.row, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.layers.dragging && selected == 1);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(selected == 0 && !overlay_canvas.layers.dragging);
      point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(rename_done && overlay_canvas.layers.open);
      rename_done(NULL, "Jump");
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!strcmp(overlay_canvas.layers.names[1], "Jump"));
      layer_name[0] = 0;
      linked_layers = true;
      assert(menu_overlay_canvas_open(&selected));
      overlay_canvas_layers_open();
      point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas.layers.total == 1 && overlay_canvas.layers.folded[0]);
      assert(overlay_canvas.layers.ids[0] == selected);
      overlay_canvas.layers.action = 2;
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(rename_done);
      rename_done(NULL, "Face Buttons");
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(!strcmp(overlay_canvas.layers.names[0], "Face Buttons"));
      overlay_canvas.layers.action = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(bulk_count == 2 && layer_hidden && !overlay_canvas.layers.selected_count);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!layer_hidden);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCAN);
      assert(overlay_canvas.layers.selected_count == 2 && overlay_canvas.layers.checks[0] == 2);
      point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(bulk_count == 2 && layer_locked);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!layer_locked);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCAN);
      assert(!overlay_canvas.layers.selected_count);
      point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas.layers.total == 2 && !overlay_canvas.layers.folded[0]);
      overlay_canvas_layer_layout(dims, overlay_canvas.layers.left, &p);
      lx = p.x + 11*p.w/12;
      ly = p.bar + p.row/2;
      point(&menu, dims, lx, ly, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.layers.selected_count == 1 && overlay_canvas.layers.checks[0] == 1);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(bulk_count == 1 && layer_hidden);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      overlay_canvas.layers.action = 2;
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas.layers.selected_count == 2);
      point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!overlay_canvas.layers.selected_count);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      assert(rename_done);
      rename_done(NULL, "fAcE");
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.layers.total == 2);
      point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
      assert(overlay_canvas.layers.total == 1 && selected == 0);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCAN);
      point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
      assert(overlay_canvas.layers.total == 1 && selected == 1);
      assert(overlay_canvas.bank->marked[0] && !overlay_canvas.bank->marked[1]);
      overlay_canvas.layers.action = 2;
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(!overlay_canvas.bank->marked[0] && overlay_canvas.bank->marked[1]);
      ly = p.bottom + 2*p.row + p.row/2;
      point(&menu, dims, lx, ly, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.layers.isolate);
      point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
      assert(!overlay_canvas.layers.total);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
      point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      assert(!*overlay_canvas.layers.query && overlay_canvas.layers.total == 2);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      assert(rename_done);
      rename_done(NULL, "LEFT");
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(overlay_canvas.layers.total == 1 && selected == 1);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      overlay_canvas_layers_open();
      assert(!overlay_canvas.layers.isolate && overlay_canvas.layers.total == 2);
      linked_layers = false;
      layer_group_name[0] = 0;
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.layers.open);
   overlay_canvas_snap_open();
   x = VIDEO_SCALE_W(dims) * 7 / 12;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.snap == 2);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas_divisions() == 40);
   assert(fabsf(overlay_canvas_grid_point(0.127f) - 0.125f) < 0.0001f);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas_divisions() == 10);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas_divisions() == 20);
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas.snap == 1 && overlay_canvas_radius() == 12);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas_radius() == 3);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(overlay_canvas_radius() == 6);
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.snap && !overlay_canvas.snap_bar && overlay_canvas.selection);
   x = VIDEO_SCALE_W(dims) * 13 / 64;
   y = overlay_canvas_bar(VIDEO_SCALE_H(dims)) / 2;
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(ctx->open && overlay_canvas_page_cards(ctx) && test_page == 0);
   stick_settings.bools.input_overlay_editor_labels = false;
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   assert(ctx->focus == 1 && overlay_canvas_choice(ctx, 1) == MSG_OVERLAY_EDIT_FIT_PORTRAIT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(test_pages == 2 && test_page == 1);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   assert(overlay_canvas_page_cards(ctx) && test_page == 1 && ctx->focus == 1);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   overlay_canvas_panel(dims, ctx, &panel);
   x = panel.x + panel.w / 4;
   y = panel.y + 3 * panel.row;
   assert(overlay_canvas_panel_hit(&panel, true, x, y + panel.row) == 2);
   point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
   point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
   assert(!ctx->open && test_page == 0);
   overlay_canvas_free();
}

static void check_pages(unsigned dims)
{
   struct canvas_context *ctx = &overlay_canvas.context;
   struct canvas_panel panel;
   unsigned selected = 0;
   int x, y, i;
   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   test_page = 0;
   test_pages = 12;
   control_count = 2;
   assert(menu_overlay_canvas_open(&selected));
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   assert(ctx->pages && ctx->focus == 0 && ctx->page_count == 12);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   {
      /* Hold the displayed page list while the producer navigates. */
      const struct canvas_frame *front = (const struct canvas_frame*)
            retro_triple_buffer_front(&canvas_exchange);
      unsigned slot = front->context.label_slot;
      const char *first = canvas_labels_pool[slot].rows[0];
      assert(strstr(first, "> 1  landscape-digital"));
      point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
      assert(ctx->label_slot == slot);
      choose_context_item(dims, MSG_OVERLAY_EDIT_ROTATION);
      assert(ctx->page_count == 6 && ctx->rotation_rows[0] == 1);
      choose_context_item(dims, MSG_OVERLAY_EDIT_MORE_PAGES);
      assert(ctx->rotation_rows[0] == 11);
      assert(ctx->label_slot != slot);
      assert(strstr(canvas_labels_pool[ctx->label_slot].rows[0], "12  landscape-digital"));
      assert(strstr(first, "> 1  landscape-digital"));
   }
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAIR_WITH);
   assert(paired_page == 11 && test_page == 0 && !ctx->open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ROTATION);
   assert(ctx->clear_pair && ctx->page_first == 5 && ctx->focus == 0);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   choose_context_item(dims, MSG_OVERLAY_EDIT_CLEAR_PAIR);
   assert(!paired_page && !ctx->open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_MORE_PAGES);
   assert(ctx->page_first == CANVAS_PAGE_ROWS);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(test_page == CANVAS_PAGE_ROWS + 1 && !ctx->open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   renamed = false;
   for (i = 0; i < 2; i++)
   {
      choose_context_item(dims, MSG_OVERLAY_EDIT_RENAME_PAGE);
      assert(rename_done && !overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      if (i)
         rename_done(NULL, "Custom");
      else
         menu_input_dialog_end();
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(renamed == !!i && overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   }
   choose_context_item(dims, MSG_OVERLAY_EDIT_LINK_PAGE);
   assert(ctx->picker == MSG_OVERLAY_EDIT_LINK_TO && ctx->page_count == 11);
   choose_context_item(dims, MSG_OVERLAY_EDIT_MORE_PAGES);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(destination == 7 && test_page == 6);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_FOLLOW_PAGE);
   assert(test_page == 7);
   test_page = 6;
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_UNLINK_PAGE);
   assert(destination == 99);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_DUPLICATE_PAGE);
   assert(test_page == 12 && test_pages == 13);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   overlay_canvas_panel(dims, ctx, &panel);
   x = panel.x + panel.w / 2;
   y = panel.y + (panel.count - 2) * panel.row + panel.row / 2;
   for (i = 0; i < 2; i++)
   {
      point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(ctx->open == !i && test_pages == 13);
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_REMOVE_PAGE);
   assert(ctx->confirm_page && ctx->focus == 1);
   choose_context_item(dims, MSG_OVERLAY_EDIT_CONFIRM_PAGE);
   assert(test_pages == 12 && !ctx->open);
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_NEW_PAGE);
   assert(ctx->new_page && ctx->focus == (VIDEO_SCALE_H(dims) > VIDEO_SCALE_W(dims)));
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(new_portrait == (VIDEO_SCALE_H(dims) > VIDEO_SCALE_W(dims)));
   assert(test_page == 12 && overlay_canvas.bank->empty_box);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   marquee_fixture = true;
   point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ADD);
   assert(control_count == 1 && selected == 0);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   marquee_fixture = false;
   for (i = 0; i < 2; i++)
   {
      if (i)
      {
         overlay_canvas.bank->marked[0] = overlay_canvas.bank->marked[1] = true;
         overlay_canvas.bank->marked_count = 2;
      }
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
      choose_context_item(dims, MSG_OVERLAY_EDIT_TRANSFER);
      choose_context_item(dims, i ? MSG_OVERLAY_EDIT_MOVE_PAGE : MSG_OVERLAY_EDIT_COPY_PAGE);
      assert(ctx->page_count == 12);
      choose_context_item(dims, MSG_OVERLAY_EDIT_MORE_PAGES);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(transferred == !!i && selected == 1 && test_page == 5u + i);
      assert(overlay_canvas.bank->marked_count == (i ? 2 : 0));
   }
   for (i = 0; i < 2; i++)
   {
      test_page = i;
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_PAGES);
      choose_context_item(dims, MSG_OVERLAY_EDIT_NEW_PAGE);
      assert(ctx->can_pair == !i && ctx->can_fit);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      choose_context_item(dims, i ? MSG_OVERLAY_EDIT_FIT_PORTRAIT : MSG_OVERLAY_EDIT_DUPLICATE_PAIR);
      assert(!ctx->open && test_page == (i ? 15 : 13));
   }
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   overlay_canvas_free();
}

static void collect_binding_caption(void *ctx, unsigned dims,
      int x, int y, int h, const char *text, uint32_t color)
{
   char *captions = (char*)ctx;
   size_t n = strlen(captions);
   assert(x >= 0 && x < (int)VIDEO_SCALE_W(dims));
   assert(y >= 0 && y < (int)VIDEO_SCALE_H(dims) && h > 0);
   assert(n+strlen(text) < 128);
   memcpy(captions+n, text, strlen(text)+1);
}

/* The standalone canvas harness does not link the menu driver. Record
 * which physical position and symbol the editor asks it to draw. */
static unsigned legend_position, legend_family;
static enum menu_button_symbol legend_symbol;
const char *menu_button_default_label(unsigned pos, unsigned family)
{
   legend_position = pos;
   legend_family = family;
   if (family == MENU_BUTTONS_XBOX)
      return pos == RETRO_DEVICE_ID_JOYPAD_A ? "B" : "A";
   if (family == MENU_BUTTONS_NINTENDO)
      return "ZL";
   return "Cross";
}

const uint8_t *menu_button_pixels(enum menu_button_symbol id)
{
   static const uint8_t pixels[6] = {33, 18, 12, 12, 18, 33};
   legend_symbol = id;
   return pixels;
}

static void check_editor_button_styles(void)
{
   static const enum menu_button_symbol symbols[] = {
      MENU_SYMBOL_CIRCLE, MENU_SYMBOL_CROSS, MENU_SYMBOL_TRIANGLE, MENU_SYMBOL_SQUARE
   };
   const unsigned dims = VIDEO_SCALE_PACK(160,48);
   char captions[128] = {0};
   unsigned i;
   assert(!strcmp(overlay_canvas_button_caption(0, OVERLAY_BUTTONS_LAST), "A"));
   assert(!strcmp(overlay_canvas_button_caption(6, OVERLAY_BUTTONS_NINTENDO), "ZL"));
   assert(legend_position == RETRO_DEVICE_ID_JOYPAD_L2 && legend_family == MENU_BUTTONS_NINTENDO);
   overlay_canvas_binding_glyphs(captions, dims, paint, collect_binding_caption,
         OVERLAY_BUTTONS_XBOX, 80, 24, 152, 40, "a|b", 0xffffffff);
   assert(!strcmp(captions, "B+A") && legend_family == MENU_BUTTONS_XBOX);
   assert(legend_position == RETRO_DEVICE_ID_JOYPAD_B);
   for (i = 0; i < ARRAY_SIZE(symbols); i++)
   {
      legend_symbol = MENU_SYMBOL_NONE;
      captions[0] = 0;
      overlay_canvas_binding_glyphs(captions, dims, paint, collect_binding_caption,
            OVERLAY_BUTTONS_PLAYSTATION, 80, 24, 152, 40, canvas_sequence_buttons[i], 0xffffffff);
      assert(legend_symbol == symbols[i] && !*captions && legend_family == MENU_BUTTONS_PLAYSTATION);
   }
   overlay_canvas_binding_glyphs(captions, dims, paint, collect_binding_caption,
         OVERLAY_BUTTONS_PLAYSTATION, 80, 24, 152, 40, "retrok_z", 0xffffffff);
   assert(!strcmp(captions, "Z"));
}

static void check_style_selector(unsigned dims)
{
   unsigned *style = &stick_settings.uints.input_overlay_editor_button_style;
   unsigned saved = *style, i;
   unsigned saved_flags = stick_settings.flags;
   unsigned pad = menu.legend_pad, profile = menu.legend_profile, family = menu.legend_family;
   const struct canvas_frame *frame;
   edited_art[0] = "@shape/button_a/282828ce/c0c0c0ff/4/s1";
   edited_art[2] = "@shape/button_b";
   *style = OVERLAY_BUTTONS_RETROPAD;
   stick_settings.flags &= ~SETTINGS_FLG_MODIFIED;
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_TOOLS, MENU_ACTION_OK);
   for (i = 0; i < overlay_canvas.context.tool_count; i++)
      if (overlay_canvas.context.tools[i] == MSG_OVERLAY_EDIT_CONTROL_STYLE)
         break;
   assert(i < overlay_canvas.context.tool_count);
   for (i = 0; i < overlay_canvas.context.tool_count; i++)
      if (overlay_canvas.context.tools[i] == MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE)
         break;
   assert(i < overlay_canvas.context.tool_count && overlay_canvas.context.tool_count <= CANVAS_TOOL_ROWS);
   overlay_canvas_tool_action(&menu, dims, overlay_canvas.context.tools[i], MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   assert(overlay_canvas.style_focus == OVERLAY_BUTTONS_AUTO+1 && !*style);
   for (i = 0; i < CANVAS_STYLE_MARKS / 4; i++)
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   for (i = 0; i < CANVAS_STYLE_MARKS; i++)
      assert(frame->marks[i].software && frame->marks[i].software->pixels);
   {
      struct texture_image expected = {0};
      const struct texture_image *mark =
            frame->marks[OVERLAY_BUTTONS_PLAYSTATION * ARRAY_SIZE(overlay_button_marks) + 2].software;
      assert(input_overlay_v2_render_art_sized(&expected, "button_cross", mark->width, mark->height));
      assert(!memcmp(mark->pixels, expected.pixels, mark->width * mark->height * sizeof(uint32_t)));
      image_texture_free(&expected);
   }
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   assert(overlay_canvas_try_draw(NULL, VIDEO_SCALE_PACK(240,320), paint, label, NULL));
   menu.legend_pad = 0;
   menu.legend_profile = 1;
   menu.legend_family = MENU_BUTTONS_XBOX;
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->style_auto == OVERLAY_BUTTONS_XBOX && frame->style_current == OVERLAY_BUTTONS_RETROPAD);
   {
      struct texture_image expected = {0};
      const struct texture_image *img = frame->controls[0].software;
      assert(img && input_overlay_v2_render_art_sized(&expected,
               "button_b/282828ce/c0c0c0ff/4/s1", img->width, img->height));
      assert(!memcmp(img->pixels, expected.pixels, img->width * img->height * sizeof(uint32_t)));
      image_texture_free(&expected);
      assert(frame->controls[2].software ==
            frame->marks[OVERLAY_BUTTONS_XBOX * ARRAY_SIZE(overlay_button_marks) + 2].software);
      assert(!strcmp(overlay_editor_art(0), "@shape/button_a/282828ce/c0c0c0ff/4/s1"));
   }
   menu.legend_pad = pad;
   menu.legend_profile = profile;
   menu.legend_family = family;
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!(stick_settings.flags & SETTINGS_FLG_MODIFIED));
   assert(!overlay_canvas.style_focus && !*style);
   overlay_canvas_tool_action(&menu, dims, MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!overlay_canvas.style_focus && *style == OVERLAY_BUTTONS_XBOX);
   assert(stick_settings.flags & SETTINGS_FLG_MODIFIED);
   for (i = 0; i < OVERLAY_BUTTONS_LAST; i++)
   {
      overlay_canvas_tool_action(&menu, dims, MENU_ENUM_LABEL_VALUE_INPUT_OVERLAY_EDITOR_BUTTON_STYLE, MENU_ACTION_OK);
      int h = VIDEO_SCALE_H(dims), list = h * 9 / 20;
      point(&menu, dims, 100, list + i*(h-list)/OVERLAY_BUTTONS_LAST, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.style_focus == i+1);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      point(&menu, dims, VIDEO_SCALE_W(dims)*9/10, h/20, true, MENU_ACTION_NOOP);
      assert(!overlay_canvas.style_focus && *style == i);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   }
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_LAYOUT_STYLE, MENU_ACTION_OK);
   assert(overlay_canvas.style_scope == MSG_OVERLAY_EDIT_LAYOUT_STYLE && overlay_canvas.style_focus == OVERLAY_BUTTONS_AUTO+1);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!layout_style);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_LAYOUT_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(layout_style == OVERLAY_BUTTONS_NINTENDO+1 && *style == OVERLAY_BUTTONS_AUTO);
   assert(overlay_canvas_button_style(&menu) == OVERLAY_BUTTONS_NINTENDO);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_PAGE_STYLE, MENU_ACTION_OK);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->style_auto == OVERLAY_BUTTONS_NINTENDO && !frame->original_art);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!page_style);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_PAGE_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(page_style == OVERLAY_BUTTONS_RETROPAD+1);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_CONTROL_STYLE, MENU_ACTION_OK);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->style_auto == OVERLAY_BUTTONS_RETROPAD && !frame->original_art);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!control_style);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_CONTROL_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[2].software ==
         frame->marks[OVERLAY_BUTTONS_PLAYSTATION * ARRAY_SIZE(overlay_button_marks) + 2].software);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(control_style == OVERLAY_BUTTONS_PLAYSTATION+1);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_PAGE_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[2].software ==
         frame->marks[OVERLAY_BUTTONS_PLAYSTATION * ARRAY_SIZE(overlay_button_marks) + 2].software);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_CONTROL_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!control_style && page_style == OVERLAY_BUTTONS_RETROPAD+1);
   assert(overlay_canvas_button_style(&menu) == OVERLAY_BUTTONS_RETROPAD);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_PAGE_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_UP);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!page_style && overlay_canvas_button_style(&menu) == OVERLAY_BUTTONS_NINTENDO);
   overlay_canvas_tool_action(&menu, dims, MSG_OVERLAY_EDIT_LAYOUT_STYLE, MENU_ACTION_OK);
   point(&menu, dims, 0, 0, false, MENU_ACTION_DOWN);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!layout_style && *style == OVERLAY_BUTTONS_AUTO);
   edited_art[0] = edited_art[2] = NULL;
   *style = saved;
   stick_settings.flags = saved_flags;
}

static void check_auto_button_style(unsigned dims)
{
   static const struct {
      unsigned pad, profile, family, style, expected;
   } cases[] = {
      {0, 0, MENU_BUTTONS_PLAYSTATION, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_RETROPAD},
      {0, 1, MENU_BUTTONS_XBOX, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_XBOX},
      {1, 1, MENU_BUTTONS_XBOX, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_RETROPAD},
      {1, 2, MENU_BUTTONS_PLAYSTATION, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_PLAYSTATION},
      {1, 2, MENU_BUTTONS_NINTENDO, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_NINTENDO},
      {1, 2, MENU_BUTTONS_AUTO, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_RETROPAD},
      {0, 1, MENU_BUTTONS_XBOX, OVERLAY_BUTTONS_NINTENDO, OVERLAY_BUTTONS_NINTENDO},
      {MAX_USERS, MAX_USERS+1, MENU_BUTTONS_XBOX, OVERLAY_BUTTONS_AUTO, OVERLAY_BUTTONS_RETROPAD},
      {0, 1, MENU_BUTTONS_XBOX, OVERLAY_BUTTONS_LAST, OVERLAY_BUTTONS_RETROPAD}
   };
   unsigned pad = menu.legend_pad, profile = menu.legend_profile;
   unsigned family = menu.legend_family, i;
   bool keyboard = menu.legend_keyboard;
   unsigned style = stick_settings.uints.input_overlay_editor_button_style;
   menu.legend_keyboard = true;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      const struct canvas_frame *frame;
      menu.legend_pad = cases[i].pad;
      menu.legend_profile = cases[i].profile;
      menu.legend_family = cases[i].family;
      stick_settings.uints.input_overlay_editor_button_style = cases[i].style;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
      assert(frame->repeat.button_style == cases[i].expected);
      assert(frame->repeat.reviewing && frame->repeat.modified == 2);
      assert(stick_settings.uints.input_overlay_editor_button_style == cases[i].style);
   }
   menu.legend_pad = pad;
   menu.legend_profile = profile;
   menu.legend_family = family;
   menu.legend_keyboard = keyboard;
   stick_settings.uints.input_overlay_editor_button_style = style;
}

static void check_binding_glyphs(void)
{
   static const char *const bindings[] = {
      "a|x", "retrok_z", "retrok_f12", "retrok_space", "up|left", "start"
   };
   static const char *const expected[] = {
      "A+X", "Z", "F12", "SPACE", "Up+Left", "START"
   };
   unsigned i;
   int w;
   for (w = 8; w <= 256; w *= 2)
      for (i = 0; i < ARRAY_SIZE(bindings); i++)
      {
         char captions[128] = {0};
         overlay_canvas_binding_glyphs(captions, VIDEO_SCALE_PACK(w,32),
               paint, collect_binding_caption, OVERLAY_BUTTONS_RETROPAD, w/2, 16, w, 32, bindings[i], 0xffffffff);
         assert(!strcmp(captions, expected[i]));
      }
}

static void check_binding_review_pages(void)
{
   static struct canvas_frame frame;
   struct canvas_bank bank = {0};
   struct overlay_binding_edit edits[CANVAS_REVIEW_ROWS+2];
   unsigned char flags[CANVAS_REVIEW_ROWS+2];
   unsigned i;
   bank.edits = edits;
   bank.binding_flags = flags;
   frame.bank = &bank;
   frame.repeat.batch_count = ARRAY_SIZE(edits);
   frame.repeat.modified = ARRAY_SIZE(edits)-1;
   for (i = 0; i < ARRAY_SIZE(edits); i++)
   {
      edits[i].index = i;
      flags[i] = i == 1 ? 0 : CANVAS_MODIFIED;
      strcpy(edits[i].binding, i == ARRAY_SIZE(edits)-1 ? "retrok_z" : "x");
   }
   overlay_canvas_review_snapshot(&frame);
   assert(!strcmp(frame.review[1].before, "a"));
   assert(!strcmp(frame.review[CANVAS_REVIEW_ROWS-1].after, "x"));
   frame.repeat.review_pos = CANVAS_REVIEW_ROWS;
   overlay_canvas_review_snapshot(&frame);
   assert(!strcmp(frame.review[0].before, "a"));
   assert(!strcmp(frame.review[0].after, "retrok_z"));
   overlay_canvas_review_draw(NULL, VIDEO_SCALE_PACK(600,400), paint, label, &frame);
   frame.bank = NULL;
}

static void check_marquee_move(bool reverse)
{
   unsigned selected = 2;
   unsigned dims = VIDEO_SCALE_PACK(600,400);
   unsigned start_count;
   int x0 = reverse ? 365 : 35;
   int y0 = reverse ? 297 : 140;
   int x1 = reverse ? 35 : 365;
   int y1 = reverse ? 140 : 297;

   marquee_fixture = true;
   control_count = 3;
   group_x[0] = 0.20f;
   group_x[1] = 0.47f;
   group_x[2] = 0.84f;
   group_y[0] = group_y[1] = group_y[2] = 0.50f;
   menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   assert(menu_overlay_canvas_open(&selected));
   {
      struct canvas_repeat *r = &overlay_canvas.repeat;
      overlay_canvas_prepare(true);
      check_style_selector(dims);
      assert(overlay_canvas_same_binding("a|b|x", "x|a|b"));
      assert(!overlay_canvas_same_binding("a|b", "b|x"));
      assert(!overlay_canvas_same_binding("a", "a|b"));
      overlay_canvas_batch_open(&menu, selected, false);
      assert(!mapping_blocked && !r->duplicates && !r->modified && !r->unassigned);
      point(&menu, dims, 120, 210, false, MENU_ACTION_NOOP);
      point(&menu, dims, 120, 210, true, MENU_ACTION_NOOP);
      point(&menu, dims, 120, 210, false, MENU_ACTION_NOOP);
      assert(r->batch_active == 0 && !mapping_blocked);
      /* Corrections are explicit, remain drafts, and use the same
       * conflict policy as capture. */
      overlay_canvas_batch_stage(r, &overlay_canvas.bank->edits[0], reverse ? "a" : "retrok_z");
      if (reverse)
         overlay_canvas_batch_stage(r, &overlay_canvas.bank->edits[1], "retrok_z");
      assert(overlay_canvas_batch_scan(r));
      point(&menu, dims, 550, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 550, 2, false, MENU_ACTION_NOOP);
      point(&menu, dims, 470, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 470, 2, false, MENU_ACTION_NOOP);
      assert(r->guided && r->batch_active == 2);
      menu.legend_held[0] = 1;
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      assert(!r->mismatch && mapping_blocked);
      menu.legend_held[0] = 0;
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      assert(r->mismatch && !mapping_blocked && !r->tested && !strcmp(r->binding, "b"));
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      assert(r->guided && !r->mismatch && mapping_blocked);
      if (reverse)
         capture_code = RETROK_z;
      else
      {
         menu.legend_held[0] = 1u << 8;
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         menu.legend_held[0] |= 1u << 9;
      }
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(!r->mismatch);
      capture_code = menu.legend_held[0] = 0;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(r->mismatch && !strcmp(r->binding, reverse ? "retrok_z" : "a|x"));
      {
         char captions[128] = {0};
         overlay_canvas_batch_test_draw(captions, dims, paint, collect_binding_caption, r, 33);
         assert(strstr(captions, "Z") && strstr(captions, reverse ? "A" : "A+X"));
         assert(!strstr(captions, "retrok_") && !strchr(captions, '|'));
      }
      assert(!strcmp(overlay_canvas.bank->edits[0].binding, reverse ? "a" : "retrok_z"));
      point(&menu, dims, 300, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 300, 2, false, MENU_ACTION_NOOP);
      if (reverse)
      {
         assert(r->correcting && r->conflict_options == 4 && r->conflict_pos == 1);
         point(&menu, dims, 375, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 375, 2, false, MENU_ACTION_NOOP);
         assert(!strcmp(overlay_canvas.bank->edits[1].binding, "a"));
      }
      assert(r->reviewing && !r->testing && !r->correcting && !mapping_blocked);
      assert(!r->tested && !strcmp(overlay_canvas.bank->edits[0].binding, reverse ? "retrok_z" : "a|x"));
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      overlay_canvas_batch_open(&menu, selected, false);
      /* A shared key must be released between guided targets. */
      overlay_canvas_batch_stage(r, &overlay_canvas.bank->edits[0], "retrok_z");
      overlay_canvas_batch_stage(r, &overlay_canvas.bank->edits[1], "nul");
      overlay_canvas_batch_stage(r, &overlay_canvas.bank->edits[2], "retrok_z");
      assert(overlay_canvas_batch_scan(r) && r->testable == 2);
      point(&menu, dims, 550, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 550, 2, false, MENU_ACTION_NOOP);
      point(&menu, dims, 470, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 470, 2, false, MENU_ACTION_NOOP);
      assert(r->guided && r->testing && r->batch_active == 2 && mapping_blocked);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 282, 215, true, MENU_ACTION_NOOP);
      point(&menu, dims, 282, 215, false, MENU_ACTION_NOOP);
      assert(!r->tested);
      capture_code = RETROK_z;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(r->tested == 1 && !r->capture_ready && r->batch_active == 2);
      assert(overlay_canvas.bank->sprites[2].lab_down && !overlay_canvas.bank->sprites[1].lab_down);
      capture_code = 0;
      menu.current_time_us += 1000000;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(r->batch_active == 1 && r->capture_ready && r->seconds == 20);
      if (reverse)
      {
         capture_code = RETROK_ESCAPE;
         point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
         capture_code = 0;
         assert(r->reviewing && !mapping_blocked && r->tested == 1);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(r->testing && r->guided && r->batch_active == 1);
      }
      point(&menu, dims, 282, 215, true, MENU_ACTION_NOOP);
      point(&menu, dims, 282, 215, false, MENU_ACTION_NOOP);
      assert(r->reviewing && !mapping_blocked && !r->testing && r->tested == 2);
      assert(r->modified == 3 && last_message == MSG_OVERLAY_EDIT_BATCH_COMPLETE);
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      assert(r->reviewing && !mapping_blocked);
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      overlay_canvas_batch_open(&menu, selected, true);
      assert(mapping_blocked && r->batch_count == 3);
      /* A match outside the queue must never offer to change that control. */
      r->batch_count = 1;
      strcpy(r->binding, "a");
      assert(overlay_canvas_batch_conflict(r) && r->conflict_options == 2);
      r->batch_count = 3;
      r->conflict_options = 0;
      r->tool = 3;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      menu.legend_held[0] = 1u << 8;
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      menu.legend_held[0] = 0;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(!mapping_blocked && r->conflict_options == 4 && r->conflict_pos == 1);
      {
         char captions[128] = {0};
         assert(!strcmp(r->display_binding, "a"));
         assert(overlay_canvas_try_draw(captions, dims, paint, collect_binding_caption, NULL));
         assert(strchr(captions, 'A') && !strchr(captions, '|'));
      }
      assert(!r->batch_done && overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, reverse ? 525 : 375, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(!strcmp(overlay_canvas.bank->edits[1].binding, reverse ? "nul" : "b"));
      assert(r->batch_done == 2 && !r->conflict_options);
      assert(!r->duplicates && r->modified == 2 && r->unassigned == (unsigned)reverse);
      assert(!r->tested && r->testable == (reverse ? 1u : 2u));
      assert(overlay_canvas.bank->binding_flags[0] == (CANVAS_MODIFIED |
            (reverse ? CANVAS_UNASSIGNED : 0)));
      assert(mapping_blocked && r->batch_pos == 1);
      if (reverse)
      {
         point(&menu, dims, 300, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 300, 2, false, MENU_ACTION_NOOP);
         point(&menu, dims, 430, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 430, 2, false, MENU_ACTION_NOOP);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         point(&menu, dims, 0, 100, false, MENU_ACTION_RIGHT);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(!mapping_blocked && r->batch_filter == 2 && r->issue_target);
         assert(r->batch_pos == 1 && !r->no_match);
         point(&menu, dims, 230, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 230, 2, false, MENU_ACTION_NOOP);
      }
      capture_code = RETROK_z;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      {
         char captions[128] = {0};
         assert(!strcmp(r->display_binding, "retrok_z") && !strstr(r->batch_label, "retrok_"));
         assert(overlay_canvas_try_draw(captions, dims, paint, collect_binding_caption, NULL));
         assert(strchr(captions, 'Z') && !strstr(captions, "retrok_"));
      }
      capture_code = 0;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      if (reverse)
      {
         assert(!mapping_blocked && r->batch_pos == 1 && !r->unassigned);
         point(&menu, dims, 165, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 165, 2, false, MENU_ACTION_NOOP);
         point(&menu, dims, 230, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 230, 2, false, MENU_ACTION_NOOP);
      }
      assert(r->batch_done == 2 && r->batch_pos == 2);
      menu.legend_held[0] = 1u << 8;
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      menu.legend_held[0] = 0;
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
      assert(r->conflict_options == 4 && r->conflict_pos == 0);
      if (!reverse)
      {
         point(&menu, dims, 0, 100, false, MENU_ACTION_RIGHT);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(!r->conflict_options && r->batch_done == 3);
         assert(r->duplicates == 2 && r->modified == 3 && !r->unassigned);
         assert(overlay_canvas.bank->binding_flags[2] == (CANVAS_DUPLICATE | CANVAS_MODIFIED));
         assert(!strcmp(overlay_canvas.bank->edits[2].binding, "a"));
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         /* Jump wraps, skips the unrelated keyboard draft and keeps
          * capture paused after repairing one duplicate. */
         point(&menu, dims, 500, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 500, 2, false, MENU_ACTION_NOOP);
         assert(r->batch_pos == 0 && r->issue_target);
         point(&menu, dims, 0, 100, false, MENU_ACTION_LEFT);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(r->batch_filter == 1);
         point(&menu, dims, 0, 100, false, MENU_ACTION_RIGHT);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(r->batch_pos == 2 && r->issue_target);
         point(&menu, dims, 230, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 230, 2, false, MENU_ACTION_NOOP);
         menu.legend_held[0] = 1u << 9;
         point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
         menu.legend_held[0] = 0;
         point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
         assert(!mapping_blocked && !r->duplicates && r->tool == 7);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(r->no_match && r->batch_pos == 2);
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
         point(&menu, dims, 365, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 365, 2, false, MENU_ACTION_NOOP);
         assert(!r->duplicates && r->modified == 2 && !r->unassigned);
         assert(!overlay_canvas.bank->binding_flags[1]);
         assert(overlay_canvas.bank->binding_flags[2] == CANVAS_MODIFIED);
         point(&menu, dims, 430, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 430, 2, false, MENU_ACTION_NOOP);
         assert(r->batch_filter == 2 && !r->no_match);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         point(&menu, dims, 0, 100, false, MENU_ACTION_RIGHT);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(r->batch_filter == 3 && r->batch_pos == 0);
         assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      }
      else
      {
         point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
         assert(!r->conflict_options && r->batch_done == 2);
      }
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 550, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 550, 2, false, MENU_ACTION_NOOP);
      assert(r->reviewing && r->modified == 2 && !mapping_blocked);
      check_auto_button_style(dims);
      point(&menu, dims, 385, 2, true, MENU_ACTION_NOOP);
      assert(r->testing && !r->reviewing && mapping_blocked && !r->capture_ready);
      point(&menu, dims, 385, 2, false, MENU_ACTION_NOOP);
      assert(r->capture_ready && overlay_canvas_two_touches());
      menu.legend_held[0] = 1u << 8;
      assert(!r->tested && r->testable == 2);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      if (reverse)
      {
         menu.legend_held[0] = 0;
         menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
         point(&menu, dims, 504, 215, true, MENU_ACTION_NOOP);
         assert(r->tested == 1 && (overlay_canvas.bank->binding_flags[2] & CANVAS_TESTED));
         point(&menu, dims, 504, 215, false, MENU_ACTION_NOOP);
         menu.input_state.pointer.type = MENU_POINTER_MOUSE;
         menu.legend_held[0] = 1u << 8;
      }
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      assert(r->tested == 1 && (overlay_canvas.bank->binding_flags[2] & CANVAS_TESTED));
      assert(!(overlay_canvas.bank->binding_flags[0] & CANVAS_TESTED));
      menu.legend_held[0] = 0;
      point(&menu, dims, 20, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 20, 2, false, MENU_ACTION_NOOP);
      assert(r->reviewing && !mapping_blocked && r->tested == 1);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 385, 2, true, MENU_ACTION_NOOP);
      point(&menu, dims, 385, 2, false, MENU_ACTION_NOOP);
      assert(r->testing && r->tested == 1);
      menu.legend_held[0] = 1u << 8;
      capture_code = RETROK_z;
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      assert(overlay_canvas.bank->sprites[2].lab_down && overlay_canvas.bank->sprites[0].lab_down);
      assert(r->live_count == 2 && !strcmp(r->live[0].binding, "retrok_z"));
      assert(r->live[1].index == 2 && !strcmp(r->live[1].binding, "a"));
      {
         char captions[128] = {0};
         overlay_canvas_batch_test_draw(captions, dims, paint, collect_binding_caption, r, 33);
         assert(strstr(captions, "#1Z") && strstr(captions, "#3A") && !strstr(captions, "retrok_"));
         {
            struct canvas_repeat extra = *r;
            extra.live_count = 5;
            extra.live[2].index = 3;
            strcpy(extra.live[2].binding, "a|x");
            captions[0] = 0;
            overlay_canvas_batch_test_draw(captions, VIDEO_SCALE_PACK(320,240), paint,
                  collect_binding_caption, &extra, 20);
            assert(strstr(captions, "#4A+X") && strstr(captions, "+2"));
         }
      }
      assert(r->tested == 2 && r->testable == 2);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      menu.legend_held[0] = 1;
      capture_code = 0;
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      assert(r->testing && !overlay_canvas.bank->sprites[2].lab_down);
      menu.legend_held[0] = 0;
      point(&menu, dims, 120, 215, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.bank->sprites[0].lab_down && r->live_count == 1 && !strcmp(r->live[0].binding, "retrok_z"));
      menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      overlay_canvas.second_down = true;
      overlay_canvas.second_pos = VIDEO_POS_PACK(504, 215);
      point(&menu, dims, 120, 215, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.bank->sprites[0].lab_down && overlay_canvas.bank->sprites[2].lab_down);
      overlay_canvas.second_down = false;
      menu.input_state.pointer.type = MENU_POINTER_MOUSE;
      if (reverse)
         menu.current_time_us = r->capture_until;
      else
         capture_code = RETROK_ESCAPE;
      point(&menu, dims, 120, 215, false, MENU_ACTION_NOOP);
      capture_code = 0;
      assert(!r->testing && r->reviewing && !mapping_blocked && r->modified == 2);
      assert(r->tested == 2 && r->testable == 2);
      assert(!overlay_canvas.bank->sprites[0].lab_down);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      point(&menu, dims, 0, 100, false, MENU_ACTION_DOWN);
      assert(r->review_pos == 1);
      point(&menu, dims, 0, 100, false, MENU_ACTION_CANCEL);
      assert(!r->reviewing && r->batch_done == 2);
      point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
      assert(r->reviewing && r->review_pos == 0);
      if (!reverse)
      {
         point(&menu, dims, 300, 150, true, MENU_ACTION_NOOP);
         point(&menu, dims, 300, 150, false, MENU_ACTION_NOOP);
         assert(r->review_pos == 1 && r->review_tool == 3);
         point(&menu, dims, 0, 100, false, MENU_ACTION_OK);
         assert(r->reviewing && r->modified == 1 && !r->review_pos);
         assert(r->tested == 1 && r->testable == 1);
         assert(!strcmp(overlay_canvas.bank->edits[0].binding, "a"));
         overlay_canvas_batch_stage(r, &overlay_canvas.bank->edits[0], "x");
         assert(overlay_canvas_batch_scan(r));
         assert(!r->tested && r->testable == 1);
         assert(!*overlay_canvas.bank->edits[1].binding);
         assert(!strcmp(overlay_canvas.bank->edits[0].binding, "x"));
         point(&menu, dims, 300, 2, true, MENU_ACTION_NOOP);
         point(&menu, dims, 300, 2, false, MENU_ACTION_NOOP);
         assert(!r->reviewing && !r->modified && !r->batch_done);
      }
      point(&menu, dims, reverse ? 550 : 30, 2, true, MENU_ACTION_NOOP);
      assert(!mapping_blocked && !r->batch_count);
      point(&menu, dims, 0, 100, false, MENU_ACTION_NOOP);
   }
   {
      struct canvas_view view;
      float tx = 0.523f, ty = 0.504f;
      overlay_canvas_view(dims, overlay_editor_aspect(), &view);
      overlay_canvas.w = overlay_canvas.h = 0.10f;
      overlay_canvas_snap(&view, 1, &tx, &ty);
      assert(fabsf(tx - 0.52f) < 0.0001f && overlay_canvas.guide_x == tx);
      assert(fabsf(ty - 0.50f) < 0.0001f && overlay_canvas.guide_y == ty);
      assert(fabsf(overlay_canvas.gaps[0].a - 0.30f) < 0.0001f);
      assert(fabsf(overlay_canvas.gaps[0].d - 0.74f) < 0.0001f);
      /* Continue the gap after two existing controls, in either direction. */
      tx = 0.743f;
      overlay_canvas_snap(&view, 2, &tx, &ty);
      assert(fabsf(tx - 0.74f) < 0.0001f);
      assert(fabsf(overlay_canvas.gaps[0].b - overlay_canvas.gaps[0].a - 0.07f) < 0.0001f);
      group_x[1] = 0.57f;
      tx = 0.303f;
      overlay_canvas_snap(&view, 0, &tx, &ty);
      assert(fabsf(tx - 0.30f) < 0.0001f);
      assert(fabsf(overlay_canvas.gaps[0].d - overlay_canvas.gaps[0].c - 0.07f) < 0.0001f);
      group_x[1] = 0.47f;
      group_y[0] = 0.16f;
      group_y[1] = 0.50f;
      group_x[0] = group_x[1] = group_x[2] = 0.4f;
      overlay_canvas.h = 0.14f;
      tx = 0.4f;
      ty = 0.843f;
      overlay_canvas_snap(&view, 2, &tx, &ty);
      assert(fabsf(ty - 0.84f) < 0.0001f && overlay_canvas.gaps[1].b > 0);
      layer_hidden = true;
      ty = 0.843f;
      overlay_canvas_snap(&view, 2, &tx, &ty);
      assert(fabsf(ty - 0.843f) < 0.0001f && !overlay_canvas.gaps[1].b);
      layer_hidden = false;
      group_x[0] = 0.20f;
      group_x[1] = 0.47f;
      group_x[2] = 0.84f;
      group_y[0] = 0.50f;
      linked_layers = true;
      overlay_canvas_snap_selection(1);
      assert(fabsf(overlay_canvas.w - 0.42f) < 0.0001f);
      assert(overlay_canvas.bank->modified[0] && overlay_canvas.bank->modified[2]);
      linked_layers = false;
      overlay_canvas_stop_drag();
      assert(overlay_canvas.gaps[0].b == 0);
   }
   point(&menu, dims, x0, y0, false, MENU_ACTION_NOOP);
   point(&menu, dims, x0, y0, true, MENU_ACTION_NOOP);
   point(&menu, dims, x1, y1, true, MENU_ACTION_NOOP);
   point(&menu, dims, x1, y1, false, MENU_ACTION_NOOP);

   assert(overlay_canvas.bank->marked_count == 2);
   assert(overlay_canvas.bank->marked[0] && overlay_canvas.bank->marked[1]);
   assert(!overlay_canvas.bank->marked[2]);
   {
      struct canvas_view v;
      struct canvas_handles p;
      unsigned before = begins;
      int x, y;
      overlay_canvas_view(dims, overlay_editor_aspect(), &v);
      {
         int px = v.x + (int)(0.20f*v.w);
         int py = v.y + v.h/2;
         int shift = (int)(0.165f*v.w);
         int j;
         overlay_canvas.snap = 1;
         point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
         assert(overlay_canvas.snap_selection && fabsf(overlay_canvas.w-0.235f) < 0.0001f);
         point(&menu, dims, px+shift, py, true, MENU_ACTION_NOOP);
         assert(fabsf(group_x[0]-0.365f) < 0.0001f);
         for (j = 1; j <= 16; j++)
            point(&menu, dims, px+shift+j, py, true, MENU_ACTION_NOOP);
         assert(group_x[0] > 0.38f && fabsf(group_x[1]-group_x[0]-0.27f) < 0.0001f);
         point(&menu, dims, px, py, true, MENU_ACTION_NOOP);
         point(&menu, dims, px, py, false, MENU_ACTION_NOOP);
         assert(!overlay_canvas.snap_selection && overlay_canvas.guide_y < 0);
         assert(fabsf(group_x[0]-0.2f) < 0.0001f);
         overlay_canvas.snap = 0;
         before = begins;
      }
      assert(overlay_canvas_handles(&v, &overlay_canvas.bank->group, &p));
      x = p.x[GRIP_X];
      y = p.y[GRIP_X];
      point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
      point(&menu, dims, x - 3, y, true, MENU_ACTION_NOOP);
      assert(last_factor > 0.9f && last_factor < 1);
      overlay_canvas.snap = 1;
      assert(overlay_canvas_grip_snap(true, false, 0.499f, v.w) == 0.5f);
      overlay_canvas.snap = 2;
      point(&menu, dims, x - 2*p.radius, y, true, MENU_ACTION_NOOP);
      assert(overlay_canvas.guide_x > 0 && overlay_canvas.guide_y < 0);
      assert(fabsf(roundf(overlay_canvas.guide_x*20) - overlay_canvas.guide_x*20) < 0.0001f);
      overlay_canvas.snap = 0;
      assert(arranged == OVERLAY_ARRANGE_NARROW);
      point(&menu, dims, x, y, false, MENU_ACTION_NOOP);
      assert(begins == before + 1 && ends == begins);
      point(&menu, dims, p.x[GRIP_TURN], p.y[GRIP_TURN], true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(arranged == OVERLAY_ARRANGE_TURN_RIGHT);
      menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      x = p.x[GRIP_SIZE];
      y = p.y[GRIP_SIZE];
      point(&menu, dims, x, y, true, MENU_ACTION_NOOP);
      point(&menu, dims, x+3, y+3, true, MENU_ACTION_NOOP);
      assert(last_factor > 1 && last_factor < 1.1f);
      overlay_canvas.snap = 2;
      point(&menu, dims, x+p.radius, y+p.radius, true, MENU_ACTION_NOOP);
      {
         float edge = overlay_canvas.bank->group.l +
               overlay_canvas.grip_width * overlay_canvas.grip_scale;
         assert(fabsf(edge*20 - roundf(edge*20)) < 0.0001f);
      }
      overlay_canvas.snap = 0;
      assert(arranged == OVERLAY_ARRANGE_GROW && !overlay_canvas.touching);
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      assert(begins == before + 2 && begins == ends);
      point(&menu, dims, p.x[GRIP_TURN], p.y[GRIP_TURN], true, MENU_ACTION_NOOP);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(arranged == OVERLAY_ARRANGE_GROW && !overlay_canvas.grip);
      menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   }

   style_pastes = 0;
   assert(input_overlay_v2_style_parse("circle", &overlay_canvas.copied_style));
   point(&menu, dims, 120, 216, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ARRANGE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ALIGN);
   assert(overlay_canvas.align_tool == 1 && overlay_canvas.align_valid);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(arranged == OVERLAY_ARRANGE_CENTER_X);
   point(&menu, dims, VIDEO_SCALE_W(dims)/2, 6, true, MENU_ACTION_NOOP);
   assert(overlay_canvas.align_tool == 5 && arranged == OVERLAY_ARRANGE_CENTER_X);
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   assert(arranged == OVERLAY_ARRANGE_CENTER_Y);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.align_tool && overlay_canvas.bank->marked_count == 2);
   point(&menu, dims, 120, 216, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ARRANGE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TRANSFORM);
   choose_context_item(dims, MSG_OVERLAY_EDIT_TURN_RIGHT);
   assert(arranged == OVERLAY_ARRANGE_TURN_RIGHT && overlay_canvas.context.open);
   choose_context_item(dims, MSG_OVERLAY_EDIT_MIRROR_Y);
   assert(arranged == OVERLAY_ARRANGE_MIRROR_Y && overlay_canvas.context.open);
   choose_context_item(dims, MSG_OVERLAY_EDIT_WIDEN);
   assert(arranged == OVERLAY_ARRANGE_WIDEN && overlay_canvas.bank->marked_count == 2);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   point(&menu, dims, 120, 216, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ARRANGE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLES);
   choose_context_item(dims, MSG_OVERLAY_EDIT_PASTE_STYLE);
   assert(!overlay_canvas.context.open && style_pastes == 2);
   assert(!overlay_canvas.bank->sprites[0].restyled);
   assert(overlay_canvas.bank->sprites[1].restyled);
   assert(!overlay_canvas.bank->sprites[2].restyled);
   assert(menu_overlay_canvas_key(true, RETROK_v, true, true));
   menu_overlay_canvas_key(false, RETROK_v, true, true);
   point(&menu, dims, 120, 216, false, MENU_ACTION_NOOP);
   assert(style_pastes == 4 && overlay_canvas.bank->marked_count == 2);
   menu.overlay_clip_keys = CANVAS_COPY_STYLE;
   point(&menu, dims, 120, 216, false, MENU_ACTION_NOOP);
   assert(last_message == MSG_OVERLAY_STYLE_SOURCE);
   effect_edits = 0;
   point(&menu, dims, 120, 216, false, MENU_ACTION_SEARCH);
   choose_context_item(dims, MSG_OVERLAY_EDIT_ARRANGE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STYLE);
   overlay_canvas.bank->sprites[1].motion.duration_ms = 777;
   choose_context_item(dims, MSG_OVERLAY_EDIT_PULSE);
   choose_context_item(dims, MSG_OVERLAY_EDIT_EFFECT_SPEED);
   assert(overlay_canvas.bank->sprites[1].motion.duration_ms == 777);
   assert(effect_edits == 2 && overlay_canvas.context.open);
   choose_context_item(dims, MSG_OVERLAY_EDIT_FINISH);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   {
      struct canvas_bank *bank = overlay_canvas.bank;
      const struct canvas_frame *frame;
      assert(bank->sprites[0].draft && bank->sprites[1].draft && !bank->sprites[2].draft);
      assert(bank->sprites[0].draft != bank->sprites[1].draft);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
      assert(frame->controls[0].preview == bank->sprites[0].draft);
      assert(frame->controls[1].preview == bank->sprites[1].draft);
      assert(frame->controls[2].preview == bank->sprites[2].preview);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      assert(!bank->sprites[0].draft && !bank->sprites[1].draft);
      assert(bank->marked_count == 2);
   }
   choose_context_item(dims, MSG_OVERLAY_EDIT_SHAPE);
   assert(overlay_canvas.context.gallery && !overlay_canvas.context.colors);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!strcmp(picked_shape, "rounded-rect"));
   assert(overlay_canvas.context.tools[5] == MSG_OVERLAY_EDIT_RADIUS);
   assert(overlay_canvas.context.tool_count == 14);
   choose_context_item(dims, MSG_OVERLAY_EDIT_OPACITY);
   assert(style_delta == 1 && overlay_canvas.context.open);
   choose_context_item(dims, MSG_OVERLAY_EDIT_STROKE_WIDTH);
   point(&menu, dims, 0, 0, false, MENU_ACTION_LEFT);
   assert(style_delta == -1 && overlay_canvas.context.open);
   choose_context_item(dims, MSG_OVERLAY_EDIT_FILL);
   assert(overlay_canvas.context.gallery);
   point(&menu, dims, 0, 0, false, MENU_ACTION_RIGHT);
   point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
   assert(!overlay_canvas.context.gallery && picked_color == canvas_palette[overlay_canvas.context.tile]);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(overlay_canvas.bank->marked_count == 2);

   /* Finish the previews before measuring position-only edits. */
   while (overlay_canvas.bank->next_preview < overlay_canvas.bank->count)
      point(&menu, dims, 150, 236, false, MENU_ACTION_NOOP);
   art_reads = 0;
   /* Grab the first of the enclosed controls and move over two frames. */
   assert(begins == ends);
   start_count = begins;
   point(&menu, dims, 120, 216, true, MENU_ACTION_NOOP);
   assert(art_reads <= control_count);
   art_reads = 0;
   point(&menu, dims, 136, 225, true, MENU_ACTION_NOOP);
   point(&menu, dims, 150, 236, true, MENU_ACTION_NOOP);
   point(&menu, dims, 150, 236, false, MENU_ACTION_NOOP);
   assert(begins == start_count + 1 && ends == begins);
   assert(art_reads == 0);
   assert(fabs(group_x[0] - 0.25f) < 0.002f);
   assert(fabs(group_x[1] - 0.52f) < 0.002f);
   assert(fabs(group_y[0] - (0.50f + 20.0f / 367)) < 0.002f);
   assert(fabs(group_y[1] - group_y[0]) < 0.002f);
   assert(group_x[2] == 0.84f && group_y[2] == 0.50f);
   menu.overlay_clip_keys = 1;
   point(&menu, dims, 180, 90, false, MENU_ACTION_NOOP);
   menu.overlay_clip_keys = 2;
   point(&menu, dims, 180, 90, false, MENU_ACTION_NOOP);
   assert(selected == 3 && control_count == 5 && overlay_canvas.bank->marked_count == 2);
   assert(overlay_canvas.bank->marked[3] && overlay_canvas.bank->marked[4]);
   point(&menu, dims, 180, 90, false, MENU_ACTION_NOOP);
   point(&menu, dims, 180, 90, true, MENU_ACTION_NOOP);
   point(&menu, dims, 210, 90, true, MENU_ACTION_NOOP);
   point(&menu, dims, 210, 90, false, MENU_ACTION_NOOP);
   assert(fabs(group_x[3] - 0.35f) < 0.002f && fabs(group_x[4] - 0.45f) < 0.002f);
   assert(fabs(group_x[0] - 0.25f) < 0.002f);
   while (overlay_canvas.bank->next_preview < overlay_canvas.bank->count)
      point(&menu, dims, 210, 90, false, MENU_ACTION_NOOP);
   art_reads = 0;
   point(&menu, dims, 210, 90, false, MENU_ACTION_LEFT);
   assert(art_reads == 0);
   assert(fabs(group_x[3] - 0.345f) < 0.002f && fabs(group_x[4] - 0.445f) < 0.002f);
   assert(fabs(group_x[0] - 0.25f) < 0.002f);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   overlay_canvas_free();
   marquee_fixture = false;
}

static void check_marquee_delete(bool all)
{
   unsigned selected = 2;
   unsigned dims = VIDEO_SCALE_PACK(600,400);
   int x = all ? 10 : 205;

   marquee_fixture = true;
   control_count = 3;
   group_x[0] = 0.20f;
   group_x[1] = 0.47f;
   group_x[2] = 0.84f;
   group_y[0] = group_y[1] = group_y[2] = 0.50f;
   menu.legend_keys = 0;
   assert(menu_overlay_canvas_open(&selected));
   /* An empty box clears the old target for Delete. */
   point(&menu, dims, 10, 70, false, MENU_ACTION_NOOP);
   point(&menu, dims, 10, 70, true, MENU_ACTION_NOOP);
   point(&menu, dims, 45, 98, true, MENU_ACTION_NOOP);
   point(&menu, dims, 45, 98, false, MENU_ACTION_NOOP);
   menu.legend_keys = 1u << RETRO_DEVICE_ID_JOYPAD_Y;
   point(&menu, dims, 45, 98, false, MENU_ACTION_SCAN);
   assert(control_count == 3 && overlay_canvas.bank->empty_box);
   menu.legend_keys = 0;
   point(&menu, dims, x, 140, false, MENU_ACTION_NOOP);
   point(&menu, dims, x, 140, true, MENU_ACTION_NOOP);
   point(&menu, dims, 575, 297, true, MENU_ACTION_NOOP);
   point(&menu, dims, 575, 297, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.bank->marked_count == (all ? 3u : 2u));
   menu.legend_keys = 1u << RETRO_DEVICE_ID_JOYPAD_Y;
   point(&menu, dims, 575, 297, false, MENU_ACTION_SCAN);
   assert(selected == 0 && control_count == (all ? 0u : 1u));
   if (all)
   {
      assert(overlay_canvas.selection && suspended && overlay_canvas.bank->empty_box);
      assert(!overlay_canvas.bank->sprites && !overlay_canvas.bank->marked);
      assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
      menu.legend_keys = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      assert(overlay_canvas.context.open && !overlay_canvas.context.target);
      point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
      assert(control_count == 1 && selected == 0 && suspended);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SEARCH);
      choose_context_item(dims, MSG_OVERLAY_EDIT_ADD_CONTROL);
      assert(overlay_canvas_choice(&overlay_canvas.context, 0) == MSG_OVERLAY_EDIT_ADD_STICK_LEFT);
      assert(overlay_canvas_choice(&overlay_canvas.context, 1) == MSG_OVERLAY_EDIT_ADD_STICK_RIGHT);
      assert(overlay_canvas_choice(&overlay_canvas.context, 3) == MSG_OVERLAY_EDIT_ADD_FADER_H);
      assert(overlay_canvas_choice(&overlay_canvas.context, 4) == MSG_OVERLAY_EDIT_ADD_FADER_V);
      assert(overlay_canvas_choice(&overlay_canvas.context, 5) == MSG_OVERLAY_EDIT_ADD_LED);
      choose_context_item(dims, MSG_OVERLAY_EDIT_ADD_KNOB);
      assert(control_count == 2 && selected == 1 && !overlay_canvas.context.open);
   }
   else
   {
      assert(overlay_canvas.selection && group_x[0] == 0.20f);
      point(&menu, dims, 575, 297, false, MENU_ACTION_SCAN);
      assert(control_count == 1 && selected == 0);
      menu.legend_keys = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   }
   overlay_canvas_free();
   menu.legend_keys = 0;
   marquee_fixture = false;
}

#ifdef HAVE_RPNG
static bool clipboard_ready;
static gfx_display_t display;
static unsigned imported;
static bool replaced;
gfx_display_t *disp_get_ptr(void) { return &display; }
unsigned video_driver_get_ui_layer_dims(unsigned layer) { return VIDEO_SCALE_PACK(1200, 800); }


char *overlay_editor_trace_candidate(unsigned i)
{
   assert(i == 1 && raster);
   return match_shape ? strdup("@shape/circle") : NULL;
}
bool overlay_editor_apply_trace(unsigned i, const char *candidate)
{
   assert(i == 1 && raster && !strcmp(candidate, "@shape/circle"));
   raster = false;
   return true;
}
bool overlay_editor_rotate(unsigned i) { return false; }
bool overlay_editor_background(unsigned i) { return false; }
bool overlay_editor_preview(const char *name, struct texture_image *img) { return false; }
char *frontend_clipboard_get_file(void) { return NULL; }
bool frontend_clipboard_get_image(struct clipboard_image *img)
{
   if (!clipboard_ready)
      return false;
   img->width = img->height = 1;
   img->pixels = (uint32_t*)calloc(1, sizeof(uint32_t));
   return true;
}
enum image_type_enum image_texture_get_type(const char *path) { return IMAGE_TYPE_PNG; }
bool image_texture_load_request(struct texture_image *img, const char *path,
      const image_texture_request_t *request, bool (*stop)(void*), void *data)
{
   assert(!strcmp(path, "a.png") || !strcmp(path, "b.png"));
   img->width = img->height = 1;
   img->pixels = (uint32_t*)calloc(1, sizeof(uint32_t));
   return true;
}
bool image_texture_load_buffer_request(struct texture_image *img,
      enum image_type_enum type, const void *buf, size_t len,
      const image_texture_request_t *request, bool (*stop)(void*), void *data)
{
   return false;
}
bool overlay_editor_import(struct texture_image *images, unsigned count,
      float x, float y, unsigned w, unsigned h, bool replace, unsigned *index)
{
   assert(w == 600 && h == 367 && fabsf(y - 0.5f) < 0.002f);
   assert(fabsf(x - (replace ? 0.5f : 0.25f)) < 0.002f);
   if (clipboard_ready)
      assert(images[0].pixels[0] == 0xff000000);
   imported += count;
   replaced = replace;
   if (!replace)
   {
      *index = control_count;
      control_count += count;
   }
   return true;
}

static void check_image_input(unsigned dims)
{
   unsigned selected = 0;
   struct menu_file_drop drop = {0};
   display.framebuf_dims = dims;
   menu_overlay_canvas_open(&selected);
#ifdef RETRO_ATOMIC_HAS_PTR
   drop.data = "a.png\0b.png";
   drop.count = 1;
   drop.x = 600;
   drop.y = 432;
   overlay_canvas_drop(&menu, &drop);
   assert(replaced && !selected && control_count == 1);
   drop.x = 300;
   drop.count = 2;
   overlay_canvas_drop(&menu, &drop);
   assert(!replaced && selected == 1 && control_count == 3);
   assert(overlay_canvas.bank->marked_count == 2 && imported == 3);
#endif
   clipboard_ready = true;
   menu.overlay_clip_keys = 2;
   point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
   assert(selected == control_count - 1 && !replaced && imported);
   clipboard_ready = false;
   overlay_canvas_close();
   overlay_canvas_retire();
   control_count = 1;
}
#endif

/* Check a solid run and both sides of the A cutout at an odd size. */
static void check_button_coverage(void)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      struct texture_image image = {0};
      const uint32_t *row;
      image.supports_rgba = (bool)i;
      if (!input_overlay_v2_render_art_sized(&image,
               "button_a/ff2080a0/80f030b3/4", 113, 79))
         abort();
      row = image.pixels + 39 * 113;
      assert(!row[0] && !row[112]);
      assert(row[3] == (i ? 0xb330f080u : 0xb380f030u));
      assert(row[10] == (i ? 0xa08020ffu : 0xa0ff2080u));
      assert(row[43] == (i ? 0xa2743cedu : 0xa2ed3c74u));
      assert(row[51] == (i ? 0xa85a80c3u : 0xa8c3805au));
      free(image.pixels);
   }
}

static void check_fixed_rim(void)
{
   const struct canvas_frame *frame;
   const struct canvas_preview *rim;
   unsigned selected = 0;
   control_count = 1;
   edited_art[0] = "@shape/circle/1670d6ff/144681ff/4/s1";
   assert(menu_overlay_canvas_open(&selected));
   overlay_canvas_prepare(true);
   overlay_canvas.context.open = true;
   overlay_canvas.context.tool_count = 1;
   overlay_canvas.context.tools[0] = MSG_OVERLAY_EDIT_DEPTH;
   overlay_canvas.context.travel = 50;
   overlay_canvas.context.depth = 20;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->rim.software && frame->cap.software);
   assert(fabsf(frame->controls[0].scale - 0.9f) < 0.001f);
   assert(!frame->rim.tint && frame->cap.tint == 0xe6e6e6);
   rim = frame->rim.preview;
   overlay_canvas.context.travel = 100;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(!frame->rim.tint && frame->cap.tint == 0xcccccc);
   assert(frame->rim.preview == rim && fabsf(frame->controls[0].scale - 0.8f) < 0.001f);
   overlay_canvas.context.travel = 0;
   overlay_canvas.bank->refresh = true;
   overlay_canvas_publish();
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(!frame->rim.preview && !frame->cap.preview && !frame->cap.tint);
   overlay_canvas_free();
   edited_art[0] = NULL;
}

static void check_resize_upload(void)
{
   struct canvas_bank *bank;
   struct canvas_sprite *sprite;
   struct canvas_view view = {0};
   const struct canvas_frame *frame;
   unsigned selected = 0, i;
   view.w = 600;
   view.h = 320;
   control_count = 1;
   simulate_upload = true;
   assert(menu_overlay_canvas_open(&selected));
   bank = overlay_canvas.bank;
   overlay_canvas_prepare(false);
   sprite = bank->sprites;
   sprite->surface->handle = 1; /* original circle */
   sprite->surface->inflight = 0;
   sprite->restyled = true;
   overlay_canvas_resize_preview(&view, false);
   sprite->preview->surface->handle = 2; /* edited diamond */
   sprite->preview->surface->inflight = 0;
   overlay_canvas_publish();
   /* Two resizes before upload completion must both show the diamond. */
   for (i = 0; i < 2; i++)
   {
      view.w *= 2;
      overlay_canvas_resize_preview(&view, false);
      assert(sprite->preview->surface->inflight);
      overlay_canvas_publish();
      frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
      assert(frame->controls[0].texture == 2 && bank->refresh);
   }
   sprite->preview->surface->handle = 3;
   sprite->preview->surface->inflight = 0;
   overlay_canvas_publish();
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[0].texture == 3 && !sprite->last_ready);
   overlay_canvas_free();
   simulate_upload = false;
}

static void check_artwork_index(void)
{
   char refs[64][48];
   unsigned i;
   struct canvas_bank *bank = (struct canvas_bank*)calloc(1, sizeof(*bank));
   assert(bank && !overlay_canvas.bank);
   bank->refs = 1;
   bank->count = ARRAY_SIZE(refs);
   bank->sprites = (struct canvas_sprite*)calloc(bank->count, sizeof(*bank->sprites));
   assert(bank->sprites);
   overlay_canvas.bank = bank;
   for (i = 0; i < bank->count; i++)
   {
      snprintf(refs[i], sizeof(refs[i]), "@shape/circle/%06xff/ffffffff/4", i * 19);
      edited_art[i] = refs[i];
   }
   /* A copy can still lend the original artwork after the first row
    * changes during incremental preparation. */
   edited_art[1] = edited_art[63] = refs[0];
   art_reads = 0;
   overlay_canvas_prepare(true);
   overlay_canvas_prepare(true);
   assert(bank->sprites[1].owner == 0);
   bank->sprites[0].restyled = true;
   edited_art[0] = refs[4];
   while (bank->prepared < bank->count)
      overlay_canvas_prepare(true);
   for (i = 2; i < 63; i++)
      assert(bank->sprites[i].owner == i);
   assert(bank->sprites[63].owner == 0);
   assert(art_reads < 4 * bank->count);
   printf("Artwork lookups for 64 controls: %u\n", art_reads);
   memset(edited_art, 0, sizeof(edited_art));
   overlay_canvas.bank = NULL;
   overlay_canvas_release(bank);
}

static void check_shared_previews(void)
{
   struct canvas_bank *bank;
   struct canvas_view view = {0};
   struct canvas_preview *ring;
   unsigned selected = 0;
   view.w = 600;
   view.h = 320;
   control_count = 4;
   large_radius[0] = large_radius[1] = large_radius[3] = 0.1f;
   if (!menu_overlay_canvas_open(&selected))
      abort();
   bank = overlay_canvas.bank;
   while (bank->prepared < bank->count)
      overlay_canvas_prepare(true);
   while (bank->next_preview < bank->count)
      overlay_canvas_resize_preview(&view, true);
   ring = bank->sprites[0].preview;
   assert(ring && ring->image.pixels && ring == bank->sprites[3].preview);
   assert(ring != bank->sprites[1].preview);
   overlay_canvas_publish();

   /* Resize just the copy, then return it to the original dimensions. */
   large_radius[3] = 0.2f;
   bank->planned = false;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[3].preview != ring && bank->sprites[0].preview == ring);
   assert(bank->sprites[3].preview->width > ring->width);
   overlay_canvas_publish();
   large_radius[3] = 0.1f;
   bank->planned = false;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[3].preview == ring);
   overlay_canvas_publish();
   /* The first button can also borrow from a later copy when it
    * returns to the same size, even with unrelated artwork between. */
   large_radius[0] = 0.2f;
   bank->planned = false;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[0].preview != ring && bank->sprites[3].preview == ring);
   overlay_canvas_publish();
   large_radius[0] = 0.1f;
   bank->planned = false;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[0].preview == ring && bank->sprites[3].preview == ring);
   overlay_canvas_publish();
   /* Both rings now match the original 128x128 image. The D-pad
    * still needs its preview since its native height is 158. */
   view.h = 400;
   do
      overlay_canvas_resize_preview(&view, true);
   while (bank->next_preview < bank->count);
   assert(!bank->sprites[0].preview && !bank->sprites[3].preview);
   assert(bank->sprites[1].preview && bank->sprites[1].preview->height == 128);
   overlay_canvas_publish();
   {
      const struct canvas_frame *frame = (const struct canvas_frame*)
            retro_triple_buffer_front(&canvas_exchange);
      assert(frame->controls[0].software == &bank->sprites[0].raster);
      assert(frame->controls[3].software == frame->controls[0].software);
   }
   /* Identical edits can share a new preview even at native size. */
   edited_art[0] = edited_art[3] = "@shape/circle/112233ff/aabbccff/4";
   bank->sprites[0].restyled = bank->sprites[3].restyled = true;
   bank->next_preview = 0;
   while (bank->next_preview < bank->count)
      overlay_canvas_resize_preview(&view, true);
   ring = bank->sprites[0].preview;
   assert(ring && ring->image.pixels && bank->sprites[3].preview == ring);
   overlay_canvas_publish();
   /* Replace only the original. Its sibling and published frames retain
    * the old preview. A later matching edit may share the replacement. */
   edited_art[0] = "@shape/circle/ff0000ff/aabbccff/4";
   overlay_canvas_invalidate_preview(&bank->sprites[0]);
   bank->next_preview = 0;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[0].preview != ring && bank->sprites[3].preview == ring);
   overlay_canvas_publish();
   /* The surviving sibling can still lend its preview after the first
    * button changes. It need not precede the new borrower on the page. */
   edited_art[1] = edited_art[3];
   bank->sprites[1].restyled = true;
   overlay_canvas_invalidate_preview(&bank->sprites[1]);
   bank->next_preview = 1;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[1].preview == ring);
   overlay_canvas_publish();
   edited_art[3] = edited_art[0];
   overlay_canvas_invalidate_preview(&bank->sprites[3]);
   bank->next_preview = 3;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[0].preview == bank->sprites[3].preview);
   large_radius[3] = 0.2f;
   bank->planned = false;
   overlay_canvas_resize_preview(&view, true);
   assert(bank->sprites[0].preview != bank->sprites[3].preview);
   overlay_canvas_publish();
   assert(bank->sprites[1].preview == ring);
   edited_art[0] = edited_art[1] = edited_art[3] = NULL;
   large_radius[3] = 0.1f;
   overlay_canvas_free();
   control_count = 1;
}

static void check_primitive_coverage(void)
{
   struct texture_image image = {0};
   if (!input_overlay_v2_render_art_sized(&image,
            "rounded-rect/ff2080a0/80f030b3/4", 17, 13))
      abort();
   assert(!image.pixels[0] && image.pixels[1] == 0x2d80f030u);
   assert(image.pixels[18] == 0xaabb8d55u && image.pixels[19] == 0xa0ff2080u);
   free(image.pixels);

   /* The outer samples lie exactly on the inclusive border at 8x8. */
   if (!input_overlay_v2_render_art_sized(&image,
            "square/11223300/445566ff/4", 8, 8))
      abort();
   assert(image.pixels[0] == 0xbf445566u && image.pixels[63] == image.pixels[0]);
   assert(!image.pixels[27]);
   free(image.pixels);

   if (!input_overlay_v2_render_art_sized(&image, "ring", 16, 16))
      abort();
   assert(image.pixels[128] == 0x80c0c0c0u && !image.pixels[136]);
   free(image.pixels);
}

int main(void)
{
   menu_ctx_driver_t driver = {0};
   unsigned selected = 0;
   unsigned dims = VIDEO_SCALE_PACK(600, 400);
   const struct canvas_frame *frame;

   stick_settings.bools.qr_code_enable = true;

   struct canvas_view portrait;
   overlay_canvas_view(dims, 0.5f, &portrait);
   assert(portrait.w == 184 && portrait.h == 367 && portrait.x == 208);

   check_clipped_overlap();
   driver.set_texture = set_texture;
   menu.driver_ctx = &driver;
   menu.input_state.pointer.type = MENU_POINTER_MOUSE;
#ifdef HAVE_RPNG
   check_image_input(dims);
#endif
   /* Non-interactive artwork precedes both shared input areas. */
   lab_fixture = true;
   control_count = 5;
   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   assert(menu_overlay_canvas_open(&selected));
   point(&menu, dims, 300, 15, false, MENU_ACTION_NOOP);
   point(&menu, dims, 300, 15, true, MENU_ACTION_NOOP);
   point(&menu, dims, 300, 15, false, MENU_ACTION_NOOP);
   overlay_canvas.second_down = true;
   overlay_canvas.second_pos = VIDEO_POS_PACK(510, 216);
   point(&menu, dims, 210, 180, true, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[0].tint && frame->controls[1].tint && frame->controls[2].tint);
   overlay_canvas.second_down = false;
   point(&menu, dims, 150, 180, true, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[0].tint && !frame->controls[1].tint && !frame->controls[2].tint);
   point(&menu, dims, 150, 180, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(!frame->controls[0].tint);
   menu.legend_held[0] = 5;
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[0].tint && !frame->controls[1].tint && frame->controls[2].tint);
   menu.legend_held[0] = 0;
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(!frame->controls[0].tint && !frame->controls[2].tint);
   assert(menu_overlay_canvas_visible());
   overlay_canvas_close();
   assert(!menu_overlay_canvas_visible());

   /* Standalone trials must not expose the editor or Save. */
   menu.overlay_canvas_action = MSG_OZONE_LAYOUT_TRY;
   test_page = 0;
   assert(menu_overlay_canvas_open(&selected));
   assert(overlay_canvas.trial && overlay_canvas.lab && !menu.overlay_canvas_action);
#ifdef HAVE_RPNG
   {
      struct menu_file_drop drop = {0};
      unsigned before = imported;
      drop.data = "a.png";
      drop.count = 1;
      overlay_canvas_drop(&menu, &drop);
      assert(imported == before && overlay_canvas.trial);
   }
#endif
   point(&menu, dims, 150, 180, false, MENU_ACTION_NOOP);
   point(&menu, dims, 150, 180, true, MENU_ACTION_OK);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->trial && frame->controls[0].tint && !begins);
   menu.legend_held[0] = 2;
   point(&menu, dims, 150, 180, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(!frame->controls[0].tint && frame->controls[1].tint);
   menu.legend_held[0] = 0;
   {
      unsigned tall = VIDEO_SCALE_PACK(400, 600);
      rotation_fixture = true;
      stick_settings.bools.input_overlay_auto_rotate = true;
      point(&menu, tall, 150, 180, false, MENU_ACTION_NOOP);
      assert(test_page == 1 && overlay_canvas.trial);
      point(&menu, tall, 150, 180, false, MENU_ACTION_NOOP);
      point(&menu, tall, 240, 15, true, MENU_ACTION_NOOP);
      assert(test_page == 0 && overlay_canvas.trial);
      point(&menu, tall, 240, 15, false, MENU_ACTION_NOOP);
      assert(test_page == 0); /* Manual selection survives the next frame. */
      point(&menu, dims, 240, 15, false, MENU_ACTION_NOOP);
      point(&menu, tall, 240, 15, false, MENU_ACTION_NOOP);
      assert(test_page == 1);
      point(&menu, dims, 240, 15, false, MENU_ACTION_NOOP);
      assert(test_page == 0);
      rotation_fixture = false;
      stick_settings.bools.input_overlay_auto_rotate = false;
      point(&menu, tall, 240, 15, false, MENU_ACTION_NOOP);
      assert(test_page == 0);
      point(&menu, dims, 240, 15, false, MENU_ACTION_NOOP);
   }
   point(&menu, dims, 540, 15, true, MENU_ACTION_NOOP);
   point(&menu, dims, 540, 15, true, MENU_ACTION_NOOP);
   assert(test_page == 1 && overlay_canvas.trial);
   point(&menu, dims, 540, 15, false, MENU_ACTION_NOOP);
   point(&menu, dims, 420, 15, true, MENU_ACTION_NOOP);
   assert(test_page == 0 && overlay_canvas.trial && !overlay_canvas.renaming);
   point(&menu, dims, 420, 15, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.selection && !overlay_canvas.trial && !suspended);
   lab_fixture = false;

   /* Trial sticks use both touches, survive an unrelated press, then
    * follow the physical axes after the touches lift. */
   stick_fixture = marquee_fixture = true;
   control_count = 2;
   assert(menu_overlay_canvas_open(&selected));
   overlay_canvas.game_available = true;
   overlay_canvas.light = false;
   point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
   assert(overlay_canvas.light && !overlay_canvas.game);
   point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->game && !frame->light);
   point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
   assert(!overlay_canvas.game && !overlay_canvas.light);
   overlay_canvas.game_available = false;
   point(&menu, dims, 300, 15, true, MENU_ACTION_NOOP);
   assert(overlay_canvas_twin_active() && !overlay_canvas.trial);
   menu.overlay_stick_axes[0][1] = 24576;
   menu.overlay_stick_axes[1][1] = -24576;
   point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->context.stick_dy > 0 && frame->twin.stick_dy < 0);
   memset(menu.overlay_stick_axes, 0, sizeof(menu.overlay_stick_axes));
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!overlay_canvas.lab && !overlay_canvas_twin_active() && !begins);
   menu.overlay_canvas_action = MSG_OZONE_LAYOUT_TRY;
   assert(menu_overlay_canvas_open(&selected));
   point(&menu, dims, 520, 200, true, MENU_ACTION_NOOP);
   point(&menu, dims, 520, 200, false, MENU_ACTION_NOOP);
   assert(overlay_canvas_twin_active());
   overlay_canvas.second_down = true;
   overlay_canvas.second_pos = VIDEO_POS_PACK(282, 216);
   point(&menu, dims, 120, 216, true, MENU_ACTION_NOOP);
   overlay_canvas.second_pos = VIDEO_POS_PACK(262, 216);
   point(&menu, dims, 140, 216, true, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->context.stick_dx > 0 && frame->twin.stick_dx < 0);
   overlay_canvas.second_down = false;
   point(&menu, dims, 140, 216, false, MENU_ACTION_NOOP);
   menu.overlay_stick_axes[0][1] = 24576;
   menu.overlay_stick_axes[1][1] = -24576;
   point(&menu, dims, 140, 216, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->context.stick_dy > 0 && frame->twin.stick_dy < 0);
   memset(menu.overlay_stick_axes, 0, sizeof(menu.overlay_stick_axes));
   point(&menu, dims, 60, 15, true, MENU_ACTION_NOOP);
   assert(!overlay_canvas.selection && !suspended && !begins);
   stick_fixture = marquee_fixture = false;
   control_count = 1;
   menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   menu_overlay_canvas_open(&selected);
   assert(suspended);
   point(&menu, dims, 300, 215, false, MENU_ACTION_NOOP);
   assert(overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   assert(draws > 100); /* Real raster spans plus handles and hitbox. */

   /* Test a live press, slide outside, release and resume editing. */
   point(&menu, dims, 300, 15, true, MENU_ACTION_NOOP);
   point(&menu, dims, 300, 15, false, MENU_ACTION_NOOP);
   assert(overlay_canvas.lab);
   point(&menu, dims, 300, 215, true, MENU_ACTION_NOOP);
   point(&menu, dims, 300, 215, true, MENU_ACTION_LEFT);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->lab && frame->selected == frame->count);
   assert(frame->controls[0].tint && frame->controls[0].scale > 1.0f);
   point(&menu, dims, 550, 215, true, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(!frame->controls[0].tint);
   point(&menu, dims, 550, 215, false, MENU_ACTION_NOOP);
   point(&menu, dims, 300, 15, true, MENU_ACTION_NOOP);
   point(&menu, dims, 300, 15, false, MENU_ACTION_NOOP);
   assert(!overlay_canvas.lab && !begins && selected == 0);

   point(&menu, dims, 300, 215, true, MENU_ACTION_NOOP);
   point(&menu, dims, 360, 235, true, MENU_ACTION_NOOP);
   point(&menu, dims, 360, 235, false, MENU_ACTION_NOOP);
   assert(fabs(center_x - 0.6) < 0.002 && begins == 1 && ends == 1);

   menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   point(&menu, dims, 420, 272, true, MENU_ACTION_NOOP);
   point(&menu, dims, 450, 280, true, MENU_ACTION_NOOP);
   point(&menu, dims, 450, 280, false, MENU_ACTION_NOOP);
   assert(radius > 0.14f && begins == 2 && ends == 2);

   point(&menu, dims, 360, 235, false, MENU_ACTION_LEFT);
   assert(fabs(center_x - 0.59) < 0.002);
   point(&menu, dims, 360, 235, false, MENU_ACTION_START);
   point(&menu, dims, 360, 235, false, MENU_ACTION_NOOP);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->controls[0].scale > 1.0f && frame->controls[0].opacity < 1.0f);
   assert(!strcmp(frame->test_binding, "a"));
   assert(frame->hitbox[2] == 0.1f);

   point(&menu, dims, 0, 0, false, MENU_ACTION_INFO);
   frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
   assert(frame->light);
   point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
   assert(!suspended && !overlay_canvas.selection);
   assert(!overlay_canvas_try_draw(NULL, dims, paint, label, NULL));
   overlay_canvas_free();
   {
      unsigned widths[3], heights[3], i, pass, tick;
      dims = VIDEO_SCALE_PACK(3840,2160);
      selected = 0;
      control_count = 3;
      menu_overlay_canvas_open(&selected);
      for (pass = 0; pass < 3; pass++)
      {
         for (tick = 0; tick < 9; tick++)
            point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
         /* Warm each frame slot before measuring selection-only changes. */
         for (tick = 0; tick < 6; tick++)
         {
            overlay_canvas.bank->refresh = true;
            overlay_canvas_publish();
            retro_triple_buffer_front(&canvas_exchange);
         }
         bounds_reads = 0;
         for (i = 0; i < 3; i++)
         {
            point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
            frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
            assert(frame->selected == i);
            assert(frame->hitbox[2] == 0.1f + i * 0.001f);
            assert(frame->controls[i].software);
            widths[i] = frame->controls[i].software->width;
            heights[i] = frame->controls[i].software->height;
            assert(widths[i] >= 600 && heights[i] >= 500);
            point(&menu, dims, 0, 0, false, MENU_ACTION_OK);
         }
         assert(bounds_reads == 0);
         frame = (const struct canvas_frame*)retro_triple_buffer_front(&canvas_exchange);
         for (i = 0; i < 3; i++)
         {
            assert(frame->controls[i].software);
            assert(frame->controls[i].software->width == widths[i]);
            assert(frame->controls[i].software->height == heights[i]);
         }
         if (!pass)
         {
            assert(overlay_editor_resize(1, 0.14f, 0.14f));
            overlay_canvas.bank->planned = false;
            overlay_canvas.bank->geometry_revision++;
         }
         else
            assert(widths[1] > widths[0]);
      }
      selected = 2;
      menu.legend_keys = 1u << RETRO_DEVICE_ID_JOYPAD_Y;
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCAN);
      assert(control_count == 2 && selected == 1 && overlay_canvas.selection);
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCAN);
      assert(control_count == 2);
      menu.legend_keys = 0;
      point(&menu, dims, 0, 0, false, MENU_ACTION_NOOP);
      menu.legend_keys = 1u << RETRO_DEVICE_ID_JOYPAD_Y;
      point(&menu, dims, 0, 0, false, MENU_ACTION_SCAN);
      assert(control_count == 1 && selected == 0);
      dims = VIDEO_SCALE_PACK(600,400);
      menu.legend_keys = 0;
      point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
      menu.overlay_clip_keys = 2;
      point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
      assert(control_count == 1 && selected == 0 && !pastes);
      menu.overlay_clip_keys = 1;
      point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
      point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
      assert(copies == 1);
      menu.overlay_clip_keys = 2;
      point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
      point(&menu, dims, 150, 216, false, MENU_ACTION_NOOP);
      assert(pastes == 1 && selected == 1 && control_count == 2);
      assert(fabs(center_x - 0.25f) < 0.002 && fabs(center_y - 0.5f) < 0.002);
      point(&menu, dims, 0, 0, false, MENU_ACTION_CANCEL);
      overlay_canvas_free();
   }
   check_artwork_index();
   check_shared_previews();
   check_fixed_rim();
   check_resize_upload();
   check_primitive_coverage();
   check_button_coverage();
   check_editor_button_styles();
   check_binding_glyphs();
   check_binding_review_pages();
   check_marquee_move(false);
   check_marquee_move(true);
   check_marquee_delete(false);
   check_marquee_delete(true);
   check_panel_size();
   check_context_menu(VIDEO_SCALE_PACK(800, 360));
   check_context_menu(VIDEO_SCALE_PACK(360, 800));
   check_color_conversion();
   check_tools(VIDEO_SCALE_PACK(800, 360), false);
   check_tools(VIDEO_SCALE_PACK(360, 800), true);
   check_saved_groups(VIDEO_SCALE_PACK(800, 360));
   check_saved_groups(VIDEO_SCALE_PACK(360, 800));
   check_page_cards(VIDEO_SCALE_PACK(800, 360));
   check_page_cards(VIDEO_SCALE_PACK(360, 800));
   check_pages(VIDEO_SCALE_PACK(800, 360));
   check_pages(VIDEO_SCALE_PACK(360, 800));
   puts("PASS overlay canvas input, preview, animation and teardown");
   return 0;
}
