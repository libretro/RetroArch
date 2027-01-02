#ifndef INPUT_OVERLAY_EDITOR_H
#define INPUT_OVERLAY_EDITOR_H
#include <stddef.h>
#include <boolean.h>

enum overlay_editor_property
{
   OVERLAY_EDIT_X, OVERLAY_EDIT_Y, OVERLAY_EDIT_WIDTH, OVERLAY_EDIT_HEIGHT,
   OVERLAY_EDIT_SHAPE, OVERLAY_EDIT_DISPLAY, OVERLAY_EDIT_FILL, OVERLAY_EDIT_STROKE,
   OVERLAY_EDIT_STROKE_WIDTH, OVERLAY_EDIT_BINDING, OVERLAY_EDIT_ANIM_TRIGGER,
   OVERLAY_EDIT_ANIM_MS, OVERLAY_EDIT_ANIM_SCALE, OVERLAY_EDIT_ANIM_OPACITY,
   OVERLAY_EDIT_HIT_WIDTH, OVERLAY_EDIT_HIT_HEIGHT,
   OVERLAY_EDIT_LED, OVERLAY_EDIT_LED_COLOR, OVERLAY_EDIT_LED_OPACITY, OVERLAY_EDIT_OPACITY,
   OVERLAY_EDIT_DEPTH, OVERLAY_EDIT_SLIDE, OVERLAY_EDIT_DETENT, OVERLAY_EDIT_DIGITAL_THRESHOLD,
   OVERLAY_EDIT_RADIUS, OVERLAY_EDIT_GRADIENT, OVERLAY_EDIT_PULSE,
   OVERLAY_EDIT_EFFECT_SPEED, OVERLAY_EDIT_GRADIENT_STRENGTH, OVERLAY_EDIT_FINISH,
   OVERLAY_EDIT_GLOSS, OVERLAY_EDIT_ILLUMINATION,
   OVERLAY_EDIT_ANALOG_OUTPUT, OVERLAY_EDIT_TURN_LIMIT, OVERLAY_EDIT_HOLD_POSITION,
   OVERLAY_EDIT_DETENTS, OVERLAY_EDIT_TRACK_WIDTH, OVERLAY_EDIT_TRACK_LIGHT,
   OVERLAY_EDIT_STICK_DEADZONE, OVERLAY_EDIT_STICK_SENSITIVITY,
   OVERLAY_EDIT_STICK_TRAVEL, OVERLAY_EDIT_STICK_FLOATING, OVERLAY_EDIT_STICK_GATE,
   OVERLAY_EDIT_STICK_SPRING, OVERLAY_EDIT_STICK_DAMPING,
   OVERLAY_EDIT_STICK_REACTIVE, OVERLAY_EDIT_STICK_HAPTICS,
   OVERLAY_EDIT_GRIP_BUTTON
};
struct overlay_stick_settings;
bool overlay_editor_stick_right(unsigned index);
void overlay_editor_stick(unsigned index, struct overlay_stick_settings *settings, float *saturation);
#define OVERLAY_EDITOR_SHAPES "circle", "square", "rounded-rect", "paddle-left", \
   "paddle-right", "diamond", "hexagon", "octagon", "capsule", "knob", "fader-h", "fader-v", \
   "stick-rings", "stick-dome", "stick-cup", \
   "stick-grip", "stick-rim", "stick-notched", \
   "pad-classic", "pad-split", "pad-disc", \
   "pad-fight", "pad-square", "pad-sectors", \
   "stick-ball", "stick-socket", "pad-soft", "pad-gloss"
#define OVERLAY_EDITOR_PALETTE 0x282828ffu, 0xc0c0c0ffu, 0xffffffffu, 0x000000ffu, \
   0x00000000u, 0xe75d65ffu, 0x559de0ffu, 0x72bc84ffu, 0xe8c05affu
struct overlay_v2_style;
/* Optional modified[count] reports changes for selected indices only.
 * Read it only after success. No storage is retained by the editor. */
bool overlay_editor_store_style(unsigned index, unsigned slot);
bool overlay_editor_load_style(unsigned slot, struct overlay_v2_style *style);
bool overlay_editor_paste_style(unsigned index, const bool *marked, unsigned count,
      const struct overlay_v2_style *source, bool *applied, bool *modified);
bool overlay_editor_selection_style(unsigned index, const bool *marked, unsigned count,
      enum overlay_editor_property prop, uint32_t picked, int delta, bool *modified);
bool overlay_editor_choose_color(unsigned index, enum overlay_editor_property prop, uint32_t color);
bool overlay_editor_choose_shape(unsigned index, const char *name);
#ifdef HAVE_NETWORKGAMEPAD
void overlay_editor_remote(bool remote, const char *automatic);
#endif
bool overlay_editor_open(void);
bool overlay_editor_target(const char *path, bool draft);
bool overlay_editor_draft(void);
bool overlay_editor_path_equal(const char *a, const char *b);
bool overlay_editor_manage(const char *path, const char *new_name);
bool overlay_editor_use(const char *path, bool remote);
bool overlay_editor_busy(void);
bool overlay_editor_loading(void);
const char *overlay_editor_source(void);
void overlay_editor_close(void);
unsigned overlay_editor_count(void);
unsigned overlay_editor_group_parent(unsigned index);
const char *overlay_editor_control_label(unsigned index);
const char *overlay_editor_name(unsigned index);
void overlay_editor_page(int delta);
unsigned overlay_editor_page_count(void);
unsigned overlay_editor_page_index(void);
const char *overlay_editor_page_label(unsigned page);
bool overlay_editor_select_page(unsigned page);
bool overlay_editor_new_page(bool portrait);
bool overlay_editor_duplicate_page(void);
unsigned overlay_editor_rotation_partner(void);
bool overlay_editor_rotation_candidate(unsigned page);
bool overlay_editor_has_rotation_override(void);
bool overlay_editor_pair_rotation(unsigned page);
bool overlay_editor_clear_rotation(void);
bool overlay_editor_duplicate_pair(void);
bool overlay_editor_fit_page(void);
bool overlay_editor_page_linked(void);
bool overlay_editor_rename_page(const char *name);
bool overlay_editor_can_link(unsigned index);
/* Returns page count when no destination is available. */
unsigned overlay_editor_page_target(unsigned index);
bool overlay_editor_link_page(unsigned index, unsigned page);
bool overlay_editor_unlink_page(unsigned index);
bool overlay_editor_remove_page(void);
float overlay_editor_aspect(void);
const char *overlay_editor_page_name(void);
void input_overlay_editor_suspend(bool suspend);
const char *overlay_editor_art(unsigned index);
bool overlay_editor_image_path(unsigned index, char *path, size_t size);
const char *overlay_editor_value(unsigned index, enum overlay_editor_property prop,
      char *buf, size_t size);
bool overlay_editor_can_adjust(unsigned index, enum overlay_editor_property prop);
bool overlay_editor_adjust(unsigned index, enum overlay_editor_property prop, int delta);
/* A saturated step leaves the preview and undo history intact. */
bool overlay_editor_adjust_effect(unsigned index, const bool *marked, unsigned count,
      enum overlay_editor_property prop, int delta, bool *at_limit, bool *modified);
bool overlay_editor_adjust_step(unsigned index, enum overlay_editor_property prop,
      int delta, bool *at_limit);
bool overlay_editor_bounds(unsigned index, bool visual, float *cx, float *cy,
      float *half_w, float *half_h);
bool overlay_editor_is_toggle(unsigned index);
float overlay_editor_switch_offset(unsigned index);
bool overlay_editor_match_touch(unsigned index);
struct overlay_lab_binding
{
   /* Visual-only descriptors follow the buttons emitted by an area. */
   unsigned mask;
   unsigned directions[4];
   float bounds[4], low, high;
   unsigned method;
   bool area;
};
unsigned overlay_editor_lab_mask(const char *desc);
void overlay_editor_lab_binding(unsigned index, struct overlay_lab_binding *binding);
bool overlay_editor_lab_binding_box(unsigned index, const char *binding,
      float box[4], bool *radial);
bool overlay_editor_lab_box(unsigned index, float box[4], bool *radial);
bool overlay_editor_hitbox(unsigned index, float *cx, float *cy, float *half_w, float *half_h);
unsigned overlay_editor_detents(unsigned index);
bool overlay_editor_track_light(unsigned index);
bool overlay_editor_holds_position(unsigned index);
void overlay_editor_pedal_offset(unsigned index, float *dx, float *dy);
void overlay_editor_feel(unsigned index, unsigned *depth, unsigned *threshold,
      unsigned *digital);
void overlay_editor_animation(unsigned index, unsigned *trigger, unsigned *ms, float *scale, float *opacity);
bool overlay_editor_save_copy(void);
bool overlay_editor_save_as(const char *name);
struct string_list *overlay_editor_layouts(void);
#define OVERLAY_EDITOR_ADJUST_STEP 0.005f
enum overlay_arrange_action
{
   OVERLAY_ARRANGE_ROW,
   OVERLAY_ARRANGE_COLUMN,
   OVERLAY_ARRANGE_SPACE_X,
   OVERLAY_ARRANGE_SPACE_Y,
   OVERLAY_ARRANGE_LEFT,
   OVERLAY_ARRANGE_CENTER_X,
   OVERLAY_ARRANGE_RIGHT,
   OVERLAY_ARRANGE_TOP,
   OVERLAY_ARRANGE_CENTER_Y,
   OVERLAY_ARRANGE_BOTTOM,
   OVERLAY_ARRANGE_GAP_X,
   OVERLAY_ARRANGE_GAP_Y,
   OVERLAY_ARRANGE_GROW,
   OVERLAY_ARRANGE_SHRINK,
   OVERLAY_ARRANGE_GROUP,
   OVERLAY_ARRANGE_UNGROUP,
   OVERLAY_ARRANGE_LOCK,
   OVERLAY_ARRANGE_UNLOCK,
   OVERLAY_ARRANGE_FRONT,
   OVERLAY_ARRANGE_BACK,
   OVERLAY_ARRANGE_TURN_RIGHT,
   OVERLAY_ARRANGE_TURN_LEFT,
   OVERLAY_ARRANGE_MIRROR_X,
   OVERLAY_ARRANGE_MIRROR_Y,
   OVERLAY_ARRANGE_WIDEN,
   OVERLAY_ARRANGE_NARROW,
   OVERLAY_ARRANGE_TALLER,
   OVERLAY_ARRANGE_SHORTER
};
struct overlay_arrange_preview
{
   float dx, dy;
   bool included;
};
bool overlay_editor_arrange_preview(unsigned index, const bool *marked, unsigned count,
      enum overlay_arrange_action action, struct overlay_arrange_preview *preview);
bool overlay_editor_arrange(unsigned index, const bool *marked, unsigned count,
      enum overlay_arrange_action action, unsigned *first, unsigned *total);
/* Resize from the selection's top left during a canvas gesture. */
bool overlay_editor_scale_selection(unsigned index, const bool *marked,
      unsigned count, float factor);
bool overlay_editor_space_selection(unsigned index, const bool *marked,
      unsigned count, bool horizontal, float factor);
bool overlay_editor_move_layer(unsigned index, unsigned target, unsigned *selected);
/* One-based controller style, or zero to inherit global settings. */
unsigned overlay_editor_layout_style(void);
bool overlay_editor_set_layout_style(unsigned style);
/* Zero inherits the layout style, including its global fallback. */
unsigned overlay_editor_page_style(void);
bool overlay_editor_set_page_style(unsigned style);
/* Zero inherits the page style. */
unsigned overlay_editor_control_style(unsigned index);
bool overlay_editor_set_control_style(unsigned index, unsigned style);
bool overlay_editor_rename_layer(unsigned index, const char *name);
bool overlay_editor_hidden(unsigned index);
bool overlay_editor_toggle_layer(unsigned index, bool visibility);
bool overlay_editor_set_layers(const bool *marked, unsigned count, bool visibility, bool on);
const char *overlay_editor_layer_group_name(unsigned index);
bool overlay_editor_name_layer_group(unsigned index, const char *name);
bool overlay_editor_locked(unsigned index);
bool overlay_editor_grouped(unsigned index);
unsigned overlay_editor_binding_count(void);
const char *overlay_editor_binding_label(unsigned option);
bool overlay_editor_can_bind(unsigned index);
bool overlay_editor_bind(unsigned index, unsigned option);
bool overlay_editor_bind_named(unsigned index, const char *binding);
struct overlay_binding_edit
{
   unsigned index;
   char binding[96];
};
bool overlay_editor_bind_batch(const struct overlay_binding_edit *edits, unsigned count);
bool overlay_editor_move_selection(const bool *selected, unsigned count, float dx, float dy);
bool overlay_editor_place(unsigned index, float cx, float cy);
bool overlay_editor_resize(unsigned index, float half_w, float half_h);
void overlay_editor_begin_gesture(void);
void overlay_editor_end_gesture(void);
bool overlay_editor_undo(void);
bool overlay_editor_can_undo(void);
bool overlay_editor_can_discard(void);
bool overlay_editor_can_redo(void);
bool overlay_editor_redo(void);
bool overlay_editor_discard(void);
#define OVERLAY_EDITOR_GROUP_SLOTS 9
struct overlay_group_preview
{
   char name[64];
   unsigned count;
   float bounds[32][4];
   char art[32][96];
};
bool overlay_editor_group_preview(unsigned slot, struct overlay_group_preview *preview);
bool overlay_editor_rename_group(unsigned slot, const char *name);
bool overlay_editor_group_exists(unsigned slot);
bool overlay_editor_transfer_group(unsigned src, unsigned dst, bool duplicate);
bool overlay_editor_delete_group(unsigned slot);
bool overlay_editor_store_group(unsigned slot, unsigned index,
      const bool *marked, unsigned count, bool replace);
bool overlay_editor_insert_group(unsigned slot, float x, float y, unsigned *new_index);
bool overlay_editor_copy_selection(const bool *selected, unsigned count);
bool overlay_editor_copy(unsigned index);
#ifdef HAVE_RQR
struct editor_clip_control;
#define OVERLAY_QR_BINDING_MAX 64
typedef char overlay_qr_binding_t[OVERLAY_QR_BINDING_MAX + sizeof(" + LED 32 -> ") + 63];
enum overlay_qr_error
{
   OVERLAY_QR_OK, OVERLAY_QR_UNSUPPORTED, OVERLAY_QR_RASTER,
   OVERLAY_QR_TOO_MANY, OVERLAY_QR_TOO_LARGE
};
size_t overlay_editor_qr_write_page(char *out, size_t cap, enum overlay_qr_error *error);
const char *overlay_editor_qr_page_name(const struct editor_clip_control *selection);
size_t overlay_editor_qr_write(char *out, size_t cap, unsigned index,
      const bool *marked, enum overlay_qr_error *error);
/* Borrows text during parsing. Release the result with overlay_editor_qr_free. */
struct editor_clip_control *overlay_editor_qr_read(const char *text);
/* Copy only the requested bindings and return the total control count. */
unsigned overlay_editor_qr_page(const struct editor_clip_control *selection,
      unsigned first, overlay_qr_binding_t *rows, unsigned limit);
/* The returned page name belongs to the pending selection. */
const char *overlay_editor_qr_missing_target(const struct editor_clip_control *selection);
void overlay_editor_qr_free(struct editor_clip_control *selection);
bool overlay_editor_qr_insert(struct editor_clip_control *selection,
      float x, float y, unsigned *index);
#endif
#define OVERLAY_REPEAT_MAX 15
struct overlay_repeat_offset { float x, y; };
struct overlay_repeat_sequence
{
   unsigned count;
   const char *buttons[OVERLAY_REPEAT_MAX + 1];
};
#define OVERLAY_SEQUENCE_SLOTS 3
/* Append only. The row number is the persistent .raseq binding ID. */
#define OVERLAY_SEQUENCE_BUTTONS(X) \
   X("a", "A", "button_a") \
   X("b", "B", "button_b") \
   X("x", "X", "button_x") \
   X("y", "Y", "button_y") \
   X("l", "L", "button_l1") \
   X("r", "R", "button_r1") \
   X("l2", "L2", "button_l2") \
   X("r2", "R2", "button_r2") \
   X("l3", "L3", "button_l3") \
   X("r3", "R3", "button_r3") \
   X("select", "SELECT", "button_select") \
   X("start", "START", "button_start") \
   X("up|left", "UL", "label_UL") \
   X("up", "Up", "dpad_up") \
   X("up|right", "UR", "label_UR") \
   X("left", "Left", "dpad_left") \
   X("right", "Right", "dpad_right") \
   X("down|left", "DL", "label_DL") \
   X("down", "Down", "dpad_down") \
   X("down|right", "DR", "label_DR") \
   X("menu_toggle", "Menu", "hotkey_menu") \
   X("pause_toggle", "Pause", "label_PAUSE") \
   X("toggle_fast_forward", "Fast Forward", "hotkey_fast_forward") \
   X("save_state", "Save State", "label_SAVE") \
   X("load_state", "Load State", "label_LOAD") \
   X("osk_toggle", "Keyboard", "label_KB") \
   X("retrok_num1", "1", "label_1") \
   X("retrok_num2", "2", "label_2") \
   X("retrok_num3", "3", "label_3") \
   X("retrok_num4", "4", "label_4") \
   X("retrok_num5", "5", "label_5") \
   X("retrok_num6", "6", "label_6") \
   X("retrok_num7", "7", "label_7") \
   X("retrok_num8", "8", "label_8") \
   X("retrok_num9", "9", "label_9") \
   X("retrok_num0", "0", "label_0") \
   X("retrok_q", "Q", "label_Q") \
   X("retrok_w", "W", "label_W") \
   X("retrok_e", "E", "label_E") \
   X("retrok_r", "R", "label_R") \
   X("retrok_t", "T", "label_T") \
   X("retrok_y", "Y", "label_Y") \
   X("retrok_u", "U", "label_U") \
   X("retrok_i", "I", "label_I") \
   X("retrok_o", "O", "label_O") \
   X("retrok_p", "P", "label_P") \
   X("retrok_a", "A", "label_A") \
   X("retrok_s", "S", "label_S") \
   X("retrok_d", "D", "label_D") \
   X("retrok_f", "F", "label_F") \
   X("retrok_g", "G", "label_G") \
   X("retrok_h", "H", "label_H") \
   X("retrok_j", "J", "label_J") \
   X("retrok_k", "K", "label_K") \
   X("retrok_l", "L", "label_L") \
   X("retrok_backspace", "Bksp", "label_BS") \
   X("retrok_shift", "SHIFT", "label_SH") \
   X("retrok_z", "Z", "label_Z") \
   X("retrok_x", "X", "label_X") \
   X("retrok_c", "C", "label_C") \
   X("retrok_v", "V", "label_V") \
   X("retrok_b", "B", "label_B") \
   X("retrok_n", "N", "label_N") \
   X("retrok_m", "M", "label_M") \
   X("retrok_space", "SPACE", "label_SPACE") \
   X("retrok_enter", "ENTER", "label_RET") \
   X("retrok_escape", "Esc", "label_ESC") \
   X("retrok_tab", "TAB", "label_TAB") \
   X("retrok_ctrl", "CTRL", "label_CTRL") \
   X("retrok_alt", "ALT", "label_ALT") \
   X("retrok_left", "LEFT", "label_LEFT") \
   X("retrok_down", "DOWN", "label_DOWN") \
   X("retrok_up", "UP", "label_UP") \
   X("retrok_right", "RIGHT", "label_RIGHT") \
   X("retrok_del", "DEL", "label_DEL") \
   X("retrok_home", "HOME", "label_HOME")
struct overlay_sequence_preset
{
   struct overlay_repeat_sequence sequence;
   unsigned mode, columns, direction, gap;
};
bool overlay_editor_sequence_exists(unsigned slot);
bool overlay_editor_store_sequence(unsigned slot, const struct overlay_sequence_preset *preset);
bool overlay_editor_load_sequence(unsigned slot, struct overlay_sequence_preset *preset);
bool overlay_editor_can_sequence(unsigned index);
bool overlay_editor_repeat(const bool *selected, unsigned count,
      const struct overlay_repeat_offset *offsets, unsigned copies,
      const struct overlay_repeat_sequence *sequence);
bool overlay_editor_paste(float x, float y, unsigned *new_index);
enum overlay_editor_control
{
   OVERLAY_EDITOR_KNOB,
   OVERLAY_EDITOR_FADER_H,
   OVERLAY_EDITOR_FADER_V,
   OVERLAY_EDITOR_SELECTOR,
   OVERLAY_EDITOR_SWITCH,
   OVERLAY_EDITOR_LATCH,
   OVERLAY_EDITOR_STICK_LEFT,
   OVERLAY_EDITOR_STICK_RIGHT,
   OVERLAY_EDITOR_DPAD,
   OVERLAY_EDITOR_ARCADE_STICK,
   OVERLAY_EDITOR_TWINS,
   OVERLAY_EDITOR_FACE_DIAMOND,
   OVERLAY_EDITOR_SHOULDERS,
   OVERLAY_EDITOR_ARCADE_FOUR,
   OVERLAY_EDITOR_ARCADE_SIX,
   OVERLAY_EDITOR_ARCADE_EIGHT
};
bool overlay_editor_builtin_preview(enum overlay_editor_control kind,
      struct overlay_group_preview *preview);
bool overlay_editor_add_control_at(enum overlay_editor_control kind,
      float x, float y, unsigned *new_index);
bool overlay_editor_add_led_at(float x, float y, unsigned *new_index);
bool overlay_editor_add_at(float x, float y, unsigned *new_index);
bool overlay_editor_add(unsigned *new_index);
/* A NULL mask transfers only index. On success select the appended range. */
bool overlay_editor_transfer(unsigned page, bool move, unsigned index,
      const bool *selected, unsigned count, unsigned *added);
bool overlay_editor_remove_selection(const bool *selected, unsigned count);
bool overlay_editor_remove(unsigned index);
#ifdef HAVE_RPNG
struct texture_image;
#define OVERLAY_IMPORT_MAX 32
bool overlay_editor_import(struct texture_image *images, unsigned count,
      float x, float y, unsigned width, unsigned height, bool replace,
      unsigned *selection);
/* Caller owns the candidate. Applying borrows it for the duration of the call. */
char *overlay_editor_trace_candidate(unsigned index);
bool overlay_editor_apply_trace(unsigned index, const char *candidate);
bool overlay_editor_rotate(unsigned index);
bool overlay_editor_background(unsigned index);
bool overlay_editor_preview(const char *art, struct texture_image *image);
#endif
bool overlay_editor_save(void);
bool overlay_editor_reset(void);
#endif
