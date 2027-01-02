#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <streams/image_texture_file.h>
#include <formats/rpng.h>
#include <formats/rqr.h>
#include <string.h>
#include <compat/strl.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <queues/task_queue.h>

#include "../../../libretro-common/formats/png/rpng_internal.h"
#include "../../../input/overlay_editor.h"
#include <lists/string_list.h>
#include "../../../input/overlay_v2_motion.h"
#include "../../../input/overlay_v2_art.h"
#include "../../../input/overlay_v2_builtin.h"
#include "../../../input/input_driver.h"
#include "../../../input/overlay_assignment.h"
#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../paths.h"

/* Stand in for the frontend; use the real editor, CFG writer and task queue. */
static input_driver_state_t input_state;
static settings_t settings;
static unsigned activated;
static unsigned encoded;

const char *input_overlay_assigned(void) { return NULL; }
const char *config_overlay_path(void) { return settings.paths.path_overlay; }
const char *config_overlay_directory(void) { return settings.paths.directory_overlay; }
unsigned config_overlay_area_method(bool abxy, unsigned *sensitivity)
{
   *sensitivity = abxy ? settings.uints.input_overlay_abxy_diagonal_sensitivity
         : settings.uints.input_overlay_dpad_diagonal_sensitivity;
   return abxy ? settings.uints.input_overlay_abxy_method
         : settings.uints.input_overlay_dpad_method;
}

#ifdef HAVE_NETWORKGAMEPAD
const char *config_remote_overlay_path(void)
{
   return settings.paths.remote_pad_overlay;
}

void config_set_remote_overlay_path(const char *path)
{
   strlcpy(settings.paths.remote_pad_overlay, path, sizeof(settings.paths.remote_pad_overlay));
}
#endif

void config_set_overlay_path(const char *path)
{
   strlcpy(settings.paths.path_overlay, path, sizeof(settings.paths.path_overlay));
}
input_overlay_t *input_driver_editor_overlay(const char *path)
{
   input_overlay_t *ol = input_state.overlay_ptr;
   return ol && (!path || !strcmp(path, ol->path)) ? ol : NULL;
}
bool image_texture_load(struct texture_image *img, const char *path)
{
   if (!path_is_valid(path) || !strstr(path, "overlay-2x1-"))
      return false;
   img->width = 2;
   img->height = 1;
   img->pixels = (uint32_t*)calloc(2, sizeof(uint32_t));
   if (!img->pixels)
      return false;
   img->pixels[0] = 0x80402010;
   return true;
}
#ifdef RPNG_WORKER_POOL
struct rpng_worker *rpng_swap_worker_pool(struct rpng_worker *worker)
{ (void)worker; return NULL; }
void rpng_pool_release(struct rpng_pool *pool) { (void)pool; }
#endif
bool rpng_save_image_argb(const char *path, const uint32_t *data,
      unsigned width, unsigned height, unsigned pitch)
{
   FILE *fp;
   if (width != 2 || height != 1 || pitch != 8 || data[0] != 0x80402010
         || !(fp = fopen(path, "wb")))
      return false;
   encoded++;
   return fclose(fp) == 0;
}

input_driver_state_t *input_state_get_ptr(void) { return &input_state; }
settings_t *config_get_ptr(void) { return &settings; }
const char *path_get(enum rarch_path_type type) { return ""; }
void retroarch_override_setting_set(enum rarch_override_setting type, void *arg) { }
void input_overlay_reload_preset(void) { activated++; }

#define REQUIRE(expr) do { if (!(expr)) { \
   fprintf(stderr, "editor check at %u: %s\n", (unsigned)__LINE__, #expr); \
   return false; } } while (0)


static void qr_rect(void *ctx, unsigned x, unsigned y, unsigned w,
      unsigned h, bool dark)
{
   while (h--)
      memset((uint8_t*)ctx + (y++) * 768 + x, dark ? 0 : 255, w);
}

static bool qr_scan_grid(const rqr_grid_t *grid, rqr_result_t *result,
      const char *text, size_t len)
{
   static uint8_t pixels[768*768];
   rqr_image_t image = {0};
   image.width = image.height = rqr_draw(grid, 768, qr_rect, pixels);
   image.pixels = pixels;
   image.pitch = 768;
   image.size = sizeof(pixels);
   image.format = RQR_Y8;
   return rqr_scan(&image, result) && result->length == len &&
         !memcmp(result->bytes, text, len);
}

static bool overlay_editor_trace(unsigned index)
{
   char *candidate = overlay_editor_trace_candidate(index);
   bool ok = candidate && overlay_editor_apply_trace(index, candidate);
   free(candidate);
   return ok;
}

bool overlay_editor_test(const char *dir)
{
   struct input_overlay pack;
   float x, y, w, h, dx, dy, dw, dh;
   unsigned n, added, transferred, ticks, indicator, traced, layered, palette[3], blended;
   enum overlay_qr_error qr_error;
   char saved[PATH_MAX_LENGTH], value[64];
   config_file_t *saved_doc;
   char page_text[2954];
   memset(&pack, 0, sizeof(pack));
   strlcpy(settings.paths.directory_overlay, dir, sizeof(settings.paths.directory_overlay));
   REQUIRE(overlay_editor_open());
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-digital"));
   REQUIRE(overlay_editor_page_count() == 12 && !overlay_editor_select_page(12));
   {
      struct overlay_sequence_preset preset = {{4, {"r3","up|left","menu_toggle","retrok_space"}}, 1, 2, 3, 5};
#define TEST_BINDING_SHAPE(binding, caption, shape) "@shape/" shape,
      static const char *const shapes[] = { OVERLAY_SEQUENCE_BUTTONS(TEST_BINDING_SHAPE) };
#undef TEST_BINDING_SHAPE
      struct overlay_v2_style style;
      unsigned k;
      struct overlay_sequence_preset loaded = {0};
      char file[PATH_MAX_LENGTH];
      for (k = 0; k < ARRAY_SIZE(shapes); k++)
         REQUIRE(input_overlay_v2_style_parse(shapes[k], &style));
      REQUIRE(overlay_editor_store_sequence(2, &preset) && overlay_editor_sequence_exists(2));
      REQUIRE(!overlay_editor_store_sequence(3, &preset));
      preset.sequence.buttons[0] = "invalid";
      REQUIRE(!overlay_editor_store_sequence(2, &preset));
      REQUIRE(overlay_editor_load_sequence(2, &loaded));
      REQUIRE(loaded.mode == 1 && loaded.columns == 2 && loaded.direction == 3 && loaded.gap == 5);
      REQUIRE(loaded.sequence.count == 4 && !strcmp(loaded.sequence.buttons[0], "r3"));
      REQUIRE(!strcmp(loaded.sequence.buttons[1], "up|left"));
      REQUIRE(!strcmp(loaded.sequence.buttons[2], "menu_toggle"));
      REQUIRE(!strcmp(loaded.sequence.buttons[3], "retrok_space"));
      fill_pathname_join_special(file, dir, "RetroArch-Sequence-3.raseq", sizeof(file));
      REQUIRE(filestream_write_file_atomic(file, "bad", 3));
      REQUIRE(!overlay_editor_load_sequence(2, &loaded) && loaded.sequence.count == 4);
      filestream_delete(file);
   }
   {
      const struct overlay_repeat_sequence seq = {4, {"y","x","b","a"}};
      const struct overlay_repeat_offset delta[] = {{-0.1f,0}, {-0.2f,0}, {-0.3f,0}};
      unsigned n = overlay_editor_count(), i;
      bool selected[128] = {false};
      REQUIRE(n <= ARRAY_SIZE(selected));
      for (i = 0; i < n; i++)
         if (!strcmp(overlay_editor_art(i), "@shape/button_b"))
            break;
      REQUIRE(i < n && overlay_editor_can_sequence(i));
      selected[i] = true;
      REQUIRE(overlay_editor_repeat(selected, n, delta, 3, &seq));
      REQUIRE(!strcmp(overlay_editor_art(i), "@shape/button_y"));
      REQUIRE(!strcmp(overlay_editor_art(n), "@shape/button_x"));
      REQUIRE(!strcmp(overlay_editor_art(n+2), "@shape/button_a"));
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      REQUIRE(!strcmp(overlay_editor_art(i), "@shape/button_b"));
      {
         const struct overlay_repeat_sequence mixed = {4, {"up","up|right","pause_toggle","retrok_space"}};
         REQUIRE(overlay_editor_repeat(selected, n, delta, 3, &mixed));
         REQUIRE(!strcmp(overlay_editor_art(i), "@shape/dpad_up"));
         REQUIRE(!strcmp(overlay_editor_art(n), "@shape/label_UR"));
         REQUIRE(!strcmp(overlay_editor_art(n+1), "@shape/label_PAUSE"));
         REQUIRE(!strcmp(overlay_editor_art(n+2), "@shape/label_SPACE"));
         REQUIRE(overlay_editor_can_sequence(n+2));
         REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      }
   }
   {
      unsigned first = 0, total = 0;
      bool mask[3] = {true, true, true};
      REQUIRE(overlay_editor_new_page(false));
      REQUIRE(overlay_editor_add_at(0.2f, 0.3f, &added));
      REQUIRE(overlay_editor_add_at(0.4f, 0.6f, &added));
      REQUIRE(overlay_editor_add_at(0.8f, 0.7f, &added));
      REQUIRE(overlay_editor_bind(0, 0) && overlay_editor_bind(1, 1) && overlay_editor_bind(2, 2));
      REQUIRE(!overlay_editor_bind(0, overlay_editor_binding_count()));
      {
         struct overlay_binding_edit edits[3] = {{0,"a|x"}, {1,""}, {2,"retrok_z"}};
         char value[96];
         REQUIRE(overlay_editor_bind_batch(edits, 3));
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a|x"));
         REQUIRE(!strcmp(overlay_editor_value(1, OVERLAY_EDIT_BINDING, value, sizeof(value)), "b"));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_BINDING, value, sizeof(value)), "retrok_z"));
         edits[2].index = 99;
         REQUIRE(!overlay_editor_bind_batch(edits, 3));
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_BINDING, value, sizeof(value)), "x"));
         REQUIRE(overlay_editor_redo() && overlay_editor_undo());
         edits[2].index = 2;
         strcpy(edits[0].binding, "x");
         strcpy(edits[2].binding, "nul");
         REQUIRE(overlay_editor_bind_batch(edits, 3));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_BINDING, value, sizeof(value)), "nul"));
         {
            float box[4];
            bool radial;
            REQUIRE(!overlay_editor_lab_box(2, box, &radial));
            REQUIRE(overlay_editor_lab_binding_box(2, "a", box, &radial));
            REQUIRE(!overlay_editor_lab_binding_box(0, "nul", box, &radial));
            REQUIRE(overlay_editor_lab_mask("a|x") == ((1u << 8) | (1u << 9)));
         }
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_BINDING, value, sizeof(value)), "x"));
      }
      {
         struct overlay_lab_binding binding;
         char name[64];
         REQUIRE(overlay_editor_bind_named(0, "a|x|l2"));
         overlay_editor_lab_binding(0, &binding);
         REQUIRE(binding.mask == ((1u<<8) | (1u<<9) | (1u<<12)));
         REQUIRE(!overlay_editor_bind_named(0, "a|a"));
         REQUIRE(!overlay_editor_bind_named(0, "a|"));
         REQUIRE(!overlay_editor_bind_named(0, "a|menu_toggle"));
         REQUIRE(!overlay_editor_bind_named(0, "b,0,0"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, name, sizeof(name)), "a"));
         REQUIRE(overlay_editor_bind_named(0, "retrok_enter"));
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, name, sizeof(name)), "retrok_enter"));
         REQUIRE(overlay_editor_undo());
      }
      {
         const struct overlay_repeat_sequence seq = {6, {"y","x","l","b","a","r"}};
         const struct overlay_repeat_offset delta[] = {
            {0.15f,0}, {0.3f,0}, {0,0.2f}, {0.15f,0.2f}, {0.3f,0.2f}
         };
         bool single[3] = {true, false, false};
         unsigned j;
         char name[16];
         REQUIRE(!overlay_editor_repeat(mask, 3, delta, 5, &seq));
         REQUIRE(!overlay_editor_repeat(single, 3, delta, 4, &seq));
         REQUIRE(overlay_editor_repeat(single, 3, delta, 5, &seq));
         REQUIRE(overlay_editor_count() == 8);
         for (j = 0; j < 6; j++)
            REQUIRE(!strcmp(overlay_editor_value(j ? 2+j : 0, OVERLAY_EDIT_BINDING,
                     name, sizeof(name)), seq.buttons[j]));
         REQUIRE(!strcmp(overlay_editor_art(0), "@shape/circle"));
         REQUIRE(overlay_editor_undo() && overlay_editor_count() == 3);
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, name, sizeof(name)), "a"));
         REQUIRE(overlay_editor_redo() && overlay_editor_count() == 8);
         REQUIRE(overlay_editor_undo() && overlay_editor_count() == 3);
      }
      {
         struct overlay_arrange_preview preview[3];
         float left, right;
         REQUIRE(overlay_editor_arrange(0, NULL, 3, OVERLAY_ARRANGE_GROW, &first, &total));
         REQUIRE(overlay_editor_bounds(0, true, &x, &y, &w, &h));
         left = x + w;
         REQUIRE(overlay_editor_bounds(2, true, &dx, &dy, &dw, &dh));
         right = dx - dw;
         REQUIRE(overlay_editor_arrange_preview(0, mask, 3, OVERLAY_ARRANGE_GAP_X, preview));
         REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
         REQUIRE(fabs(dx-0.4f) < 0.00001 && fabs(dx + preview[1].dx - (left+right)/2) < 0.00001);
         REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_GAP_X, &first, &total));
         REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
         REQUIRE(fabs((dx-dw-left) - (right-dx-dw)) < 0.00001);
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_LEFT, &first, &total));
         REQUIRE(overlay_editor_bounds(2, true, &dx, &dy, &dw, &dh));
         REQUIRE(fabs((dx-dw) - (x-w)) < 0.00001);
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_arrange(0, NULL, 3, OVERLAY_ARRANGE_SHRINK, &first, &total));
         mask[2] = false;
         REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_GROUP, &first, &total));
         mask[0] = false;
         mask[2] = true;
         REQUIRE(overlay_editor_arrange_preview(1, mask, 3, OVERLAY_ARRANGE_RIGHT, preview));
         REQUIRE(preview[0].included && preview[0].dx == preview[1].dx && preview[0].dx > 0);
         REQUIRE(!overlay_editor_arrange_preview(1, mask, 3, OVERLAY_ARRANGE_GAP_X, preview));
         REQUIRE(overlay_editor_undo());
         mask[0] = true;
      }
      REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_ROW, &first, &total));
      REQUIRE(total == 3 && overlay_editor_bounds(0, true, &x, &y, &w, &h));
      REQUIRE(fabs(y-0.5) < 0.00001);
      REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_SPACE_X, &first, &total));
      REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh) && fabs(dx-0.5) < 0.00001);
      REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_GROUP, &first, &total));
      REQUIRE(overlay_editor_group_parent(2) == 0);
      {
         struct overlay_repeat_offset offsets[2] = {{0, -0.22f}, {0, 0.22f}};
         REQUIRE(overlay_editor_repeat(mask, 3, offsets, 2, NULL));
         REQUIRE(overlay_editor_count() == 9 && overlay_editor_group_parent(5) == 3);
         REQUIRE(overlay_editor_group_parent(8) == 6 && overlay_editor_group_parent(2) == 0);
         REQUIRE(overlay_editor_bounds(7, true, &dx, &dy, &dw, &dh) && fabs(dy-0.72f) < 0.00001);
         REQUIRE(overlay_editor_undo() && overlay_editor_count() == 3);
         REQUIRE(overlay_editor_redo() && overlay_editor_count() == 9);
         REQUIRE(overlay_editor_undo() && overlay_editor_count() == 3);
         offsets[1].y = 1;
         REQUIRE(!overlay_editor_repeat(mask, 3, offsets, 2, NULL) && overlay_editor_count() == 3);
      }
      REQUIRE(overlay_editor_arrange(1, NULL, 3, OVERLAY_ARRANGE_GROW, &first, &total));
      REQUIRE(overlay_editor_bounds(0, true, &dx, &dy, &dw, &dh));
      REQUIRE(fabs(dx-0.17) < 0.00001 && fabs(dw-w*1.1) < 0.00001);
      REQUIRE(overlay_editor_undo() && overlay_editor_group_parent(2) == 0);
      REQUIRE(overlay_editor_arrange(0, NULL, 3, OVERLAY_ARRANGE_LOCK, &first, &total));
      REQUIRE(overlay_editor_locked(2) && !overlay_editor_place(1, 0.2f, 0.1f));
      REQUIRE(!overlay_editor_move_selection(mask, 3, 0.1f, 0));
      REQUIRE(overlay_editor_arrange(2, NULL, 3, OVERLAY_ARRANGE_UNLOCK, &first, &total));
      REQUIRE(overlay_editor_arrange(0, NULL, 3, OVERLAY_ARRANGE_UNGROUP, &first, &total));
      REQUIRE(overlay_editor_group_parent(2) == 2);
      mask[1] = false;
      {
         bool limit, modified[3] = {false, false, false};
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_FILL, 0x12345678, 0, NULL));
         REQUIRE(strstr(overlay_editor_art(0), "/12345678/"));
         REQUIRE(!strstr(overlay_editor_art(1), "/12345678/"));
         REQUIRE(strstr(overlay_editor_art(2), "/12345678/"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strstr(overlay_editor_art(0), "/12345678/"));
         REQUIRE(!strstr(overlay_editor_art(2), "/12345678/"));
         REQUIRE(overlay_editor_selection_style(2, mask, 3, OVERLAY_EDIT_STROKE, 0, -1, NULL));
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_GRADIENT, 0, 1, NULL));
         REQUIRE(strstr(overlay_editor_art(0), "/gradient") && strstr(overlay_editor_art(2), "/gradient"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_OPACITY, 0, -1, NULL));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_OPACITY, value, sizeof(value)), "90%"));
         REQUIRE(!strcmp(overlay_editor_value(1, OVERLAY_EDIT_OPACITY, value, sizeof(value)), "100%"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_STROKE_WIDTH, 0, 1, NULL));
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_choose_shape(0, "rounded-rect"));
         REQUIRE(overlay_editor_choose_shape(2, "circle"));
         REQUIRE(!overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_RADIUS, 0, 1, NULL));
         {
            struct overlay_v2_style source;
            bool applied;
            REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_FINISH,
                  OVERLAY_FINISH_CONCAVE, 0, modified));
            REQUIRE(modified[0] && modified[2] && strstr(overlay_editor_art(0), "/s2") &&
                  strstr(overlay_editor_art(2), "/s2") && !strstr(overlay_editor_art(1), "/s2"));
            REQUIRE(overlay_editor_undo());
            REQUIRE(!strstr(overlay_editor_art(0), "/s2") && !strstr(overlay_editor_art(2), "/s2"));
            REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_FINISH, 1));
            REQUIRE(overlay_editor_selection_style(0, NULL, 3, OVERLAY_EDIT_GRADIENT,
                  OVERLAY_GRADIENT_DOWN_LEFT, 0, modified));
            REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_GRADIENT_STRENGTH, -1));
            REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_GLOSS, 1));
            REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_ILLUMINATION,
                  0, 1, modified));
            REQUIRE(modified[0] && modified[2]);
            REQUIRE(overlay_editor_store_style(0, 2));
            REQUIRE(!overlay_editor_store_style(0, 3));
            REQUIRE(overlay_editor_undo());
            REQUIRE(overlay_editor_load_style(2, &source));
            REQUIRE(source.finish == OVERLAY_FINISH_CONVEX);
            REQUIRE(source.gloss == 60 && source.illumination == 10);
            REQUIRE(source.gradient == OVERLAY_GRADIENT_DOWN_LEFT && source.strength == 90);
            REQUIRE(!overlay_editor_load_style(3, &source));
            REQUIRE(input_overlay_v2_style_parse("@shape/rounded-rect/11223344/aabbccdd/8/60/gradient", &source));
            REQUIRE(overlay_editor_paste_style(0, mask, 3, &source, &applied, modified) && applied);
            REQUIRE(strstr(overlay_editor_art(0), "rounded-rect/11223344/aabbccdd/8/60/gradient"));
            REQUIRE(strstr(overlay_editor_art(2), "circle/11223344/aabbccdd/8/gradient"));
            REQUIRE(!strstr(overlay_editor_art(1), "11223344"));
            REQUIRE(modified[0] && modified[2]);
            REQUIRE(overlay_editor_paste_style(0, mask, 3, &source, &applied, modified) && !applied);
            REQUIRE(!modified[0] && !modified[2]);
            REQUIRE(overlay_editor_undo());
            REQUIRE(!strstr(overlay_editor_art(0), "11223344"));
            REQUIRE(!strstr(overlay_editor_art(2), "11223344"));
            REQUIRE(overlay_editor_paste_style(2, NULL, 3, &source, &applied, modified) && applied);
            REQUIRE(!strstr(overlay_editor_art(0), "11223344"));
            REQUIRE(strstr(overlay_editor_art(2), "11223344"));
            REQUIRE(overlay_editor_undo());
         }
         REQUIRE(overlay_editor_choose_color(2, OVERLAY_EDIT_FILL, 0x112233ff));
         REQUIRE(!overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_SHAPE, 999, 0, NULL));
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_SHAPE, 0, 1, NULL));
         REQUIRE(strstr(overlay_editor_art(0), "@shape/paddle-left/"));
         REQUIRE(strstr(overlay_editor_art(2), "@shape/paddle-left/112233ff/"));
         REQUIRE(!strstr(overlay_editor_art(1), "paddle-left"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(strstr(overlay_editor_art(0), "@shape/rounded-rect"));
         REQUIRE(strstr(overlay_editor_art(2), "@shape/circle/112233ff/"));
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_SHAPE, 2, 0, modified));
         REQUIRE(!modified[0] && modified[2]);
         REQUIRE(strstr(overlay_editor_art(2), "@shape/rounded-rect/112233ff/"));
         REQUIRE(overlay_editor_selection_style(0, mask, 3, OVERLAY_EDIT_RADIUS, 0, 1, NULL));
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_RADIUS, value, sizeof(value)), "30%"));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_RADIUS, value, sizeof(value)), "30%"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_RADIUS, value, sizeof(value)), "27%"));
         REQUIRE(overlay_editor_choose_shape(0, "circle"));
         REQUIRE(overlay_editor_choose_shape(2, "circle"));
         REQUIRE(overlay_editor_adjust(2, OVERLAY_EDIT_PULSE, -1));
         REQUIRE(overlay_editor_adjust_effect(0, mask, 3, OVERLAY_EDIT_PULSE, 1, &limit, modified));
         REQUIRE(modified[0] && modified[2]);
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Pulse"));
         REQUIRE(!strcmp(overlay_editor_value(1, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Off"));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Pulse"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Off"));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Rainbow"));
         REQUIRE(overlay_editor_adjust_effect(0, mask, 3, OVERLAY_EDIT_PULSE, -1, &limit, modified));
         REQUIRE(modified[0] && !modified[2]);
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_adjust_effect(0, mask, 3, OVERLAY_EDIT_EFFECT_SPEED, -1, &limit, modified));
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_EFFECT_SPEED, value, sizeof(value)), "75%"));
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_adjust(2, OVERLAY_EDIT_PULSE, 1));
         REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_EFFECT_SPEED, -1));
         REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_EFFECT_SPEED, -1));
         REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_EFFECT_SPEED, -1));
         REQUIRE(overlay_editor_adjust_effect(0, mask, 3, OVERLAY_EDIT_EFFECT_SPEED, -1, &limit, modified));
         REQUIRE(!modified[0] && modified[2] && !limit);
         REQUIRE(!overlay_editor_adjust_effect(0, mask, 3, OVERLAY_EDIT_EFFECT_SPEED, -1, &limit, modified));
         REQUIRE(limit && !modified[0] && !modified[2]);
         REQUIRE(overlay_editor_undo());
         REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_EFFECT_SPEED, value, sizeof(value)), "100%"));
         REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_EFFECT_SPEED, 1));
         REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_EFFECT_SPEED, 1));
         REQUIRE(overlay_editor_adjust_effect(0, mask, 3, OVERLAY_EDIT_EFFECT_SPEED, 1, &limit, modified));
         REQUIRE(modified[0] && !modified[2]);
      }
      REQUIRE(!overlay_editor_rename_layer(0, "Bad\nName"));
      REQUIRE(overlay_editor_rename_layer(0, "Jump"));
      REQUIRE(!strcmp(overlay_editor_name(0), "Jump"));
      REQUIRE(overlay_editor_move_layer(0, 1, &first) && first == 1);
      REQUIRE(!strcmp(overlay_editor_name(1), "Jump"));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, value, sizeof(value)), "b"));
      REQUIRE(overlay_editor_undo() && !strcmp(overlay_editor_name(0), "Jump"));
      REQUIRE(overlay_editor_redo() && !strcmp(overlay_editor_name(1), "Jump"));
      REQUIRE(overlay_editor_move_layer(1, 0, &first) && first == 0);
      REQUIRE(overlay_editor_rename_layer(0, "") && strcmp(overlay_editor_name(0), "Jump"));
      REQUIRE(overlay_editor_toggle_layer(0, false) && overlay_editor_locked(0));
      REQUIRE(overlay_editor_undo() && !overlay_editor_locked(0));
      REQUIRE(overlay_editor_toggle_layer(0, true) && overlay_editor_hidden(0));
      REQUIRE(overlay_editor_undo() && !overlay_editor_hidden(0));
      REQUIRE(overlay_editor_redo() && overlay_editor_hidden(0));
      REQUIRE(overlay_editor_arrange(0, mask, 3, OVERLAY_ARRANGE_FRONT, &first, &total));
      REQUIRE(first == 1 && total == 2);
      REQUIRE(overlay_editor_hidden(1) && !overlay_editor_hidden(0));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, value, sizeof(value)), "b"));
      REQUIRE(!strcmp(overlay_editor_value(1, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
      REQUIRE(!strcmp(overlay_editor_value(2, OVERLAY_EDIT_BINDING, value, sizeof(value)), "x"));
      REQUIRE(overlay_editor_undo() && overlay_editor_redo());
      REQUIRE(overlay_editor_toggle_layer(1, true) && !overlay_editor_hidden(1));
      REQUIRE(overlay_editor_arrange(2, NULL, 3, OVERLAY_ARRANGE_BACK, &first, &total));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_BINDING, value, sizeof(value)), "x"));
      REQUIRE(overlay_editor_choose_color(0, OVERLAY_EDIT_STROKE, 0x40bafaffu));
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_GRADIENT, 1));
      REQUIRE(strstr(overlay_editor_art(0), "/40bafaff/") && strstr(overlay_editor_art(0), "/gradient"));
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_PULSE, 1));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Pulse"));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_EFFECT_SPEED, value, sizeof(value)), "100%"));
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_EFFECT_SPEED, 1));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_EFFECT_SPEED, value, sizeof(value)), "125%"));
      {
         unsigned trigger, ms;
         float scale, opacity;
         overlay_editor_animation(0, &trigger, &ms, &scale, &opacity);
         REQUIRE(ms == 720);
      }
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_PULSE, 1));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Rainbow"));
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_PULSE, 1));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Off"));
      REQUIRE(overlay_editor_undo());
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_PULSE, value, sizeof(value)), "Rainbow"));
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_OPACITY, -1));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_OPACITY, value, sizeof(value)), "90%"));
      REQUIRE(overlay_editor_discard() && overlay_editor_page_index() == 0);
   }
   REQUIRE(overlay_editor_page_linked() && !overlay_editor_remove_page());
   {
      float initial_aspect = overlay_editor_aspect();
      unsigned partner = overlay_editor_rotation_partner();
      REQUIRE(partner < 12 && partner != 0 && overlay_editor_page_index() == 0);
      REQUIRE(overlay_editor_duplicate_pair() && overlay_editor_page_count() == 14);
      REQUIRE(overlay_editor_page_index() == 12 && overlay_editor_rotation_partner() == 13);
      REQUIRE(overlay_editor_select_page(13) && overlay_editor_rotation_partner() == 12);
      REQUIRE(overlay_editor_select_page(0) && overlay_editor_rotation_partner() == partner);
      REQUIRE(overlay_editor_select_page(12) && overlay_editor_undo());
      REQUIRE(overlay_editor_page_count() == 12 && overlay_editor_page_index() == 0);
      REQUIRE(overlay_editor_redo() && overlay_editor_rotation_partner() == 13);
      REQUIRE(overlay_editor_discard() && overlay_editor_page_count() == 12);
      REQUIRE(!overlay_editor_pair_rotation(0) && !overlay_editor_pair_rotation(1));
      REQUIRE(!overlay_editor_pair_rotation(12));
      REQUIRE(overlay_editor_new_page(true) && overlay_editor_pair_rotation(0));
      REQUIRE(!overlay_editor_count() && overlay_editor_rotation_partner() == 0);
      REQUIRE(overlay_editor_select_page(0) && overlay_editor_rotation_partner() == 12);
      REQUIRE(overlay_editor_count() == 40 && overlay_editor_page_target(26) == 1);
      REQUIRE(overlay_editor_undo() && overlay_editor_rotation_partner() == partner);
      REQUIRE(overlay_editor_redo() && overlay_editor_rotation_partner() == 12);
      REQUIRE(overlay_editor_select_page(12) && !overlay_editor_remove_page());
      REQUIRE(overlay_editor_rename_page("Custom") && overlay_editor_rotation_partner() == 0);
      REQUIRE(overlay_editor_new_page(false) && overlay_editor_pair_rotation(12));
      REQUIRE(overlay_editor_select_page(0) && !overlay_editor_has_rotation_override());
      REQUIRE(overlay_editor_select_page(12) && overlay_editor_rotation_partner() == 13);
      REQUIRE(overlay_editor_duplicate_pair() && overlay_editor_rotation_partner() == 15);
      REQUIRE(overlay_editor_select_page(15) && overlay_editor_rotation_partner() == 14);
      REQUIRE(overlay_editor_clear_rotation() && !overlay_editor_has_rotation_override());
      REQUIRE(overlay_editor_select_page(14) && !overlay_editor_has_rotation_override());
      REQUIRE(overlay_editor_remove_page() && overlay_editor_discard());
      REQUIRE(overlay_editor_select_page(0));
      REQUIRE(overlay_editor_fit_page() && overlay_editor_count() == 40);
      REQUIRE(overlay_editor_aspect() < 1 && overlay_editor_group_parent(1) == 0);
      for (n = 0; n < 40; n++)
      {
         unsigned visual;
         for (visual = 0; visual <= 1; visual++)
         {
            float sy = 0.5625f / initial_aspect;
            REQUIRE(overlay_editor_select_page(0));
            REQUIRE(overlay_editor_bounds(n, visual, &x, &y, &w, &h));
            REQUIRE(overlay_editor_select_page(12));
            REQUIRE(overlay_editor_bounds(n, visual, &dx, &dy, &dw, &dh));
            REQUIRE(fabs(dx-x) < 0.00001 && fabs(dw-w) < 0.00001);
            REQUIRE(fabs(dh-h*sy) < 0.00001);
            if (x >= 0 && x <= 1 && y >= 0 && y <= 1)
               REQUIRE(fabs(dy-(1+(y-1)*sy)) < 0.00001);
            else
               REQUIRE(fabs(dy-y) < 0.00001);
         }
      }
      REQUIRE(overlay_editor_fit_page() && overlay_editor_aspect() > 1);
      REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
      REQUIRE(overlay_editor_select_page(12));
      REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h));
      REQUIRE(fabs(dx-(0.5+(x-0.5)*0.5625/1.7777778)) < 0.00001);
      REQUIRE(fabs(dw-w*0.5625/1.7777778) < 0.00001 && fabs(dy-y) < 0.00001);
      REQUIRE(overlay_editor_discard() && overlay_editor_page_index() == 0);
   }
   REQUIRE(overlay_editor_new_page(true) && !overlay_editor_count());
   REQUIRE(!strcmp(overlay_editor_page_name(), "portrait-page-1"));
   REQUIRE(!overlay_editor_duplicate_pair() && overlay_editor_can_undo());
   REQUIRE(overlay_editor_aspect() < 1.0f);
   REQUIRE(overlay_editor_undo() && overlay_editor_page_index() == 0);
   REQUIRE(overlay_editor_redo() && overlay_editor_page_index() == 12);
   REQUIRE(overlay_editor_add(&added) && added == 0);
   REQUIRE(overlay_editor_link_page(added, 0));
   REQUIRE(overlay_editor_new_page(true) && !overlay_editor_count());
   REQUIRE(!strcmp(overlay_editor_page_name(), "portrait-page-2"));
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_link_page(14, 12));
   REQUIRE(overlay_editor_select_page(12) && overlay_editor_page_linked());
   REQUIRE(overlay_editor_page_target(0) == 0);
   REQUIRE(!overlay_editor_transfer(12, true, 0, NULL, 1, &added));
   REQUIRE(!overlay_editor_transfer(14, true, 0, NULL, 1, &added));
   REQUIRE(overlay_editor_transfer(13, true, 0, NULL, 1, &added) && !added);
   REQUIRE(overlay_editor_page_index() == 13 && overlay_editor_page_target(0) == 0);
   REQUIRE(overlay_editor_select_page(12) && !overlay_editor_count());
   REQUIRE(overlay_editor_select_page(13) && overlay_editor_undo());
   REQUIRE(overlay_editor_page_index() == 12 && overlay_editor_page_target(0) == 0);
   REQUIRE(overlay_editor_redo() && overlay_editor_page_index() == 13);
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_copy(14));
   {
      bool mask[40] = {false};
      mask[0] = mask[1] = mask[14] = true;
      REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h));
      REQUIRE(overlay_editor_transfer(12, false, 0, mask, 40, &added) && added == 0);
      REQUIRE(overlay_editor_count() == 3 && overlay_editor_group_parent(1) == 0);
      REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
      REQUIRE(fabs(x-dx) < 0.00001 && fabs(y-dy) < 0.00001 && w == dw && h == dh);
      REQUIRE(overlay_editor_select_page(0) && overlay_editor_count() == 40);
      REQUIRE(overlay_editor_transfer(12, true, 0, mask, 40, &added) && added == 3);
      REQUIRE(overlay_editor_group_parent(4) == 3 && overlay_editor_page_target(5) == 12);
      REQUIRE(overlay_editor_select_page(0) && overlay_editor_count() == 37);
      REQUIRE(overlay_editor_select_page(12) && overlay_editor_undo());
      REQUIRE(overlay_editor_page_index() == 0 && overlay_editor_count() == 40);
      REQUIRE(overlay_editor_page_target(14) == 12);
      REQUIRE(overlay_editor_redo() && overlay_editor_count() == 6);
      REQUIRE(overlay_editor_paste(0.5f, 0.5f, &added) && added == 6);
      REQUIRE(overlay_editor_count() == 7 && overlay_editor_page_target(6) == 12);
   }
   REQUIRE(overlay_editor_discard() && overlay_editor_page_index() == 0);
   REQUIRE(overlay_editor_duplicate_page() && overlay_editor_page_index() == 12);
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-digital-copy-1"));
   REQUIRE(overlay_editor_count() == 40);
   REQUIRE(overlay_editor_undo() && overlay_editor_page_count() == 12);
   REQUIRE(overlay_editor_redo() && overlay_editor_page_index() == 12);
   REQUIRE(overlay_editor_select_page(1) && overlay_editor_duplicate_page());
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-analog-copy-1"));
   REQUIRE(overlay_editor_select_page(12) && overlay_editor_remove_page());
   REQUIRE(overlay_editor_page_count() == 13 && overlay_editor_page_index() == 12);
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-analog-copy-1"));
   REQUIRE(overlay_editor_count() == 29);
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == 40);
   REQUIRE(overlay_editor_redo() && overlay_editor_count() == 29);
   REQUIRE(overlay_editor_remove_page() && overlay_editor_page_count() == 12);
   REQUIRE(overlay_editor_discard() && overlay_editor_page_count() == 12);
   REQUIRE(overlay_editor_page_index() == 0 && !overlay_editor_can_undo());
   REQUIRE(overlay_editor_duplicate_page() && overlay_editor_select_page(0));
   REQUIRE(!overlay_editor_link_page(14, 0) && !overlay_editor_link_page(14, 13));
   REQUIRE(overlay_editor_link_page(14, 12) && overlay_editor_page_target(14) == 12);
   REQUIRE(overlay_editor_select_page(12) && !overlay_editor_remove_page());
   REQUIRE(!overlay_editor_rename_page("digital"));
   REQUIRE(!overlay_editor_rename_page("portrait-test"));
   REQUIRE(!overlay_editor_rename_page("bad\"name"));
   REQUIRE(!overlay_editor_rename_page(""));
   REQUIRE(overlay_editor_rename_page("Custom"));
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-Custom"));
   REQUIRE(overlay_editor_page_linked() && !overlay_editor_remove_page());
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_page_target(14) == 12);
   REQUIRE(overlay_editor_undo() && overlay_editor_page_target(14) == 12);
   REQUIRE(!strcmp(overlay_editor_page_label(12), "landscape-digital-copy-1"));
   REQUIRE(overlay_editor_redo() && overlay_editor_page_target(14) == 12);
   REQUIRE(overlay_editor_link_page(14, 1));
   REQUIRE(overlay_editor_page_target(14) == 1);
   REQUIRE(overlay_editor_undo() && overlay_editor_page_target(14) == 12);
   REQUIRE(overlay_editor_redo() && overlay_editor_unlink_page(14));
   REQUIRE(overlay_editor_page_target(14) == 13);
   REQUIRE(overlay_editor_undo() && overlay_editor_page_target(14) == 1);
   REQUIRE(overlay_editor_link_page(14, 12));
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_BINDING, 1));
   REQUIRE(overlay_editor_select_page(12) && !overlay_editor_page_linked());
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_discard());
   n = overlay_editor_count();
   REQUIRE(n > 14 && overlay_editor_bounds(0, true, &x, &y, &w, &h));
   REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
   {
      rqr_grid_t grid, scratch;
      rqr_result_t result;
      struct editor_clip_control *pending;
      char text[2954];
      overlay_qr_binding_t rows[5];
      char bad[] = "RAO1\na,0.5,0.5,rect,0.1,0.1\tBfile.png\n";
      bool *marks = (bool*)calloc(n, sizeof(*marks));
      size_t len;
      float qx, qy, qw, qh;
      unsigned j;
      REQUIRE(marks);
      len = overlay_editor_qr_write_page(text, sizeof(text), &qr_error);
      REQUIRE(len && rqr_encode(&grid, &scratch, (const uint8_t*)text, len, RQR_LOW));
      REQUIRE(rqr_decode(&grid, &result) && result.length == len);
      REQUIRE(qr_scan_grid(&grid, &result, text, len));
      result.bytes[len] = 0;
      pending = overlay_editor_qr_read((const char*)result.bytes);
      REQUIRE(pending && overlay_editor_qr_page_name(pending));
      REQUIRE(!strcmp(overlay_editor_qr_page_name(pending), "landscape-digital"));
      REQUIRE(overlay_editor_qr_insert(pending, 0, 0, &added) && !added);
      overlay_editor_qr_free(pending);
      REQUIRE(overlay_editor_count() == n);
      REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-qr-13"));
      REQUIRE(overlay_editor_bounds(1, false, &qx, &qy, &qw, &qh));
      REQUIRE(fabs(qx - dx) < 0.00001 && fabs(qy - dy) < 0.00001);
      REQUIRE(overlay_editor_bounds(30, false, &qx, &qy, &qw, &qh) && qx > 1);
      REQUIRE(overlay_editor_undo() && !strcmp(overlay_editor_page_name(), "landscape-digital"));
      REQUIRE(overlay_editor_redo() && !strcmp(overlay_editor_page_name(), "landscape-qr-13"));
      REQUIRE(overlay_editor_discard() && !strcmp(overlay_editor_page_name(), "landscape-digital"));
      REQUIRE(!overlay_editor_qr_read("RAP1|bad\n"));
      REQUIRE(!overlay_editor_qr_read("RAP1|page|1|2|3|true|false|false|bogus\n"
               "a,0.5,0.5,rect,0.1,0.1\tB@shape/square\n"));
      memcpy(page_text, text, len + 1);
      /* A duplicate's self-link follows the new name, not the source. */
      pending = overlay_editor_qr_read("RAP1|landscape-digital|1.5|||true|||auto\n"
            "overlay_next,.5,.5,rect,.1,.1\tB@shape/rounded-rect/282828ff/c0c0c0ff/4/30/s1.70.30/gradient/3/70\tLrainbow\tWlandscape-digital\t]125\n");
      REQUIRE(pending && overlay_editor_qr_insert(pending, 0, 0, NULL));
      overlay_editor_qr_free(pending);
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), 0, NULL, NULL));
      REQUIRE(strstr(text, "/30/s1.70.30/gradient/3/70\tLrainbow"));
      REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_RADIUS, value, sizeof(value)), "30%"));
      REQUIRE(strstr(text, "\tWlandscape-qr-13\t]125\n"));
      REQUIRE(overlay_editor_undo());
      pending = overlay_editor_qr_read("RAP1|portrait-test|0.6|||true|||auto\n"
            "overlay_next,.5,.5,rect,.1,.1\tB@shape/square\tWportrait-test\n");
      REQUIRE(pending && !overlay_editor_qr_missing_target(pending));
      REQUIRE(overlay_editor_qr_insert(pending, 0, 0, NULL));
      overlay_editor_qr_free(pending);
      REQUIRE(!strcmp(overlay_editor_page_name(), "portrait-test"));
      REQUIRE(overlay_editor_undo());
      for (j = 0; j < 12; j++)
      {
         float original[64][4];
         unsigned k, count;
         char original_name[64];
         overlay_editor_page(1);
         count = overlay_editor_count();
         REQUIRE(count && count <= 64);
         strlcpy(original_name, overlay_editor_page_name(), sizeof(original_name));
         for (k = 0; k < count; k++)
            REQUIRE(overlay_editor_bounds(k, true, original[k], original[k] + 1,
                     original[k] + 2, original[k] + 3));
         len = overlay_editor_qr_write_page(text, sizeof(text), &qr_error);

         REQUIRE(len && rqr_encode(&grid, &scratch, (const uint8_t*)text, len, RQR_LOW));
         REQUIRE(qr_scan_grid(&grid, &result, text, len));
         result.bytes[len] = 0;
         pending = overlay_editor_qr_read((const char*)result.bytes);
         REQUIRE(pending && !overlay_editor_qr_missing_target(pending));
         REQUIRE(overlay_editor_qr_page(pending, 0, rows, 5) == count);
         REQUIRE(overlay_editor_qr_insert(pending, 0.9f, 0.1f, &added));
         overlay_editor_qr_free(pending);
         REQUIRE(overlay_editor_count() == count);
         for (k = 0; k < count; k++)
         {
            REQUIRE(overlay_editor_bounds(k, true, &qx, &qy, &qw, &qh));
            REQUIRE(fabs(qx - original[k][0]) < 0.00001 && fabs(qy - original[k][1]) < 0.00001);
            REQUIRE(fabs(qw - original[k][2]) < 0.00001 && fabs(qh - original[k][3]) < 0.00001);
         }
         REQUIRE(overlay_editor_undo() && !strcmp(original_name, overlay_editor_page_name()));
      }
      for (j = 0; j < 5; j++)
         marks[j] = true;
      len = overlay_editor_qr_write(text, sizeof(text), 0, marks, NULL);
      REQUIRE(len && rqr_encode(&grid, &scratch, (const uint8_t*)text, len, RQR_LOW));
      REQUIRE(rqr_decode(&grid, &result) && result.length == len);
      REQUIRE(qr_scan_grid(&grid, &result, text, len));
      result.bytes[len] = 0;
      pending = overlay_editor_qr_read((char*)result.bytes);
      REQUIRE(pending && overlay_editor_count() == n);
      REQUIRE(!memcmp(result.bytes, text, len));
      memset(result.bytes, 0, len); /* QR session released before review. */
      REQUIRE(overlay_editor_qr_page(pending, 0, rows, 5) == 5);
      REQUIRE(!strcmp(rows[0], "dpad_area"));
      REQUIRE(overlay_editor_qr_page(pending, 4, rows, 1) == 5);
      REQUIRE(!strcmp(rows[0], rows[4]));
      REQUIRE(overlay_editor_qr_insert(pending, 0.5f, 0.5f, &added) && added == n);
      REQUIRE(overlay_editor_count() == n + 5);
      REQUIRE(!strcmp(overlay_editor_art(n+1), overlay_editor_art(1)));
      REQUIRE(overlay_editor_bounds(n+1, true, &qx, &qy, &qw, &qh));
      REQUIRE(qy > 0.58f && qy < 0.60f);
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      REQUIRE(overlay_editor_qr_insert(pending, 0, 1, &added));
      overlay_editor_qr_free(pending);
      for (j = 1; j < 5; j++)
      {
         REQUIRE(overlay_editor_bounds(added + j, true, &qx, &qy, &qw, &qh));
         REQUIRE(qx - qw >= -0.00001f && qy + qh <= 1.00001f);
      }
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      /* Width exceeds the page. Height still fits after visual scaling. */
      snprintf(text, sizeof(text),
            "RAO1\na,0.5,0.5,rect,0.3,0.1\tB%s\tD2\tE2\n",
            overlay_editor_art(1));
      pending = overlay_editor_qr_read(text);
      REQUIRE(pending && overlay_editor_qr_insert(pending, 0.75f, 0, &added));
      overlay_editor_qr_free(pending);
      REQUIRE(overlay_editor_bounds(added, true, &qx, &qy, &qw, &qh));
      REQUIRE(qx == 0.75f && qw > 0.5f && qy == qh && qh == 0.2f);
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      REQUIRE(!overlay_editor_qr_read(bad));
      /* Exercise the built-in page switch, including its named destination. */
      for (j = 0; j < n; j++)
         if (overlay_editor_qr_write(text, sizeof(text), j, NULL, NULL)
               && strstr(text, "\tWlandscape-analog\n"))
            break;
      REQUIRE(j < n);
      pending = overlay_editor_qr_read(text);
      REQUIRE(pending && !overlay_editor_qr_missing_target(pending));
      REQUIRE(overlay_editor_qr_page(pending, 0, rows, 1) == 1);
      REQUIRE(!strcmp(rows[0], "overlay_next -> landscape-analog"));
      REQUIRE(overlay_editor_qr_insert(pending, 0.5f, 0.5f, &added));
      overlay_editor_qr_free(pending);
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), added, NULL, NULL));
      REQUIRE(strstr(text, "\tWlandscape-analog\n"));
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      pending = overlay_editor_qr_read("RAO1\na,0.2,0.5,rect,0.1,0.1\tB@shape/square\n"
            "overlay_next,0.5,0.5,rect,0.1,0.1\tWmissing-page\n");
      REQUIRE(pending && overlay_editor_qr_missing_target(pending));
      REQUIRE(!strcmp(overlay_editor_qr_missing_target(pending), "missing-page"));
      REQUIRE(!overlay_editor_qr_insert(pending, 0.5f, 0.5f, &added));
      REQUIRE(overlay_editor_count() == n);
      overlay_editor_qr_free(pending);
      REQUIRE(!overlay_editor_qr_read("RAO1\na,0.5,0.5,rect,0.1,0.1\tB@shape/square\tWlandscape-analog\n"));
      /* Editor actions survive a round trip, including LED-only entries
       * and controls which also light up in response to a core LED. */
      snprintf(text, sizeof(text),
            "RAO1\nnul,0.2,0.4,radial,0.02,0.02\tB@shape/circle\tU32\n"
            "pause_toggle,0.4,0.4,rect,0.1,0.1\tB@shape/square\tU1\tV0.75\n"
            "retrok_enter,0.6,0.4,rect,0.1,0.1\tB@shape/square\n");
      pending = overlay_editor_qr_read(text);
      REQUIRE(pending && overlay_editor_qr_page(pending, 0, rows, 5) == 3);
      REQUIRE(!strcmp(rows[0], "LED 32"));
      REQUIRE(!strcmp(rows[1], "pause_toggle + LED 1"));
      REQUIRE(!strcmp(rows[2], "retrok_enter"));
      REQUIRE(overlay_editor_qr_insert(pending, 0.5f, 0.5f, &added));
      overlay_editor_qr_free(pending);
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), added, NULL, NULL));
      REQUIRE(strstr(text, "\tU32\n"));
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), added + 1, NULL, NULL));
      REQUIRE(strstr(text, "pause_toggle,") && strstr(text, "\tU1\tV0.75\n"));
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), added + 2, NULL, NULL));
      REQUIRE(strstr(text, "retrok_enter,"));
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      REQUIRE(!overlay_editor_qr_read("RAO1\nunknown,0.5,0.5,rect,0.1,0.1\tB@shape/square\n"));
      REQUIRE(!overlay_editor_qr_read("RAO1\na|save_state,0.5,0.5,rect,0.1,0.1\tB@shape/square\n"));
      len = overlay_editor_qr_write(text, sizeof(text), 0, marks, NULL);
      REQUIRE(len);
      text[len - 1] = 0;
      REQUIRE(!overlay_editor_qr_read(text));
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), 1, NULL, NULL));
      for (j = 0; j < 31; j++)
         REQUIRE(strlcat(text, "a,0.5,0.5,rect,0.1,0.1\tQtrue\n", sizeof(text)) < sizeof(text));
      pending = overlay_editor_qr_read(text);
      REQUIRE(pending && overlay_editor_qr_page(pending, 31, rows, 1) == 32);
      REQUIRE(!strcmp(rows[0], "a"));
      REQUIRE(overlay_editor_qr_insert(pending, 0.5f, 0.5f, &added));
      overlay_editor_qr_free(pending);
      {
         char packed[2954];
         bool *group = (bool*)calloc(n + 32, sizeof(*group));
         REQUIRE(group);
         for (j = n; j < n + 32; j++)
            group[j] = true;
         len = overlay_editor_qr_write(packed, sizeof(packed), n, group, &qr_error);
         REQUIRE(len && qr_error == OVERLAY_QR_OK);
         REQUIRE(strstr(packed, ",rect,0.1,0.1\tQtrue\n"));
         REQUIRE(overlay_editor_qr_write(packed, len + 1, n, group, &qr_error) == len);
         REQUIRE(!overlay_editor_qr_write(packed, len, n, group, &qr_error));
         REQUIRE(qr_error == OVERLAY_QR_TOO_LARGE);
         group[1] = true;
         REQUIRE(!overlay_editor_qr_write(packed, sizeof(packed), n, group, &qr_error));
         REQUIRE(qr_error == OVERLAY_QR_TOO_MANY);
         free(group);
      }
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      REQUIRE(strlcat(text, "a,0.5,0.5,rect,0.1,0.1\n", sizeof(text)) < sizeof(text));
      REQUIRE(!overlay_editor_qr_read(text));
      REQUIRE(overlay_editor_count() == n);
      REQUIRE(!overlay_editor_qr_write(text, 20, 1, NULL, NULL));
      memset(marks, 0, n * sizeof(*marks));
      for (j = 14; j < 18 && j < n; j++)
         marks[j] = true;
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), 14, marks, NULL));
      free(marks);
   }
   overlay_editor_begin_gesture();
   REQUIRE(overlay_editor_place(0, x + 0.02f, y));
   REQUIRE(overlay_editor_place(0, x + 0.03f, y));
   overlay_editor_end_gesture();
   REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h));
   REQUIRE(x > dx + 0.029f && x < dx + 0.031f);
   REQUIRE(overlay_editor_undo());
   REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h) && x == dx);
   REQUIRE(overlay_editor_bounds(0, true, &x, &y, &w, &h));
   REQUIRE(overlay_editor_resize(0, w * 1.15f, h * 1.15f));
   REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h) && w > dw * 1.14f);
   REQUIRE(overlay_editor_undo());
   {
      unsigned diagonal, area;
      for (diagonal = 0; diagonal < n; diagonal++)
         if (!strcmp(overlay_editor_value(diagonal, OVERLAY_EDIT_BINDING,
                     value, sizeof(value)), "down|left"))
            break;
      REQUIRE(diagonal < n);
      REQUIRE(overlay_editor_adjust(diagonal, OVERLAY_EDIT_BINDING, 1));
      REQUIRE(!strcmp(overlay_editor_value(diagonal, OVERLAY_EDIT_BINDING,
                  value, sizeof(value)), "down|right"));
      REQUIRE(overlay_editor_undo());
      for (area = 0; area < n; area++)
         if (!strcmp(overlay_editor_value(area, OVERLAY_EDIT_BINDING,
                     value, sizeof(value)), "abxy_area"))
            break;
      REQUIRE(area < n);
      {
         struct overlay_lab_binding pad, face, visual;
         unsigned j, found = 0;
         overlay_editor_lab_binding(0, &pad);
         overlay_editor_lab_binding(area, &face);
         REQUIRE(pad.area && face.area);
         REQUIRE(pad.directions[0] == (1u << RETRO_DEVICE_ID_JOYPAD_UP));
         REQUIRE(pad.directions[1] == (1u << RETRO_DEVICE_ID_JOYPAD_DOWN));
         REQUIRE(pad.directions[2] == (1u << RETRO_DEVICE_ID_JOYPAD_LEFT));
         REQUIRE(pad.directions[3] == (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT));
         REQUIRE(face.directions[0] == (1u << RETRO_DEVICE_ID_JOYPAD_X));
         REQUIRE(face.directions[1] == (1u << RETRO_DEVICE_ID_JOYPAD_B));
         REQUIRE(face.directions[2] == (1u << RETRO_DEVICE_ID_JOYPAD_Y));
         REQUIRE(face.directions[3] == (1u << RETRO_DEVICE_ID_JOYPAD_A));
         for (j = 0; j < n; j++)
         {
            float box[4];
            bool radial;
            overlay_editor_lab_binding(j, &visual);
            if (*overlay_editor_art(j) && !overlay_editor_lab_box(j, box, &radial))
               found |= visual.mask;
         }
         for (j = 0; j < 4; j++)
            REQUIRE((found & pad.directions[j]) && (found & face.directions[j]));
      }
      REQUIRE(overlay_editor_adjust(area, OVERLAY_EDIT_BINDING, -1));
      REQUIRE(!strcmp(overlay_editor_value(area, OVERLAY_EDIT_BINDING,
                  value, sizeof(value)), "nul"));
      REQUIRE(overlay_editor_undo());
      REQUIRE(!strcmp(overlay_editor_value(area, OVERLAY_EDIT_BINDING,
                  value, sizeof(value)), "abxy_area"));
   }
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_SWITCH, 0.5f, 0.5f, &added));
   REQUIRE(overlay_editor_hitbox(added, &x, &y, &w, &h));
   REQUIRE(x == 0.5f && overlay_editor_switch_offset(added) == -0.5f * w);
   REQUIRE(overlay_editor_switch_offset(added - 1) == 0.0f);
   REQUIRE(overlay_editor_is_toggle(added) && !overlay_editor_is_toggle(added - 1));
   REQUIRE(added == n + 1 && overlay_editor_group_parent(added) == n);
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_LATCH, 0.5f, 0.5f, &added));
   REQUIRE(added == n && overlay_editor_count() == n + 1);
   REQUIRE(overlay_editor_is_toggle(added));
   REQUIRE(overlay_editor_bind(added, 24)); /* menu_toggle */
   REQUIRE(!overlay_editor_is_toggle(added));
   REQUIRE(overlay_editor_undo() && overlay_editor_is_toggle(added));
   REQUIRE(overlay_editor_remove(added) && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_SELECTOR, 0.5f, 0.5f, &added));
   REQUIRE(!strcmp(overlay_editor_art(added - 1), "@shape/dial-135-4"));
   REQUIRE(overlay_editor_can_adjust(added, OVERLAY_EDIT_HOLD_POSITION));
   REQUIRE(overlay_editor_undo());
   {
      unsigned kind;
      for (kind = OVERLAY_EDITOR_STICK_LEFT; kind <= OVERLAY_EDITOR_ARCADE_EIGHT; kind++)
      {
         struct overlay_group_preview preview;
         unsigned j;
         REQUIRE(overlay_editor_builtin_preview((enum overlay_editor_control)kind, &preview));
         REQUIRE(overlay_editor_add_control_at((enum overlay_editor_control)kind, 0, 1, &added));
         REQUIRE(overlay_editor_count() == n + preview.count);
         for (j = 0; j < preview.count; j++)
         {
            float cx, cy, rw, rh;
            REQUIRE(!strcmp(preview.art[j], overlay_editor_art(n+j)));
            REQUIRE(overlay_editor_bounds(n+j, false, &cx, &cy, &rw, &rh));
            REQUIRE(cx >= rw - 0.00001f && cy + rh <= 1.00001f);
            if (kind >= OVERLAY_EDITOR_FACE_DIAMOND)
               REQUIRE(overlay_editor_group_parent(n+j) == n);
         }
         REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
      }
   }
   /* Rotate the four-button row at a corner without changing physical
    * spacing. Its group must follow even from a single child selection. */
   {
      unsigned first = n, total = 0, op;
      float ax, ay, bx, by, rw, rh, span;
      REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_ARCADE_FOUR, 0, 1, &added));
      REQUIRE(overlay_editor_bounds(n, true, &ax, &ay, &rw, &rh));
      REQUIRE(overlay_editor_bounds(n+3, true, &bx, &by, &rw, &rh));
      span = (bx - ax) * overlay_editor_aspect();
      REQUIRE(!overlay_editor_arrange(n, NULL, n+4, OVERLAY_ARRANGE_TALLER, &first, &total));
      REQUIRE(overlay_editor_arrange(n+2, NULL, n+4, OVERLAY_ARRANGE_TURN_RIGHT, &first, &total));
      REQUIRE(total == 4 && overlay_editor_bounds(n, true, &ax, &ay, &rw, &rh));
      REQUIRE(overlay_editor_bounds(n+3, true, &bx, &by, &rw, &rh));
      REQUIRE(fabs(ax-bx) < 0.00001f && fabs(by-ay-span) < 0.00001f && by+rh <= 1.00001f);
      REQUIRE(overlay_editor_undo() && overlay_editor_redo() && overlay_editor_undo());
      while (overlay_editor_count() > n)
         REQUIRE(overlay_editor_remove(overlay_editor_count() - 1));
      REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_ARCADE_SIX, 0.5f, 0.5f, &added));
      REQUIRE(!overlay_editor_name_layer_group(n, "Bad\nName"));
      REQUIRE(overlay_editor_name_layer_group(n+2, "Face Buttons"));
      REQUIRE(!strcmp(overlay_editor_layer_group_name(n), "Face Buttons"));
      REQUIRE(!strcmp(overlay_editor_layer_group_name(n+5), "Face Buttons"));
      REQUIRE(overlay_editor_undo() && !*overlay_editor_layer_group_name(n));
      REQUIRE(overlay_editor_redo() && !strcmp(overlay_editor_layer_group_name(n+4), "Face Buttons"));
      REQUIRE(!overlay_editor_move_layer(n, n+1, &first));
      REQUIRE(overlay_editor_move_layer(n+2, 0, &first) && first == 2);
      REQUIRE(overlay_editor_group_parent(5) == 0);
      REQUIRE(!strcmp(overlay_editor_layer_group_name(5), "Face Buttons"));
      REQUIRE(overlay_editor_undo() && overlay_editor_group_parent(n+5) == n);
      REQUIRE(overlay_editor_bounds(n, true, &ax, &ay, &rw, &rh));
      overlay_editor_begin_gesture();
      REQUIRE(overlay_editor_arrange(n, NULL, n+6, OVERLAY_ARRANGE_GROW, &first, &total));
      REQUIRE(overlay_editor_arrange(n, NULL, n+6, OVERLAY_ARRANGE_GROW, &first, &total));
      overlay_editor_end_gesture();
      REQUIRE(overlay_editor_bounds(n, true, &bx, &by, &rw, &rh) && bx != ax);
      REQUIRE(overlay_editor_undo());
      REQUIRE(overlay_editor_bounds(n, true, &bx, &by, &rw, &rh) && bx == ax && by == ay);
      {
         bool *marked = (bool*)calloc(n+6, sizeof(bool));
         float tw, th;
         REQUIRE(marked);
         marked[n] = marked[n+3] = true;
         REQUIRE(overlay_editor_toggle_layer(n, true));
         REQUIRE(overlay_editor_set_layers(marked, n+6, true, true));
         REQUIRE(overlay_editor_hidden(n) && overlay_editor_hidden(n+3) && !overlay_editor_hidden(n+1));
         REQUIRE(overlay_editor_undo() && overlay_editor_hidden(n) && !overlay_editor_hidden(n+3));
         REQUIRE(overlay_editor_toggle_layer(n, true));
         REQUIRE(overlay_editor_set_layers(marked, n+6, false, true));
         REQUIRE(overlay_editor_locked(n) && overlay_editor_locked(n+3) && !overlay_editor_locked(n+1));
         REQUIRE(overlay_editor_undo() && !overlay_editor_locked(n) && !overlay_editor_locked(n+3));
         marked[n+3] = false;
         REQUIRE(overlay_editor_bounds(n+5, true, &bx, &by, &tw, &th));
         overlay_editor_begin_gesture();
         REQUIRE(overlay_editor_space_selection(n, marked, n+6, true, 1.037f));
         REQUIRE(overlay_editor_space_selection(n, marked, n+6, false, 0.965f));
         overlay_editor_end_gesture();
         {
            float x, y, w, h;
            REQUIRE(overlay_editor_bounds(n, true, &x, &y, &w, &h));
            REQUIRE(x == ax && y == ay && w == rw && h == rh);
            REQUIRE(overlay_editor_bounds(n+5, true, &x, &y, &w, &h));
            REQUIRE(fabs(x-ax-(bx-ax)*1.037f) < 0.00001f);
            REQUIRE(fabs(y-ay-(by-ay)*0.965f) < 0.00001f);
            REQUIRE(w == tw && h == th);
            REQUIRE(overlay_editor_undo());
            REQUIRE(overlay_editor_bounds(n+5, true, &x, &y, &w, &h));
            REQUIRE(x == bx && y == by);
         }
         overlay_editor_begin_gesture();
         REQUIRE(overlay_editor_scale_selection(n, marked, n+6, 1.035f));
         REQUIRE(overlay_editor_bounds(n, true, &bx, &by, &tw, &th));
         REQUIRE(fabs(tw-rw*1.035f) < 0.00001f && fabs(th-rh*1.035f) < 0.00001f);
         REQUIRE(fabs((bx-tw)-(ax-rw)) < 0.00001f && fabs((by-th)-(ay-rh)) < 0.00001f);
         REQUIRE(overlay_editor_scale_selection(n, marked, n+6, 0.95f));
         overlay_editor_end_gesture();
         REQUIRE(overlay_editor_undo());
         REQUIRE(overlay_editor_bounds(n, true, &bx, &by, &tw, &th));
         REQUIRE(bx == ax && by == ay && tw == rw && th == rh);
         free(marked);
      }
      for (op = OVERLAY_ARRANGE_TURN_RIGHT; op <= OVERLAY_ARRANGE_SHORTER; op += 2)
      {
         float tx, ty, tw, th;
         REQUIRE(overlay_editor_bounds(n, true, &ax, &ay, &rw, &rh));
         REQUIRE(overlay_editor_arrange(n, NULL, n+6, (enum overlay_arrange_action)op, &first, &total));
         REQUIRE(overlay_editor_bounds(n, true, &tx, &ty, &tw, &th));
         REQUIRE(rw == tw && rh == th && (ax != tx || ay != ty));
         REQUIRE(overlay_editor_arrange(n, NULL, n+6, (enum overlay_arrange_action)
               (op == OVERLAY_ARRANGE_MIRROR_X ? op : op + 1), &first, &total));
         REQUIRE(overlay_editor_bounds(n, true, &tx, &ty, &tw, &th));
         REQUIRE(fabs(ax-tx) < 0.00001f && fabs(ay-ty) < 0.00001f);
      }
      REQUIRE(overlay_editor_arrange(n, NULL, n+6, OVERLAY_ARRANGE_MIRROR_Y, &first, &total));
      REQUIRE(overlay_editor_bounds(n, true, &bx, &by, &rw, &rh) && by > ay);
      REQUIRE(overlay_editor_arrange(n, NULL, n+6, OVERLAY_ARRANGE_LOCK, &first, &total));
      REQUIRE(!overlay_editor_arrange(n, NULL, n+6, OVERLAY_ARRANGE_TURN_LEFT, &first, &total));
      REQUIRE(overlay_editor_undo() && !overlay_editor_locked(n));
      while (overlay_editor_count() > n)
         REQUIRE(overlay_editor_remove(overlay_editor_count() - 1));
      REQUIRE(overlay_editor_count() == n);
   }
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_TWINS, 0, 1, &added));
   REQUIRE(added == n + 1 && overlay_editor_count() == n + 9);
   REQUIRE(overlay_editor_group_parent(added) == n && overlay_editor_group_parent(added+2) == n+2);
   REQUIRE(!strcmp(overlay_editor_value(added+2, OVERLAY_EDIT_ANALOG_OUTPUT, value, sizeof(value)), "Right X/Y"));
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_TWINS, 0, 1, &added));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_GRIP_BUTTON, value, sizeof(value)), "L2"));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_GRIP_BUTTON, 1));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_GRIP_BUTTON, value, sizeof(value)), "L"));
   REQUIRE(!strcmp(overlay_editor_value(added+2, OVERLAY_EDIT_GRIP_BUTTON, value, sizeof(value)), "R2"));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_GRIP_BUTTON, 1));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_GRIP_BUTTON, value, sizeof(value)), "Off"));
   REQUIRE(overlay_editor_undo());
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_GRIP_BUTTON, value, sizeof(value)), "L"));
   while (overlay_editor_count() > n)
      REQUIRE(overlay_editor_remove(overlay_editor_count() - 1));
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_DPAD, 0.5f, 0.5f, &added));
   REQUIRE(added == n && overlay_editor_count() == n + 1);
   REQUIRE(overlay_editor_can_adjust(added, OVERLAY_EDIT_SHAPE));
   REQUIRE(overlay_editor_choose_shape(added, "pad-square"));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING, value, sizeof(value)), "dpad_area"));
   REQUIRE(overlay_editor_undo() && !strcmp(overlay_editor_art(added), "@shape/pad-classic"));
   REQUIRE(overlay_editor_remove(added) && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_ARCADE_STICK, 0.5f, 0.5f, &added));
   REQUIRE(added == n + 1 && overlay_editor_group_parent(added) == n);
   REQUIRE(!strcmp(overlay_editor_art(n), "@shape/stick-socket"));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_ILLUMINATION, 1));
   REQUIRE(strstr(overlay_editor_art(added), "stick-ball"));
   REQUIRE(!strcmp(overlay_editor_art(n), "@shape/stick-socket"));
   REQUIRE(overlay_editor_choose_shape(added, "stick-rim"));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_ANALOG_OUTPUT, value, sizeof(value)), "Left X/Y"));
   REQUIRE(overlay_editor_undo());
   REQUIRE(overlay_editor_remove(added));
   if (overlay_editor_count() > n)
      REQUIRE(overlay_editor_remove(n));
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_STICK_LEFT, 0, 1, &added));
   REQUIRE(added == n + 1 && overlay_editor_group_parent(added) == n);
   REQUIRE(!strcmp(overlay_editor_art(n), "@shape/ring"));
   REQUIRE(!strcmp(overlay_editor_art(added), "@shape/thumb"));
   REQUIRE(overlay_editor_bounds(n, true, &x, &y, &w, &h));
   REQUIRE(x >= w - 0.00001f && y + h <= 1.00001f);
   REQUIRE(fabsf(w * overlay_editor_aspect() - h) < 0.00001f);
   REQUIRE(overlay_editor_hitbox(added, &dx, &dy, &dw, &dh));
   REQUIRE(x == dx && y == dy && fabsf(w - dw) < 0.00001f && fabsf(h - dh) < 0.00001f);
   REQUIRE(overlay_editor_can_adjust(added, OVERLAY_EDIT_ANALOG_OUTPUT));
   REQUIRE(!overlay_editor_can_adjust(added, OVERLAY_EDIT_TURN_LIMIT));
   REQUIRE(!overlay_editor_can_adjust(added, OVERLAY_EDIT_DETENTS));
   REQUIRE(!overlay_editor_can_adjust(added, OVERLAY_EDIT_HOLD_POSITION));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_ANALOG_OUTPUT, value, sizeof(value)), "Left X/Y"));
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_STICK_RIGHT, 1, 0, &added));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_ANALOG_OUTPUT, value, sizeof(value)), "Right X/Y"));
   {
      struct overlay_stick_settings s;
      float sat, ax, ay;
      char text[2954];
      struct editor_clip_control *pending;
      overlay_editor_stick(added, &s, &sat);
      REQUIRE(!s.deadzone && !s.floating && s.sensitivity == 100 && s.travel == 100 && sat == 1.75f);
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_DEADZONE, 1));
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_SENSITIVITY, 1));
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_TRAVEL, -1));
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_FLOATING, 1));
      overlay_editor_stick(added, &s, &sat);
      REQUIRE(!s.spring && s.damping == 65 && !s.reactive && !s.haptics);
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_REACTIVE, 1));
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_HAPTICS, 1));
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_SPRING, 1));
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_DAMPING, -1));
      overlay_editor_stick(added, &s, &sat);
      REQUIRE(s.spring == 5 && s.damping == 60 && s.reactive && s.haptics);
      REQUIRE(s.gate == OVERLAY_GATE_SQUARE);
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_GATE, -1));
      REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_STICK_GATE, value, sizeof(value)), "8-Way"));
      REQUIRE(overlay_editor_undo());
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_STICK_GATE, 1));
      overlay_editor_stick(added, &s, &sat);
      REQUIRE(s.gate == OVERLAY_GATE_CIRCLE);
      REQUIRE(s.deadzone == 5 && s.floating && s.sensitivity == 105 && s.travel == 95);
      ax = 0.02f;
      ay = -0.02f;
      overlay_stick_response(&s, &ax, &ay);
      REQUIRE(!ax && !ay);
      ax = 0.5f;
      ay = -0.5f;
      overlay_stick_response(&s, &ax, &ay);
      REQUIRE(ax > 0.5f && ax == -ay);
      REQUIRE(overlay_editor_qr_write(text, sizeof(text), added, NULL, NULL));
      REQUIRE(strstr(text, "	c5	d105	e95	ftrue	g1	h5	i60	jtrue	ktrue"));
      pending = overlay_editor_qr_read(text);
      REQUIRE(pending);
      overlay_editor_qr_free(pending);
   }
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_ANALOG_OUTPUT, -1));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING, value, sizeof(value)), "analog_left"));
   REQUIRE(overlay_editor_undo() && overlay_editor_remove(added));
   if (overlay_editor_count() > n)
      REQUIRE(overlay_editor_remove(n));
   REQUIRE(overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_FADER_H, 0, 1, &added));
   REQUIRE(added == n + 1 && overlay_editor_group_parent(added) == n);
   REQUIRE(overlay_editor_bounds(added, false, &x, &y, &w, &h));
   overlay_editor_pedal_offset(added, &dx, &dy);
   REQUIRE(dx == w && dy == 0 && x >= w - 0.00001f);
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_redo() && overlay_editor_count() == n + 2);
   REQUIRE(overlay_editor_undo());
   REQUIRE(overlay_editor_add_led_at(0.2f, 0.8f, &added) && added == n);
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_LED, value, sizeof(value)), "1"));
   REQUIRE(overlay_editor_bounds(added, true, &x, &y, &w, &h));
   REQUIRE(fabsf(w * overlay_editor_aspect() - h) < 0.0001f);
   REQUIRE(overlay_editor_add_led_at(0.4f, 0.8f, &added) && added == n + 1);
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_LED, value, sizeof(value)), "2"));
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n + 1);
   REQUIRE(overlay_editor_remove(n) && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_at(0.2f, 0.8f, &added) && added == n);
   REQUIRE(!overlay_editor_can_adjust(added, OVERLAY_EDIT_LED));
   REQUIRE(overlay_editor_bounds(added, true, &x, &y, &w, &h));
   REQUIRE(x == 0.2f && y == 0.8f);
   REQUIRE(overlay_editor_hitbox(added, &x, &y, &w, &h));
   REQUIRE(x == 0.2f && y == 0.8f);
   {
      float box[4];
      bool radial;
      REQUIRE(overlay_editor_lab_box(added, box, &radial));
      REQUIRE(radial && box[0] == x && box[1] == y && box[2] == w && box[3] == h);
   }
   REQUIRE(!overlay_editor_add_at(-0.1f, 0.5f, &added));
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add_at(1.0f, 0.0f, &added));
   REQUIRE(overlay_editor_bounds(added, true, &x, &y, &w, &h));
   REQUIRE(x == 1.0f && y == 0.0f);
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_add(&added) && added == n);
   REQUIRE(overlay_editor_bounds(added, true, &x, &y, &w, &h));
   REQUIRE(x == 0.5f && y == 0.5f);
   REQUIRE(fabsf(w * overlay_editor_aspect() - h) < 0.00001f);
   {
      float original_w = w, original_h = h;
      REQUIRE(overlay_editor_choose_shape(added, "capsule"));
      REQUIRE(overlay_editor_bounds(added, true, &x, &y, &w, &h));
      REQUIRE(w == original_w && fabsf(w * overlay_editor_aspect() - 2 * h) < 0.00001f);
      REQUIRE(overlay_editor_hitbox(added, &x, &y, &w, &h));
      REQUIRE(w == original_w && h == original_h);
      REQUIRE(overlay_editor_undo() && overlay_editor_bounds(added, true, &x, &y, &w, &h));
      REQUIRE(w == original_w && h == original_h);
      REQUIRE(overlay_editor_resize(added, w * 1.5f, h * 0.75f));
      REQUIRE(overlay_editor_hitbox(added, &x, &y, &w, &h));
      REQUIRE(w == original_w && h == original_h);
      REQUIRE(overlay_editor_match_touch(added));
      REQUIRE(overlay_editor_hitbox(added, &x, &y, &w, &h));
      REQUIRE(x == 0.5f && y == 0.5f && fabsf(w - original_w * 1.5f) < 0.00001f &&
            fabsf(h - original_h * 0.75f) < 0.00001f);
      REQUIRE(overlay_editor_undo() && overlay_editor_hitbox(added, &x, &y, &w, &h));
      REQUIRE(w == original_w && h == original_h);
      REQUIRE(overlay_editor_redo() && overlay_editor_adjust(added, OVERLAY_EDIT_HIT_WIDTH, 1));
      REQUIRE(overlay_editor_hitbox(added, &x, &y, &w, &h));
      REQUIRE(w > original_w * 1.5f && fabsf(h - original_h * 0.75f) < 0.00001f);
   }
   {
      static const char *const shapes[] = {OVERLAY_EDITOR_SHAPES};
      unsigned k;
      for (k = 0; k < ARRAY_SIZE(shapes); k++)
      {
         struct texture_image cap = {0};
         REQUIRE(overlay_editor_choose_shape(added, shapes[k]));
         REQUIRE(overlay_editor_can_adjust(added, OVERLAY_EDIT_RADIUS) == !strcmp(shapes[k], "rounded-rect"));
         if (!strcmp(shapes[k], "rounded-rect"))
         {
            bool limit;
            int direction;
            for (direction = -1; direction <= 1; direction += 2)
            {
               unsigned steps = 0;
               while (overlay_editor_adjust_step(added, OVERLAY_EDIT_RADIUS, direction, &limit))
                  REQUIRE(++steps <= 21 && !limit);
               REQUIRE(limit && !strcmp(overlay_editor_value(added, OVERLAY_EDIT_RADIUS,
                        value, sizeof(value)), direction < 0 ? "0%" : "100%"));
               REQUIRE(overlay_editor_undo());
               REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_RADIUS,
                        value, sizeof(value)), direction < 0 ? "5%" : "95%"));
               while (--steps)
                  REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_RADIUS, -direction));
               REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_RADIUS,
                        value, sizeof(value)), "27%"));
            }
            REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_RADIUS, 1));
            REQUIRE(overlay_editor_undo() && overlay_editor_redo());
            REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_RADIUS, value, sizeof(value)), "30%"));
         }
         REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_SHAPE, value, sizeof(value)), shapes[k]));
         REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
         REQUIRE(input_overlay_v2_render_art(&cap, overlay_editor_art(added)));
         REQUIRE(!cap.pixels[0]);
         if (!strcmp(shapes[k], "pad-split"))
         {
            unsigned row, col;
            REQUIRE(!cap.pixels[64 * 128 + 64] && cap.pixels[24 * 128 + 64]);
            for (row = 0; row < 128; row++)
               for (col = 0; col < 128; col++)
                  REQUIRE(cap.pixels[row * 128 + col] == cap.pixels[col * 128 + 127 - row]);
         }
         else
            REQUIRE(cap.pixels[64 * 128 + 64]);
         free(cap.pixels);
      }
   }
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_FILL, 1));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_BINDING, 1));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING,
               value, sizeof(value)), "b"));
   REQUIRE(overlay_editor_copy(added));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_BINDING, 1));
   REQUIRE(overlay_editor_paste(0.2f, 0.8f, &added) && added == n + 1);
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING, value, sizeof(value)), "b"));
   REQUIRE(overlay_editor_bounds(added, true, &x, &y, &w, &h) && x == 0.2f && y == 0.8f);
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n + 1);
   {
      bool *mask = (bool*)calloc(n + 1, sizeof(*mask));
      float parent_x, child_x, added_x, moved;
      REQUIRE(mask);
      mask[0] = mask[1] = mask[n] = true;
      REQUIRE(overlay_editor_bounds(0, false, &parent_x, &y, &w, &h));
      REQUIRE(overlay_editor_bounds(1, false, &child_x, &y, &w, &h));
      REQUIRE(overlay_editor_bounds(n, false, &added_x, &y, &w, &h));
      overlay_editor_begin_gesture();
      REQUIRE(overlay_editor_move_selection(mask, n + 1, 0.02f, 0));
      REQUIRE(overlay_editor_bounds(1, false, &x, &y, &w, &h));
      REQUIRE(x > child_x + 0.019f && x < child_x + 0.021f);
      REQUIRE(overlay_editor_move_selection(mask, n + 1, 2.0f, 0));
      overlay_editor_end_gesture();
      REQUIRE(overlay_editor_bounds(n, false, &x, &y, &w, &h) && x == 1.0f);
      moved = x - added_x;
      REQUIRE(overlay_editor_bounds(0, false, &x, &y, &w, &h));
      REQUIRE(x > parent_x + moved - 0.001f && x < parent_x + moved + 0.001f);
      REQUIRE(overlay_editor_undo());
      REQUIRE(overlay_editor_bounds(1, false, &x, &y, &w, &h) && x == child_x);
      REQUIRE(overlay_editor_bounds(n, false, &x, &y, &w, &h) && x == added_x);
      REQUIRE(overlay_editor_copy_selection(mask, n + 1));
      REQUIRE(!overlay_editor_store_group(OVERLAY_EDITOR_GROUP_SLOTS, 0, mask, n + 1, true));
      REQUIRE(overlay_editor_store_group(0, 0, mask, n + 1, true));
      REQUIRE(overlay_editor_group_exists(0));
      REQUIRE(!overlay_editor_store_group(0, 0, NULL, n + 1, false));
      REQUIRE(overlay_editor_insert_group(0, 0.5f, 0.5f, &added) && added == n + 1);
      REQUIRE(overlay_editor_count() == n + 4);
      REQUIRE(overlay_editor_group_parent(added + 1) == added);
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n + 1);
      REQUIRE(overlay_editor_store_group(0, 1, NULL, n + 1, true));
      REQUIRE(overlay_editor_insert_group(0, 0.5f, 0.5f, &added));
      REQUIRE(overlay_editor_group_parent(added + 1) == added && overlay_editor_undo());
      REQUIRE(overlay_editor_store_group(0, n, NULL, n + 1, true));
      REQUIRE(overlay_editor_insert_group(0, 0.5f, 0.5f, &added));
      REQUIRE(overlay_editor_count() == n + 2 && overlay_editor_undo());
      /* The original three-control clipboard survives both slot operations. */
      REQUIRE(overlay_editor_paste(1.0f, 0.5f, &added) && added == n + 1);
      REQUIRE(overlay_editor_count() == n + 4);
      REQUIRE(overlay_editor_group_parent(added + 1) == added);
      REQUIRE(overlay_editor_group_parent(added + 2) == added + 2);
      REQUIRE(overlay_editor_bounds(added + 2, true, &x, &y, &w, &h));
      REQUIRE(x + w > 0.99999f && x + w < 1.00001f);
      moved = x - added_x;
      REQUIRE(overlay_editor_bounds(added, false, &x, &y, &w, &h));
      REQUIRE(x > parent_x + moved - 0.001f && x < parent_x + moved + 0.001f);
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n + 1);
      mask[1] = false;
      REQUIRE(overlay_editor_remove_selection(mask, n + 1));
      REQUIRE(overlay_editor_count() == n - 1);
      REQUIRE(overlay_editor_bounds(0, false, &x, &y, &w, &h) && x == child_x);
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == n + 1);
      REQUIRE(overlay_editor_bounds(0, false, &x, &y, &w, &h) && x == parent_x);
      REQUIRE(overlay_editor_bounds(n, false, &x, &y, &w, &h) && x == added_x);
      free(mask);
   }
   REQUIRE(overlay_editor_remove(0) && overlay_editor_count() == n);
   REQUIRE(overlay_editor_undo() && overlay_editor_count() == n + 1);
   REQUIRE(overlay_editor_can_discard() && !overlay_editor_can_undo());
   REQUIRE(overlay_editor_discard() && overlay_editor_count() == n);
   REQUIRE(!overlay_editor_can_discard() && !overlay_editor_can_redo());
   REQUIRE(overlay_editor_resize(14, 0.09f, 0.12f));
   REQUIRE(overlay_editor_can_undo() && overlay_editor_can_discard());
   REQUIRE(overlay_editor_bounds(14, false, &x, &y, &w, &h) && w < 0.04f);
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_DISPLAY, 1));
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_ANIM_TRIGGER, 1));
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_ANIM_MS, 1));
   task_queue_init(false, NULL);
   {
      struct texture_image images[2] = {{0}};
      struct texture_image preview = {0};
      unsigned i, first = overlay_editor_count();
      for (i = 0; i < 2; i++)
      {
         images[i].width = 2;
         images[i].height = 1;
         images[i].pixels = (uint32_t*)calloc(2, sizeof(uint32_t));
         REQUIRE(images[i].pixels);
         images[i].pixels[0] = 0x80402010;
      }
      REQUIRE(overlay_editor_import(images, 2, 0.3f, 0.4f, 100, 50, false, &added));
      REQUIRE(added == first && overlay_editor_count() == first + 2);
      {
         char payload[2954];
         REQUIRE(!overlay_editor_qr_write(payload, sizeof(payload), first, NULL, &qr_error));
         REQUIRE(qr_error == OVERLAY_QR_RASTER);
      }
      REQUIRE(!strcmp(overlay_editor_art(first), overlay_editor_art(first + 1)));
      REQUIRE(overlay_editor_bounds(first, true, &x, &y, &w, &h));
      REQUIRE(x == 0.3f && y == 0.4f && w == 0.01f && h == 0.01f);
      preview.supports_rgba = true;
      REQUIRE(overlay_editor_preview(overlay_editor_art(first), &preview));
      REQUIRE(preview.pixels[0] == 0x80102040 && !preview.pixels[1]);
      image_texture_free(&preview);
      REQUIRE(overlay_editor_undo() && overlay_editor_count() == first);
      REQUIRE(overlay_editor_can_redo());
      REQUIRE(overlay_editor_redo() && overlay_editor_count() == first + 2);
      REQUIRE(!overlay_editor_can_redo());
      REQUIRE(overlay_editor_bounds(0, true, &dx, &dy, &dw, &dh));
      REQUIRE(overlay_editor_background(first));
      REQUIRE(overlay_editor_bounds(0, true, &x, &y, &w, &h));
      REQUIRE(x == 0.5f && y == 0.5f && w == 0.5f && h == 0.5f);
      REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h));
      REQUIRE(x == dx && y == dy && w == dw && h == dh);
      REQUIRE(overlay_editor_undo());
      REQUIRE(overlay_editor_rotate(first));
      REQUIRE(overlay_editor_bounds(first, true, &x, &y, &w, &h));
      REQUIRE(w < 0.006f && h > 0.017f);
      REQUIRE(overlay_editor_undo());
      REQUIRE(overlay_editor_adjust(first, OVERLAY_EDIT_BINDING, -1));
      REQUIRE(!strcmp(overlay_editor_value(first, OVERLAY_EDIT_BINDING,
                  value, sizeof(value)), "analog_right"));
      REQUIRE(overlay_editor_undo());
      REQUIRE(overlay_editor_remove(first + 1));
      REQUIRE(overlay_editor_remove(first));
      added = 0;
      REQUIRE(overlay_editor_bounds(0, true, &dx, &dy, &dw, &dh));
      REQUIRE(overlay_editor_import(&images[1], 1, 0, 0, 100, 50, true, &added));
      REQUIRE(overlay_editor_bounds(0, true, &x, &y, &w, &h));
      REQUIRE(x == dx && y == dy && w == dw && h == dh && !encoded);
      image_texture_free(&images[1]);
   }
   {
      struct texture_image circle = {0};
      REQUIRE(input_overlay_v2_render_art_sized(&circle, "circle/ff8000ff/ff8000ff/0", 32, 32));
      REQUIRE(overlay_editor_import(&circle, 1, 0.5f, 0.5f, 100, 50, false, &added));
      REQUIRE(overlay_editor_trace(added));
      REQUIRE(!strncmp(overlay_editor_art(added), "@shape/circle/", 14));
      REQUIRE(overlay_editor_undo() && strstr(overlay_editor_art(added), ".png"));
      REQUIRE(overlay_editor_redo());
   }
   {
      struct texture_image badge = {0};
      REQUIRE(input_overlay_v2_render_art_sized(&badge,
               "star-circle/ffffffff/ffffffff/0", 192, 192));
      REQUIRE(!badge.pixels[96 * 192 + 96] && !badge.pixels[96 * 192 + 8]);
      REQUIRE(badge.pixels[96 * 192 + 24] == 0xffffffffu);
      REQUIRE(!badge.pixels[60 * 192 + 96] && badge.pixels[60 * 192 + 70]);
      REQUIRE(overlay_editor_import(&badge, 1, 0, 0, 100, 50, true, &added));
      REQUIRE(overlay_editor_trace(added));
      REQUIRE(!strcmp(overlay_editor_art(added), "@shape/star-circle/ffffffff/ffffffff/0"));
   }
   {
      static const char *const icons[] = {
         "archive/ffffffff/ffffffff/0", "back/ffffffff/ffffffff/0",
         "add/ffffffff/ffffffff/0", "information/ffffffff/ffffffff/0",
         "keycap/2e3436ff/1c1f1fff/0", "keycap/454f52ff/ffffffff/0"
      };
      unsigned j;
      for (j = 0; j < sizeof(icons) / sizeof(icons[0]); j++)
      {
         struct texture_image image = {0};
         unsigned size = j < 4 ? 192 : 256;
         REQUIRE(input_overlay_v2_render_art_sized(&image, icons[j], size, size));
         REQUIRE(overlay_editor_import(&image, 1, 0, 0, 100, 50, true, &added));
         REQUIRE(overlay_editor_trace(added));
         REQUIRE(!strncmp(overlay_editor_art(added), "@shape/", 7));
         REQUIRE(!strcmp(overlay_editor_art(added) + 7, icons[j]));
         if (j == 4)
         {
            unsigned k;
            struct texture_image marked = {0};
            REQUIRE(input_overlay_v2_render_art_sized(&marked, icons[j], size, size));
            for (k = 100; k < 156; k++)
               marked.pixels[128 * size + k] = 0xff00ff00u;
            REQUIRE(overlay_editor_import(&marked, 1, 0, 0, 100, 50, true, &added));
            REQUIRE(!overlay_editor_trace(added));
            REQUIRE(strstr(overlay_editor_art(added), ".png"));
         }
      }
   }
   /* A hollow rectangular frame and a detached bar have no named
    * primitive. The preset must preserve both contours and the hole. */
   {
      struct texture_image image = {0};
      unsigned row, col;
      image.width = image.height = 96;
      image.pixels = (uint32_t*)calloc(96 * 96, sizeof(uint32_t));
      REQUIRE(image.pixels);
      for (row = 12; row < 84; row++)
         for (col = 6; col < 90; col++)
            if ((col < 60 && (col < 18 || col >= 48 || row < 24 || row >= 72))
                  || col >= 78)
               image.pixels[row * 96 + col] = 0xc03489abu;
      REQUIRE(overlay_editor_import(&image, 1, 0.5f, 0.5f, 100, 100, false, &traced));
      {
         char *candidate = overlay_editor_trace_candidate(traced);
         REQUIRE(candidate && strstr(overlay_editor_art(traced), ".png"));
         free(candidate);
      }
      REQUIRE(overlay_editor_trace(traced));
      REQUIRE(!strncmp(overlay_editor_art(traced), "@shape/path/3489abc0/", 21));
      REQUIRE(overlay_editor_undo() && strstr(overlay_editor_art(traced), ".png"));
      {
         char *candidate = overlay_editor_trace_candidate(traced);
         REQUIRE(candidate && overlay_editor_can_redo());
         free(candidate);
      }
      REQUIRE(overlay_editor_redo());
   }
   /* A solid base with an inset accent must have no transparent seam. */
   {
      struct texture_image image = {0};
      unsigned row, col;
      image.width = image.height = 96;
      image.pixels = (uint32_t*)calloc(96 * 96, sizeof(uint32_t));
      REQUIRE(image.pixels);
      for (row = 12; row < 84; row++)
         for (col = 12; col < 84; col++)
            image.pixels[row * 96 + col] = (row >= 36 && row < 60
                  && col >= 36 && col < 60) ? 0xffea4030u : 0xff184299u;
      REQUIRE(overlay_editor_import(&image, 1, 0.5f, 0.5f, 100, 100, false, &layered));
      REQUIRE(overlay_editor_trace(layered));
      REQUIRE(strstr(overlay_editor_art(layered), "/path/ea4030ff/"));
      REQUIRE(overlay_editor_undo() && strstr(overlay_editor_art(layered), ".png"));
      REQUIRE(overlay_editor_redo());
   }
   /* Distinct opacities must survive every supported palette size. */
   for (ticks = 0; ticks < 3; ticks++)
   {
      struct texture_image image = {0};
      unsigned row, col;
      image.width = image.height = 96;
      image.pixels = (uint32_t*)calloc(96 * 96, sizeof(uint32_t));
      REQUIRE(image.pixels);
      for (row = 12; row < 84; row++)
         for (col = 12; col < 84; col++)
            image.pixels[row * 96 + col] = col < 30 ? 0x80e04020u
                  : ticks && col < 48 ? 0x4000ccffu
                  : ticks == 2 && col < 66 ? 0xfffedc01u : 0xc0184299u;
      REQUIRE(overlay_editor_import(&image, 1, 0.5f, 0.5f, 100, 100, false, &palette[ticks]));
      REQUIRE(overlay_editor_trace(palette[ticks]));
   }
   /* Many intermediate shades belong to a single antialiased edge.
    * A gradient or an unrelated detail must keep the original bitmap. */
   for (ticks = 0; ticks < 3; ticks++)
   {
      struct texture_image image = {0};
      unsigned row, col;
      image.width = image.height = 96;
      image.pixels = (uint32_t*)calloc(96 * 96, sizeof(uint32_t));
      REQUIRE(image.pixels);
      for (row = 12; row < 84; row++)
         for (col = 12; col < 84; col++)
         {
            unsigned red = ticks == 1 ? (col - 12) * 3
                  : col < 48 ? 0 : col > 48 ? 255 : (row - 12) * 3;
            image.pixels[row * 96 + col] = 0xff000000u | (red << 16) | (255 - red);
         }
      if (!ticks)
         image.pixels[36 * 96 + 48] = 0xff00ff00u;
      REQUIRE(overlay_editor_import(&image, 1, 0.5f, 0.5f, 100, 100, false, &blended));
      if (ticks < 2)
      {
         REQUIRE(!overlay_editor_trace(blended));
         REQUIRE(strstr(overlay_editor_art(blended), ".png"));
         REQUIRE(overlay_editor_undo());
      }
      else
      {
         REQUIRE(overlay_editor_trace(blended));
         REQUIRE(overlay_editor_undo() && strstr(overlay_editor_art(blended), ".png"));
         REQUIRE(overlay_editor_redo());
      }
   }
   /* Give the traced artwork a Neo-Retropad face-button chord. */
   for (ticks = 0; ticks < 64; ticks++)
   {
      if (!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING,
                  value, sizeof(value)), "a|b"))
         break;
      REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_BINDING, 1));
   }
   REQUIRE(ticks < 64);
   n = overlay_editor_count();
   REQUIRE(overlay_editor_add_led_at(0.25f, 0.25f, &indicator) && indicator == n);
   REQUIRE(overlay_editor_adjust(n, OVERLAY_EDIT_LED, -1));
   REQUIRE(overlay_editor_adjust(n, OVERLAY_EDIT_LED_COLOR, 1));
   REQUIRE(overlay_editor_adjust(n, OVERLAY_EDIT_LED_OPACITY, -1));
   {
      struct editor_clip_control *page = overlay_editor_qr_read(page_text);
      REQUIRE(page && overlay_editor_qr_insert(page, 0, 0, NULL));
      overlay_editor_qr_free(page);
      overlay_editor_page(1);
      REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-digital"));
   }
   REQUIRE(!overlay_editor_layout_style());
   REQUIRE(!overlay_editor_set_layout_style(5));
   REQUIRE(overlay_editor_set_layout_style(3));
   REQUIRE(overlay_editor_undo() && !overlay_editor_layout_style());
   REQUIRE(overlay_editor_redo() && overlay_editor_layout_style() == 3);
   REQUIRE(overlay_editor_save());
   REQUIRE(!overlay_editor_open());
   for (ticks = 0; !activated && ticks < 1000; ticks++)
      task_queue_check();
   REQUIRE(activated == 1 && encoded == 1);
   strlcpy(saved, settings.paths.path_overlay, sizeof(saved));
   REQUIRE(path_is_valid(saved));
   /* The first save makes the built-in editable. The next one must
    * update that same preset, without duplicating its artwork. */
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_ANIM_MS, 1));
   REQUIRE(overlay_editor_link_page(15, 12));
   REQUIRE(overlay_editor_select_page(12) && overlay_editor_rename_page("Shared"));
   REQUIRE(overlay_editor_select_page(0));
   REQUIRE(!overlay_editor_page_style() && !overlay_editor_set_page_style(5));
   REQUIRE(overlay_editor_set_page_style(2));
   REQUIRE(overlay_editor_undo() && !overlay_editor_page_style());
   REQUIRE(overlay_editor_redo() && overlay_editor_page_style() == 2);
   REQUIRE(!overlay_editor_set_control_style(overlay_editor_count(), 1));
   REQUIRE(!overlay_editor_set_control_style(0, 5));
   REQUIRE(overlay_editor_set_control_style(0, 3));
   REQUIRE(overlay_editor_undo() && !overlay_editor_control_style(0));
   REQUIRE(overlay_editor_redo() && overlay_editor_control_style(0) == 3);
   REQUIRE(overlay_editor_duplicate_page() && overlay_editor_page_count() == 14);
   REQUIRE(overlay_editor_control_style(0) == 3 && overlay_editor_set_control_style(0, 1));
   REQUIRE(overlay_editor_page_style() == 2 && overlay_editor_set_page_style(4));
   REQUIRE(!strcmp(overlay_editor_art(n), "@shape/circle/ff4040e6/ff4040e6/0"));
   REQUIRE(overlay_editor_transfer(1, false, n, NULL, overlay_editor_count(), &transferred));
   REQUIRE(overlay_editor_new_page(false) && !overlay_editor_count());
   REQUIRE(overlay_editor_aspect() > 1.0f);
   overlay_editor_page(1);
   REQUIRE(overlay_editor_save());
   for (ticks = 0; activated < 2 && ticks < 1000; ticks++)
      task_queue_check();
   REQUIRE(activated == 2 && encoded == 1);
   REQUIRE(!strcmp(saved, settings.paths.path_overlay));
   saved_doc = config_file_new_from_path_to_string(saved);
   REQUIRE(saved_doc);
   overlay_editor_close();
   REQUIRE(!overlay_editor_open() && overlay_editor_loading());
   for (ticks = 0; overlay_editor_loading() && ticks < 1000; ticks++)
      task_queue_check();
   REQUIRE(overlay_editor_open() && !strcmp(overlay_editor_source(), saved));
   REQUIRE(overlay_editor_layout_style() == 3);
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_page_style() == 2);
   REQUIRE(overlay_editor_control_style(0) == 3 && !overlay_editor_control_style(1));
   REQUIRE(overlay_editor_select_page(1) && !overlay_editor_page_style());
   REQUIRE(overlay_editor_select_page(13) && overlay_editor_page_style() == 4);
   REQUIRE(overlay_editor_control_style(0) == 1 && overlay_editor_set_control_style(0, 0));
   REQUIRE(!overlay_editor_control_style(0));
   REQUIRE(overlay_editor_set_page_style(0) && !overlay_editor_page_style());
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_page_style() == 2);
   REQUIRE(overlay_editor_set_layout_style(0) && !overlay_editor_layout_style());
   REQUIRE(overlay_editor_page_target(15) == 12);
   REQUIRE(overlay_editor_select_page(1) && overlay_editor_count() == transferred + 1);
   REQUIRE(!strcmp(overlay_editor_art(transferred), "@shape/circle/ff4040e6/ff4040e6/0"));
   REQUIRE(!strcmp(overlay_editor_value(transferred, OVERLAY_EDIT_LED, value, sizeof(value)), "32"));
   REQUIRE(overlay_editor_select_page(0));
   overlay_editor_page(-1);
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-page-1"));
   REQUIRE(!overlay_editor_count() && overlay_editor_remove_page());
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-digital-copy-1"));
   REQUIRE(!strcmp(overlay_editor_art(n), "@shape/circle/ff4040e6/ff4040e6/0"));
   REQUIRE(overlay_editor_remove_page() && overlay_editor_page_count() == 13);
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-Shared"));
   REQUIRE(overlay_editor_count() == 40);
   REQUIRE(overlay_editor_bounds(1, false, &x, &y, &w, &h));
   REQUIRE(!strcmp(overlay_editor_art(1), "@shape/dpad_down"));
   overlay_editor_page(1);
   REQUIRE(!strcmp(overlay_editor_value(n, OVERLAY_EDIT_LED, value, sizeof(value)), "32"));
   REQUIRE(!strcmp(overlay_editor_value(n, OVERLAY_EDIT_LED_OPACITY, value, sizeof(value)), "90%"));
   REQUIRE(!strcmp(overlay_editor_art(n), "@shape/circle/ff4040e6/ff4040e6/0"));
   {
      struct texture_image image = {0};
      REQUIRE(input_overlay_v2_render_art_sized(&image, overlay_editor_art(traced), 192, 96));
      REQUIRE(image.pixels[48 * 192 + 24] == 0xc03489abu);
      REQUIRE(!image.pixels[48 * 192 + 60] && !image.pixels[48 * 192 + 138]);
      REQUIRE(image.pixels[48 * 192 + 168] == 0xc03489abu);
      image_texture_free(&image);
      REQUIRE(input_overlay_v2_render_art_sized(&image, overlay_editor_art(layered), 193, 96));
      REQUIRE(!image.pixels[0]);
      REQUIRE(image.pixels[48 * 193 + 40] == 0xff184299u);
      REQUIRE(image.pixels[48 * 193 + 96] == 0xffea4030u);
      REQUIRE((image.pixels[48 * 193 + 72] >> 24) == 255);
      image_texture_free(&image);
      for (ticks = 0; ticks < 3; ticks++)
      {
         REQUIRE(input_overlay_v2_render_art_sized(&image,
                  overlay_editor_art(palette[ticks]), 192, 96));
         REQUIRE(!image.pixels[0]);
         REQUIRE(image.pixels[48 * 192 + 42] == 0x80e04020u);
         REQUIRE(image.pixels[48 * 192 + 150] == 0xc0184299u);
         if (ticks)
            REQUIRE(image.pixels[48 * 192 + 78] == 0x4000ccffu);
         if (ticks == 2)
            REQUIRE(image.pixels[48 * 192 + 114] == 0xfffedc01u);
         image_texture_free(&image);
      }
      REQUIRE(input_overlay_v2_render_art_sized(&image, overlay_editor_art(blended), 192, 96));
      REQUIRE(image.pixels[48 * 192 + 48] == 0xff0000ffu);
      REQUIRE(image.pixels[48 * 192 + 144] == 0xffff0000u);
      REQUIRE((image.pixels[48 * 192 + 96] >> 24) == 255);
      image_texture_free(&image);
      REQUIRE(!input_overlay_v2_render_art(&image, "path/ffffffff/AAAABBBBCCCC/path/"));
      REQUIRE(!input_overlay_v2_render_art(&image,
               "path/ffffffff/AAAABBBBCCCC/path/ff0000ff/AAAABBBBCCCC/path/000000ff/AAAABBBBCCCC"
               "/path/ffffffff/AAAABBBBCCCC/path/556677ff/AAAABBBBCCCC"));
      REQUIRE(!input_overlay_v2_render_art(&image, "path/ffffffff/AAAA"));
      REQUIRE(!input_overlay_v2_render_art(&image, "path/ffffffff/AAAABBBBCCCC."));
      REQUIRE(!input_overlay_v2_render_art(&image, "path/ffffffff/AAAABBBBCCC!"));
   }
   REQUIRE(overlay_editor_rotate(0));
   REQUIRE(strstr(overlay_editor_art(0), "overlay-1x2-"));
   REQUIRE(overlay_editor_undo() && strstr(overlay_editor_art(0), "overlay-2x1-"));
   REQUIRE(!overlay_editor_trace(0));
   REQUIRE(!overlay_editor_rotate(added));
   REQUIRE(!strcmp(overlay_editor_art(added), "@shape/keycap/454f52ff/ffffffff/0"));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_BINDING,
               value, sizeof(value)), "a|b"));
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_ANIM_TRIGGER, value, sizeof(value)), "press"));
   overlay_editor_close();
   pack.path = saved;
   pack.editable_conf = saved_doc;
   input_state.overlay_ptr = &pack;
   REQUIRE(overlay_editor_open());
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_ANIM_TRIGGER, value, sizeof(value)), "press"));
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_ANIM_MS, value, sizeof(value)), "200 ms"));
   REQUIRE(overlay_editor_bounds(14, true, &x, &y, &w, &h) && w > 0.089f && w < 0.091f);
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_DISPLAY, value, sizeof(value)),
            "secondary"));
   overlay_editor_close();
   REQUIRE(pack.editable_conf && overlay_editor_open());
   REQUIRE(overlay_editor_reset() && path_is_valid(saved));
   REQUIRE(!strcmp(settings.paths.path_overlay, OVERLAY_V2_BUILTIN_PATH));
   input_state.overlay_ptr = NULL;
   config_file_free(pack.editable_conf);
   overlay_editor_close();
   {
      unsigned pad;
      for (pad = 1; pad < ARRAY_SIZE(overlay_builtin_pads); pad++)
      {
         bool sms = !strcmp(overlay_builtin_pads[pad].path, "builtin:sms");
         strlcpy(settings.paths.path_overlay, overlay_builtin_pads[pad].path,
               sizeof(settings.paths.path_overlay));
         REQUIRE(overlay_editor_open() && overlay_editor_rotation_partner() == 1);
         REQUIRE(overlay_editor_select_page(1) && overlay_editor_rotation_partner() == 0);
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:control-panel"))
         {
            REQUIRE(overlay_editor_count() == 19 && overlay_editor_detents(4) == 12);
            REQUIRE(overlay_editor_track_light(8) && overlay_editor_track_light(10));
            REQUIRE(!overlay_editor_holds_position(8) && overlay_editor_holds_position(10));
            REQUIRE(overlay_editor_adjust(8, OVERLAY_EDIT_TRACK_LIGHT, 1));
            REQUIRE(!overlay_editor_track_light(8) && overlay_editor_track_light(10));
            REQUIRE(overlay_editor_undo() && overlay_editor_track_light(8));
            {
               char text[2954];
               struct editor_clip_control *panel;
               REQUIRE(overlay_editor_qr_write_page(text, sizeof(text), &qr_error));
               panel = overlay_editor_qr_read(text);
               REQUIRE(panel && overlay_editor_qr_insert(panel, 0, 0, &added));
               overlay_editor_qr_free(panel);
               REQUIRE(overlay_editor_track_light(8) && overlay_editor_holds_position(10));
               REQUIRE(overlay_editor_undo());
            }
         }
         else if (!strncmp(overlay_builtin_pads[pad].path, "builtin:one-handed-", 19))
         {
            unsigned page;
            REQUIRE(overlay_editor_page_count() == 8);
            for (page = 0; page < 8; page++)
            {
               REQUIRE(overlay_editor_select_page(page) && overlay_editor_rotation_partner() == (page ^ 1));
               REQUIRE(overlay_editor_count() == (page < 4 ? 25 : 29));
               REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_BINDING,
                           value, sizeof(value)), "overlay_next"));
            }
         }
         else if (!strcmp(overlay_builtin_pads[pad].path, "builtin:palm") ||
               !strcmp(overlay_builtin_pads[pad].path, "builtin:scummvm-mouse"))
         {
            static const char *const palm[] = { "overlay_next", "menu_toggle", "start",
               "up", "left", "r", "right", "down", "y", "x", "b", "a" };
            static const char *const mouse[] = { "overlay_next", "menu_toggle", "start", "select" };
            bool handheld = !strcmp(overlay_builtin_pads[pad].path, "builtin:palm");
            unsigned k, page;
            REQUIRE(overlay_editor_page_count() == 4);
            for (page = 0; page < 4; page++)
            {
               bool shown = (page < 2) == handheld;
               REQUIRE(overlay_editor_select_page(page) && overlay_editor_rotation_partner() == (page ^ 1));
               REQUIRE(overlay_editor_count() == (shown ? (handheld ? ARRAY_SIZE(palm) : ARRAY_SIZE(mouse)) : 1));
               REQUIRE(!strcmp(overlay_editor_value(0, OVERLAY_EDIT_SHAPE, value, sizeof(value)),
                           page < 2 ? "hotkey_hide" : "hotkey_show"));
               for (k = 0; k < overlay_editor_count(); k++)
                  REQUIRE(!strcmp(overlay_editor_value(k, OVERLAY_EDIT_BINDING,
                              value, sizeof(value)), handheld ? palm[k] : mouse[k]));
            }
         }
         else if (!strcmp(overlay_builtin_pads[pad].path, "builtin:flip-phone"))
         {
            static const char *const keys[] = {
               "select", "menu_toggle", "start", "x", "up", "a", "left", "l2",
               "right", "y", "down", "b", "l", "r2", "r"
            };
            unsigned k;
            REQUIRE(overlay_editor_count() == ARRAY_SIZE(keys));
            for (k = 0; k < ARRAY_SIZE(keys); k++)
               REQUIRE(!strcmp(overlay_editor_value(k, OVERLAY_EDIT_BINDING,
                           value, sizeof(value)), keys[k]));
         }
         else if (!strncmp(overlay_builtin_pads[pad].path, "builtin:leverless", 17))
         {
            static const char *const keys[] = {"left", "down", "right", "up",
                  "y", "x", "r", "l", "b", "a", "r2", "l2", "l3", "r3"};
            static const char *const compact[] = {"left", "down", "right", "up",
                  "y", "x", "r", "b", "a", "l"};
            unsigned k, count = overlay_builtin_pads[pad].face_count;
            const char *const *expected = count == ARRAY_SIZE(compact) ? compact : keys;
            REQUIRE(overlay_editor_count() == 3 + count && count <= ARRAY_SIZE(keys));
            for (k = 0; k < count; k++)
            {
               REQUIRE(overlay_editor_group_parent(3 + k) == 3 + k);
               REQUIRE(!strcmp(overlay_editor_value(3 + k, OVERLAY_EDIT_BINDING,
                           value, sizeof(value)), expected[k]));
            }
         }
         else
            REQUIRE(overlay_editor_count() == 5 + overlay_builtin_pads[pad].center_count +
               overlay_builtin_pads[pad].face_count +
               2 * overlay_builtin_pads[pad].sticks);
         {
            static const struct {
               const char *path;
               const char *binds;
               const char *shapes[6];
            } layouts[] = {
               { "builtin:loopy", "bayx", {"button_a", "button_b", "button_c", "button_d"} },
               { "builtin:game-master", "ba", {"button_a", "button_b"} },
               { "builtin:cave-story", "baxylr", {"button_z", "button_x", "label_W",
                     "label_Y", "label_A", "label_S"} },
               { "builtin:neogeo", "bayx", {"button_a", "button_b", "button_c", "button_d"} },
               { "builtin:pcfx", "ybaxlr", {"button_iii", "button_ii", "button_i",
                     "button_iv", "button_v", "button_vi"} },
               { "builtin:3do", "ybalr", {"button_a", "button_b", "button_c", "button_l", "button_r"} },
               { "builtin:gp32", "balr", {"button_b", "button_a", "button_l", "button_r"} }
            };
            unsigned j;
            for (j = 0; j < ARRAY_SIZE(layouts); j++)
               if (!strcmp(overlay_builtin_pads[pad].path, layouts[j].path))
               {
                  unsigned k;
                  for (k = 0; layouts[j].binds[k]; k++)
                  {
                     const char *bind = overlay_editor_value(8 + k, OVERLAY_EDIT_BINDING, value, sizeof(value));
                     REQUIRE(bind[0] == layouts[j].binds[k] && !bind[1]);
                     REQUIRE(!strcmp(overlay_editor_value(8 + k, OVERLAY_EDIT_SHAPE,
                                 value, sizeof(value)), layouts[j].shapes[k]));
                  }
               }
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:arcade-racing") ||
               !strcmp(overlay_builtin_pads[pad].path, "builtin:arcade-racing-manual") ||
               !strcmp(overlay_builtin_pads[pad].path, "builtin:arcade-racing-rally") ||
               !strcmp(overlay_builtin_pads[pad].path, "builtin:arcade-racing-bike"))
         {
            struct editor_clip_control *page;
            bool bike = !strcmp(overlay_builtin_pads[pad].path, "builtin:arcade-racing-bike");
            if (bike)
            {
               REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "handlebar"));
               REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_THROTTLE"));
            }
            if (!strcmp(overlay_builtin_pads[pad].path, "builtin:arcade-racing-rally"))
            {
               REQUIRE(overlay_editor_count() == 17);
               REQUIRE(!strcmp(overlay_editor_value(16, OVERLAY_EDIT_BINDING, value, sizeof(value)), "x"));
               REQUIRE(!strcmp(overlay_editor_value(16, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_HANDBRAKE"));
            }
            if (overlay_editor_count() >= 16)
            {
               REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l"));
               REQUIRE(!strcmp(overlay_editor_value(15, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r"));
               REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_GEAR_DOWN"));
               REQUIRE(!strcmp(overlay_editor_value(15, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_GEAR_UP"));
            }
            REQUIRE(overlay_editor_group_parent(11) == 10);
            REQUIRE(!overlay_editor_can_adjust(8, OVERLAY_EDIT_DIGITAL_THRESHOLD));
            REQUIRE(overlay_editor_adjust(12, OVERLAY_EDIT_DIGITAL_THRESHOLD, -1));
            REQUIRE(!overlay_editor_can_adjust(10, OVERLAY_EDIT_DEPTH));
            REQUIRE(!overlay_editor_can_adjust(12, OVERLAY_EDIT_SLIDE));
            REQUIRE(overlay_editor_adjust(12, OVERLAY_EDIT_DETENT, 1));
            REQUIRE(overlay_editor_adjust(8, OVERLAY_EDIT_SLIDE, 1));
            REQUIRE(overlay_editor_adjust(8, OVERLAY_EDIT_DEPTH, 1));
            {
               unsigned depth, threshold, digital;
               float dx, dy, x, y, w, h;
               overlay_editor_pedal_offset(8, &dx, &dy);
               REQUIRE(!dx && !dy);
               REQUIRE(overlay_editor_bounds(12, false, &x, &y, &w, &h));
               overlay_editor_pedal_offset(12, &dx, &dy);
               REQUIRE(!dx && dy == -0.25f * h);
               overlay_editor_feel(8, &depth, &threshold, &digital);
               REQUIRE(!digital);
               REQUIRE(depth == 5 && threshold == 20);
               overlay_editor_feel(12, &depth, &threshold, &digital);
               REQUIRE(digital == 100);
               REQUIRE(depth == 0 && threshold == 20);
            }
            REQUIRE(!strcmp(overlay_editor_value(8, OVERLAY_EDIT_DEPTH, value, sizeof(value)), "5%"));
            REQUIRE(overlay_editor_undo() && overlay_editor_redo());
            REQUIRE(overlay_editor_qr_write_page(page_text, sizeof(page_text), &qr_error));
            REQUIRE(strstr(page_text, "\t\\100"));
            REQUIRE(strstr(page_text, "\tZ5") && strstr(page_text, "\t[20"));
            REQUIRE(strstr(page_text, bike ? "\tY35" : "\tY125") && strstr(page_text, "analog_l2,") && strstr(page_text, "analog_r2,")
                  && strstr(page_text, "\tXhorizontal") && strstr(page_text, "\tXvertical_invert"));
            page = overlay_editor_qr_read(page_text);
            REQUIRE(page);
            overlay_editor_qr_free(page);
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:wswan") ||
               !strcmp(overlay_builtin_pads[pad].path, "builtin:virtual-boy"))
         {
            unsigned k, secondary = 5 + overlay_builtin_pads[pad].center_count;
            for (k = 1; k <= 4; k++)
            {
               REQUIRE(overlay_editor_group_parent(k) == 0);
               REQUIRE(overlay_editor_group_parent(secondary + k) == secondary);
            }
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:pokemini"))
         {
            REQUIRE(!strcmp(overlay_editor_value(5, OVERLAY_EDIT_BINDING, value, sizeof(value)), "start"));
            REQUIRE(!strcmp(overlay_editor_value(6, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l"));
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:2600"))
         {
            static const char *const binds[] = {"l3", "r3", "l", "r", "l2", "r2", "b", "y", "a"};
            unsigned k;
            for (k = 0; k < ARRAY_SIZE(binds); k++)
               REQUIRE(!strcmp(overlay_editor_value(8 + k, OVERLAY_EDIT_BINDING, value, sizeof(value)), binds[k]));
            REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_RIGHT_DOWN"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:7800"))
         {
            REQUIRE(!strcmp(overlay_editor_value(6, OVERLAY_EDIT_BINDING, value, sizeof(value)), "start"));
            REQUIRE(!strcmp(overlay_editor_value(7, OVERLAY_EDIT_BINDING, value, sizeof(value)), "x"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:vectrex"))
         {
            static const char *const binds[] = {"a", "b", "x", "y"};
            unsigned k;
            for (k = 0; k < ARRAY_SIZE(binds); k++)
               REQUIRE(!strcmp(overlay_editor_value(6 + k, OVERLAY_EDIT_BINDING, value, sizeof(value)), binds[k]));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:gamecube"))
         {
            static const char *const binds[] = {"a", "b", "x", "y", "l3", "r3", "l2", "r2", "r"};
            unsigned k;
            for (k = 0; k < ARRAY_SIZE(binds); k++)
               REQUIRE(!strcmp(overlay_editor_value(7 + k, OVERLAY_EDIT_BINDING, value, sizeof(value)), binds[k]));
            REQUIRE(!strcmp(overlay_editor_value(19, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_c"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:ds"))
         {
            REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r2|r3"));
            REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_screens"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:3ds"))
         {
            REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l2"));
            REQUIRE(!strcmp(overlay_editor_value(15, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r2"));
            REQUIRE(!strcmp(overlay_editor_value(19, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_c"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:n64"))
         {
            static const char *const binds[] = {"b", "y", "r2|a", "r2|b", "r2|x", "r2|y", "l", "r", "l2"};
            unsigned k;
            for (k = 0; k < ARRAY_SIZE(binds); k++)
               REQUIRE(!strcmp(overlay_editor_value(7 + k, OVERLAY_EDIT_BINDING, value, sizeof(value)), binds[k]));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:dreamcast"))
         {
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_a"));
            REQUIRE(!strcmp(overlay_editor_value(12, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l2"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:saturn"))
         {
            REQUIRE(!strcmp(overlay_editor_value(9, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r"));
            REQUIRE(!strcmp(overlay_editor_value(12, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:psp"))
         {
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_cross"));
            REQUIRE(!strcmp(overlay_editor_value(12, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:ngp"))
         {
            REQUIRE(!strcmp(overlay_editor_value(7, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_a"));
            REQUIRE(!strcmp(overlay_editor_value(7, OVERLAY_EDIT_BINDING, value, sizeof(value)), "b"));
            REQUIRE(!strcmp(overlay_editor_value(8, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_b"));
            REQUIRE(!strcmp(overlay_editor_value(8, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:pce"))
         {
            REQUIRE(!strcmp(overlay_editor_value(8, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_ii"));
            REQUIRE(!strcmp(overlay_editor_value(9, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_i"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:lynx"))
         {
            REQUIRE(!strcmp(overlay_editor_value(5, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l"));
            REQUIRE(!strcmp(overlay_editor_value(6, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r"));
         }
         if (sms)
         {
            REQUIRE(!strcmp(overlay_editor_value(5, OVERLAY_EDIT_BINDING, value, sizeof(value)), "start"));
            REQUIRE(!strcmp(overlay_editor_value(7, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_1"));
            REQUIRE(!strcmp(overlay_editor_value(8, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:gba"))
         {
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_BINDING, value, sizeof(value)), "l"));
            REQUIRE(!strcmp(overlay_editor_value(11, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:genesis"))
         {
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_c"));
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
            REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_z"));
            REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:jaguar"))
         {
            static const char *const keys[] = {
               "y", "b", "a", "retrok_num1", "retrok_num2", "retrok_num3",
               "retrok_num4", "retrok_num5", "retrok_num6", "retrok_num7",
               "retrok_num8", "retrok_num9", "retrok_minus", "retrok_num0", "retrok_equals"
            };
            unsigned k;
            for (k = 0; k < ARRAY_SIZE(keys); k++)
               REQUIRE(!strcmp(overlay_editor_value(8 + k, OVERLAY_EDIT_BINDING,
                           value, sizeof(value)), keys[k]));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:computer"))
         {
            REQUIRE(!strcmp(overlay_editor_value(8, OVERLAY_EDIT_BINDING, value, sizeof(value)), "osk_toggle"));
            REQUIRE(!strcmp(overlay_editor_value(9, OVERLAY_EDIT_BINDING, value, sizeof(value)), "hold_fast_forward"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:wii"))
         {
            REQUIRE(!strcmp(overlay_editor_value(12, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r2"));
            REQUIRE(!strcmp(overlay_editor_value(12, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_SHAKE"));
            REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_BINDING, value, sizeof(value)), "r3"));
            REQUIRE(!strcmp(overlay_editor_value(13, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "label_HOME"));
         }
         if (!strcmp(overlay_builtin_pads[pad].path, "builtin:playstation"))
         {
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_cross"));
            REQUIRE(!strcmp(overlay_editor_value(10, OVERLAY_EDIT_BINDING, value, sizeof(value)), "b"));
            REQUIRE(!strcmp(overlay_editor_value(11, OVERLAY_EDIT_SHAPE, value, sizeof(value)), "button_circle"));
            REQUIRE(!strcmp(overlay_editor_value(11, OVERLAY_EDIT_BINDING, value, sizeof(value)), "a"));
         }
         overlay_editor_close();
      }
      strlcpy(settings.paths.path_overlay, OVERLAY_V2_BUILTIN_PATH,
            sizeof(settings.paths.path_overlay));
   }
   REQUIRE(overlay_editor_open() && overlay_editor_select_page(0));
   REQUIRE(overlay_editor_select_page(overlay_editor_rotation_partner()));
   REQUIRE(overlay_editor_duplicate_pair() && overlay_editor_page_index() == 12);
   REQUIRE(overlay_editor_aspect() < 1 && overlay_editor_rotation_partner() == 13);
   REQUIRE(overlay_editor_fit_page() && overlay_editor_page_index() == 14);
   REQUIRE(overlay_editor_bounds(1, true, &x, &y, &w, &h));
   REQUIRE(overlay_editor_pair_rotation(12));
   REQUIRE(overlay_editor_choose_shape(1, "rounded-rect"));
   REQUIRE(overlay_editor_adjust(1, OVERLAY_EDIT_RADIUS, -1));
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_KNOB, 0.3f, 0.6f, &added));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_TURN_LIMIT, -1));
   REQUIRE(strstr(overlay_editor_art(added - 1), "@shape/dial-130-12/"));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_DETENTS, 1));
   REQUIRE(strstr(overlay_editor_art(added - 1), "@shape/dial-130-2/"));
   REQUIRE(overlay_editor_undo() && !overlay_editor_detents(added));
   REQUIRE(strstr(overlay_editor_art(added - 1), "@shape/dial-130-12/"));
   REQUIRE(overlay_editor_redo());
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_ANALOG_OUTPUT, 1));
   REQUIRE(overlay_editor_can_adjust(added, OVERLAY_EDIT_HOLD_POSITION));
   REQUIRE(overlay_editor_add_control_at(OVERLAY_EDITOR_FADER_V, 0.8f, 0.5f, &added));
   REQUIRE(!overlay_editor_can_adjust(added, OVERLAY_EDIT_TURN_LIMIT));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_ANALOG_OUTPUT, -1));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_TRACK_WIDTH, 1));
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_HOLD_POSITION, 1));
   REQUIRE(overlay_editor_undo() && overlay_editor_redo());
   REQUIRE(overlay_editor_name_layer_group(added, "Throttle"));
   REQUIRE(overlay_editor_rename_layer(added, "Slider"));
   ticks = activated;
   REQUIRE(overlay_editor_save());
   for (n = 0; activated == ticks && n < 1000; n++)
      task_queue_check();
   REQUIRE(activated > ticks);
   overlay_editor_close();
   REQUIRE(!overlay_editor_open() && overlay_editor_loading());
   for (ticks = 0; overlay_editor_loading() && ticks < 1000; ticks++)
      task_queue_check();
   REQUIRE(overlay_editor_open() && overlay_editor_page_count() == 15);
   REQUIRE(overlay_editor_select_page(12) && overlay_editor_rotation_partner() == 14);
   REQUIRE(overlay_editor_select_page(14) && overlay_editor_rotation_partner() == 12);
   REQUIRE(!strcmp(overlay_editor_value(added - 2, OVERLAY_EDIT_ANALOG_OUTPUT, value, sizeof(value)), "Right X"));
   REQUIRE(!strcmp(overlay_editor_value(added - 2, OVERLAY_EDIT_TURN_LIMIT, value, sizeof(value)), "130 deg"));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_ANALOG_OUTPUT, value, sizeof(value)), "L2"));
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_HOLD_POSITION, value, sizeof(value)), "On"));
   REQUIRE(overlay_editor_detents(added - 2) == 2);
   REQUIRE(!strcmp(overlay_editor_value(added, OVERLAY_EDIT_TRACK_WIDTH, value, sizeof(value)), "125%"));
   REQUIRE(strstr(overlay_editor_art(added - 2), "@shape/knob/"));
   REQUIRE(strstr(overlay_editor_art(added), "@shape/fader-v/"));
   REQUIRE(overlay_editor_group_parent(added) == added - 1);
   REQUIRE(!strcmp(overlay_editor_layer_group_name(added - 1), "Throttle"));
   REQUIRE(!strcmp(overlay_editor_name(added), "Slider"));
   overlay_editor_pedal_offset(added, &dx, &dy);
   REQUIRE(dx == 0 && dy < -0.19f);
   REQUIRE(!strcmp(overlay_editor_value(1, OVERLAY_EDIT_RADIUS, value, sizeof(value)), "25%"));
   REQUIRE(overlay_editor_clear_rotation());
   REQUIRE(overlay_editor_select_page(12) && overlay_editor_rotation_partner() == 13);
   REQUIRE(overlay_editor_select_page(13) && overlay_editor_rotation_partner() == 12);
   REQUIRE(overlay_editor_select_page(14) && overlay_editor_aspect() > 1);
   REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
   REQUIRE(x == dx && y == dy && w == dw && h == dh);
   overlay_editor_close();
   task_queue_deinit();
   return true;
}

/* Every setting an editor row shows, with the art and the place */
static void editor_state(char *out, size_t size)
{
   size_t len = 0;
   unsigned page, i, prop;
   for (page = 0; page < overlay_editor_page_count(); page++)
   {
      if (!overlay_editor_select_page(page))
         continue;
      len += snprintf(out + len, size - len, "page %u %s %f %u\n", page,
            overlay_editor_page_name(), overlay_editor_aspect(),
            overlay_editor_rotation_partner());
      for (i = 0; i < overlay_editor_count(); i++)
      {
         float x = 0, y = 0, w = 0, h = 0;
         overlay_editor_bounds(i, false, &x, &y, &w, &h);
         len += snprintf(out + len, size - len, "%u.%u %s %s %.7f %.7f %.7f %.7f %u",
               page, i, overlay_editor_name(i), overlay_editor_art(i),
               x, y, w, h, overlay_editor_group_parent(i));
         for (prop = 0; prop <= OVERLAY_EDIT_GRIP_BUTTON; prop++)
         {
            char value[128];
            const char *v = overlay_editor_value(i,
                  (enum overlay_editor_property)prop, value, sizeof(value));
            len += snprintf(out + len, size - len, " %u=%s", prop, v ? v : "-");
         }
         len += snprintf(out + len, size - len, "\n");
      }
   }
}

static bool editor_wait(unsigned was)
{
   unsigned n;
   for (n = 0; (activated == was || overlay_editor_busy()) && n < 100000; n++)
      task_queue_check();
   return activated != was;
}

/* Change everything, save, load and compare, for each built-in pad */
bool overlay_editor_round_trip(const char *dir)
{
   enum { STATE = 8 << 20 };
   char *a = (char*)malloc(STATE);
   char *b = (char*)malloc(STATE);
   unsigned pad, changed = 0;
   bool ok = a && b;
   strlcpy(settings.paths.directory_overlay, dir, sizeof(settings.paths.directory_overlay));
   task_queue_init(false, NULL);
   for (pad = 0; ok && pad < sizeof(overlay_builtin_pads) / sizeof(overlay_builtin_pads[0]); pad++)
   {
      unsigned page, i, prop, was, n;
      strlcpy(settings.paths.path_overlay, overlay_builtin_pads[pad].path,
            sizeof(settings.paths.path_overlay));
      REQUIRE(overlay_editor_open());
      for (page = 0; page < overlay_editor_page_count(); page++)
      {
         REQUIRE(overlay_editor_select_page(page));
         if (page == 1)
         {
            unsigned kind, added;
            for (kind = OVERLAY_EDITOR_KNOB; kind <= OVERLAY_EDITOR_TWINS; kind++)
               overlay_editor_add_control_at((enum overlay_editor_control)kind,
                     0.1f + 0.07f * kind, 0.5f, &added);
            overlay_editor_add_led_at(0.5f, 0.2f, &added);
         }
         for (i = 0; i < overlay_editor_count(); i++)
            for (prop = 0; prop <= OVERLAY_EDIT_GRIP_BUTTON; prop++)
            {
               int delta = ((i + prop + page) & 1) ? 1 : -1;
               if (!overlay_editor_can_adjust(i, (enum overlay_editor_property)prop))
                  continue;
               if (     overlay_editor_adjust(i, (enum overlay_editor_property)prop, delta)
                     || overlay_editor_adjust(i, (enum overlay_editor_property)prop, -delta))
                  changed++;
            }
      }
      editor_state(a, STATE);
      was = activated;
      REQUIRE(overlay_editor_save() && editor_wait(was));
      overlay_editor_close();
      if (!overlay_editor_open())
         for (n = 0; overlay_editor_loading() && n < 100000; n++)
            task_queue_check();
      REQUIRE(overlay_editor_open());
      editor_state(b, STATE);
      if (strcmp(a, b))
      {
         size_t at = 0, line;
         while (a[at] && a[at] == b[at])
            at++;
         for (line = at; line && a[line - 1] != '\n'; line--);
         fprintf(stderr, "%s differs after a save:\n had %.*s\n got %.*s\n",
               overlay_builtin_pads[pad].path, (int)strcspn(a + line, "\n"), a + line,
               (int)strcspn(b + line, "\n"), b + line);
         ok = false;
      }
      overlay_editor_close();
   }
   printf("[%s] editor round trip, %u changes in %u pads\n", ok ? "pass" : "FAIL", changed, pad);
   free(a);
   free(b);
   task_queue_deinit();
   return ok;
}

/* A preset whose controls come from a file it includes: a value that is
 * changed, and one that is taken away, are so after a load as well */
bool overlay_editor_include(const char *dir)
{
   unsigned i, n, was;
   char path[PATH_MAX_LENGTH], base[PATH_MAX_LENGTH], value[64];
   char had[4][64], led[64];
   FILE *f;
   fill_pathname_join(base, dir, "inc-base.cfg", sizeof(base));
   fill_pathname_join(path, dir, "inc.cfg", sizeof(path));
   REQUIRE((f = fopen(base, "wb")) != NULL);
   fputs("overlay_format_version = 2\noverlays = 1\n"
         "overlay0_name = \"p\"\noverlay0_normalized = true\noverlay0_descs = 3\n"
         "overlay0_aspect_ratio = 1.5\n", f);
   fputs("overlay0_desc0_movable = true\noverlay0_desc0_led = 3\n", f);
   for (i = 0; i < 3; i++)
      fprintf(f, "overlay0_desc%u = \"%c,0.%u,0.5,radial,0.1,0.1\"\n"
            "overlay0_desc%u_overlay = \"@shape/circle/%u82828ff/c0c0c0ff/4\"\n"
            "overlay0_desc%u_alpha_mod = 0.5\n"
            "overlay0_desc%u_anim = \"press\"\n",
            i, "abx"[i], 2 + i * 2, i, i + 1, i, i);
   fclose(f);
   REQUIRE((f = fopen(path, "wb")) != NULL);
   fputs("#include \"inc-base.cfg\"\n", f);
   fclose(f);
   strlcpy(settings.paths.directory_overlay, dir, sizeof(settings.paths.directory_overlay));
   strlcpy(settings.paths.path_overlay, path, sizeof(settings.paths.path_overlay));
   task_queue_init(false, NULL);
   if (!overlay_editor_open())
      for (n = 0; overlay_editor_loading() && n < 1000; n++)
         task_queue_check();
   REQUIRE(overlay_editor_open() && overlay_editor_count() == 3);
   REQUIRE(overlay_editor_choose_color(1, OVERLAY_EDIT_FILL, 0x11223344u));
   REQUIRE(overlay_editor_place(2, 0.7f, 0.8f));
   REQUIRE(overlay_editor_remove(0) && overlay_editor_count() == 2);
   for (i = 0; i < 2; i++)
   {
      strlcpy(had[i], overlay_editor_value(i, OVERLAY_EDIT_BINDING, value, sizeof(value)), sizeof(had[i]));
      strlcpy(had[2 + i], overlay_editor_value(i, OVERLAY_EDIT_Y, value, sizeof(value)), sizeof(had[i]));
   }
   strlcpy(led, overlay_editor_value(0, OVERLAY_EDIT_LED, value, sizeof(value)), sizeof(led));
   was = activated;
   REQUIRE(overlay_editor_save() && editor_wait(was));
   REQUIRE(!overlay_editor_save_as("../outside"));
   REQUIRE(!overlay_editor_save_as("bad\\name"));
   REQUIRE(!overlay_editor_save_as(".cfg"));
   /* The copy belongs beside its artwork. Point the library at a regular
    * file so registration fails independently of the preset write. */
   strlcpy(settings.paths.directory_overlay, base, sizeof(settings.paths.directory_overlay));
   was = activated;
   REQUIRE(overlay_editor_save_as("Recovered") && editor_wait(was));
   REQUIRE(!strcmp(path_basename(config_overlay_path()), "Recovered.cfg"));
   REQUIRE(path_is_valid(config_overlay_path()));
   strlcpy(settings.paths.directory_overlay, dir, sizeof(settings.paths.directory_overlay));
   REQUIRE(!overlay_editor_manage(config_overlay_path(), "Unlisted"));
   was = activated;
   REQUIRE(overlay_editor_save() && editor_wait(was));
   {
      struct string_list *layouts = overlay_editor_layouts();
      REQUIRE(layouts && layouts->size && !strcmp(layouts->elems[0].data, config_overlay_path()));
      string_list_free(layouts);
   }
   was = activated;
   REQUIRE(overlay_editor_save_as("My Layout.cfg") && editor_wait(was));
   REQUIRE(!strcmp(path_basename(config_overlay_path()), "My Layout.cfg"));
   REQUIRE(path_is_valid(path));
   was = activated;
   REQUIRE(overlay_editor_save_as("My Layout") && editor_wait(was));
   REQUIRE(!strcmp(path_basename(config_overlay_path()), "My Layout-2.cfg"));
   {
      struct string_list *layouts = overlay_editor_layouts();
      REQUIRE(layouts && layouts->size >= 2);
      REQUIRE(!strcmp(layouts->elems[0].data, config_overlay_path()));
      REQUIRE(!strcmp(path_basename(layouts->elems[1].data), "My Layout.cfg"));
      string_list_free(layouts);
   }
   overlay_editor_close();
   if (!overlay_editor_open())
      for (n = 0; overlay_editor_loading() && n < 1000; n++)
         task_queue_check();
   REQUIRE(overlay_editor_open());
   REQUIRE(overlay_editor_count() == 2);
   REQUIRE(strstr(overlay_editor_art(0), "/11223344/"));
   REQUIRE(!strcmp(led, overlay_editor_value(0, OVERLAY_EDIT_LED, value, sizeof(value))));
   for (i = 0; i < 2; i++)
   {
      REQUIRE(!strcmp(had[i], overlay_editor_value(i, OVERLAY_EDIT_BINDING, value, sizeof(value))));
      REQUIRE(!strcmp(had[2 + i], overlay_editor_value(i, OVERLAY_EDIT_Y, value, sizeof(value))));
   }
   {
      bool pair[2] = {true, true};
      REQUIRE(overlay_editor_store_group(1, 0, pair, 2, true));
      REQUIRE(overlay_editor_store_group(8, 0, pair, 2, true));
      REQUIRE(overlay_editor_rename_group(8, "Arcade"));
      REQUIRE(!overlay_editor_rename_group(8, "bad\nname"));
      REQUIRE(!overlay_editor_rename_group(9, "Invalid"));
   }
   overlay_editor_close();
   strlcpy(path, config_overlay_path(), sizeof(path));
   REQUIRE(!overlay_editor_manage(path, "My Layout"));
   REQUIRE(!overlay_editor_manage(path, "../bad"));
   REQUIRE(!overlay_editor_manage(base, NULL));
   /* The file browser and library can spell the same Windows path
    * with different directory separators. */
   {
      char browser[PATH_MAX_LENGTH];
      REQUIRE(!overlay_editor_path_equal("pads.zip#abc/d.cfg", "pads.zip#abc\\d.cfg"));
      REQUIRE(!overlay_editor_path_equal("pads/A.cfg", "pads/a.cfg"));
      strlcpy(browser, path, sizeof(browser));
#ifdef _WIN32
      REQUIRE(overlay_editor_path_equal("pads#1/a.cfg", "pads#1\\a.cfg"));
      {
         size_t pos = path_basename(browser) - browser;
         REQUIRE(pos > 0);
         browser[pos - 1] = browser[pos - 1] == '/' ? '\\' : '/';
      }
#else
      REQUIRE(!overlay_editor_path_equal("pads/a.cfg", "pads\\a.cfg"));
#endif
      REQUIRE(overlay_assignment_set(OVERLAY_ASSIGN_GAME, "/a/demo.rom", browser));
   }
   REQUIRE(overlay_assignment_set(OVERLAY_ASSIGN_GAME, "/b/demo.rom", "builtin:snes"));
   REQUIRE(overlay_assignment_set(OVERLAY_ASSIGN_CORE, "demo", path));
   REQUIRE(overlay_assignment_set(OVERLAY_ASSIGN_SYSTEM, "demo", "builtin:nes"));
   REQUIRE(overlay_editor_manage(path, "Renamed"));
   REQUIRE(!path_is_valid(path));
   strlcpy(path, config_overlay_path(), sizeof(path));
   REQUIRE(!strcmp(path_basename(path), "Renamed.cfg"));
   {
      config_file_t *rules;
      char *game = overlay_assignment_key(OVERLAY_ASSIGN_GAME, "/a/demo.rom");
      char *other = overlay_assignment_key(OVERLAY_ASSIGN_GAME, "/b/demo.rom");
      char *core = overlay_assignment_key(OVERLAY_ASSIGN_CORE, "demo");
      char *system = overlay_assignment_key(OVERLAY_ASSIGN_SYSTEM, "demo");
      REQUIRE(overlay_assignment_file(base) && (rules = config_file_new(base)));
      REQUIRE(!strcmp(config_get_entry(rules, game)->value, path));
      REQUIRE(!strcmp(config_get_entry(rules, core)->value, path));
      REQUIRE(!strcmp(config_get_entry(rules, other)->value, "builtin:snes"));
      REQUIRE(!strcmp(config_get_entry(rules, system)->value, "builtin:nes"));
      config_file_free(rules);
      REQUIRE(overlay_assignment_set(OVERLAY_ASSIGN_GAME, "/b/demo.rom", NULL));
      REQUIRE((rules = config_file_new(base)) && !config_get_entry(rules, other));
      config_file_free(rules);
      free(game);
      free(other);
      free(core);
      free(system);
   }
   REQUIRE(overlay_editor_target("builtin:blank", true));
   REQUIRE(overlay_editor_open() && overlay_editor_draft());
   {
      struct overlay_group_preview preview;
      REQUIRE(overlay_editor_group_preview(8, &preview) && preview.count == 2);
      REQUIRE(!strcmp(preview.name, "Arcade"));
      REQUIRE(preview.bounds[0][0] >= 0 && preview.bounds[0][0] <= 1);
      REQUIRE(!overlay_editor_group_preview(9, &preview));
      REQUIRE(overlay_editor_group_preview(8, &preview) && *preview.art[0]);
      REQUIRE(!overlay_editor_transfer_group(8, 8, false));
      REQUIRE(!overlay_editor_transfer_group(8, 1, true));
      REQUIRE(overlay_editor_transfer_group(8, 7, true));
      REQUIRE(overlay_editor_group_preview(7, &preview) && !strcmp(preview.name, "Arcade"));
      REQUIRE(overlay_editor_rename_group(7, "Twin"));
      REQUIRE(overlay_editor_transfer_group(7, 8, false));
      REQUIRE(overlay_editor_group_preview(8, &preview) && !strcmp(preview.name, "Twin"));
      REQUIRE(overlay_editor_group_preview(7, &preview) && !strcmp(preview.name, "Arcade"));
      REQUIRE(overlay_editor_transfer_group(7, 6, false));
      REQUIRE(!overlay_editor_group_exists(7));
      REQUIRE(overlay_editor_group_preview(6, &preview) && !strcmp(preview.name, "Arcade"));
      REQUIRE(overlay_editor_delete_group(6) && !overlay_editor_group_exists(6));
      REQUIRE(!overlay_editor_delete_group(6));
      REQUIRE(overlay_editor_delete_group(8));
   }
   REQUIRE(overlay_editor_insert_group(1, 0.5f, 0.5f, &i) && !i);
   REQUIRE(overlay_editor_count() == 2 && strstr(overlay_editor_art(0), "/11223344/"));
   REQUIRE(!strcmp(had[1], overlay_editor_value(1, OVERLAY_EDIT_BINDING, value, sizeof(value))));
   REQUIRE(overlay_editor_undo());
   REQUIRE(!overlay_editor_count() && overlay_editor_add(&i));
   REQUIRE(!overlay_editor_save() && !strcmp(path, config_overlay_path()));
   REQUIRE(overlay_editor_fit_page() && overlay_editor_aspect() < 1);
   REQUIRE(overlay_editor_rotation_partner() == 0);
   REQUIRE(overlay_editor_undo() && overlay_editor_page_count() == 1);
   REQUIRE(!overlay_editor_has_rotation_override());
   REQUIRE(overlay_editor_redo() && overlay_editor_rotation_partner() == 0);
   {
      float x, y, w, h, new_x;
      REQUIRE(overlay_editor_bounds(0, true, &x, &y, &w, &h));
      REQUIRE(overlay_editor_adjust(0, OVERLAY_EDIT_X, 1));
      REQUIRE(overlay_editor_bounds(0, true, &new_x, &y, &w, &h) && new_x != x);
      REQUIRE(overlay_editor_select_page(0) && overlay_editor_rotation_partner() == 1);
      REQUIRE(overlay_editor_bounds(0, true, &new_x, &y, &w, &h) && fabs(new_x - x) < 0.00001);
   }
   was = activated;
   REQUIRE(overlay_editor_save_as("New Layout") && editor_wait(was));
   REQUIRE(!overlay_editor_draft() && overlay_editor_open() && overlay_editor_count() == 1);
   REQUIRE(overlay_editor_target(NULL, false));
   if (!overlay_editor_open())
      for (n = 0; overlay_editor_loading() && n < 1000; n++)
         task_queue_check();
   REQUIRE(overlay_editor_open() && overlay_editor_page_count() == 2);
   REQUIRE(overlay_editor_select_page(0) && overlay_editor_rotation_partner() == 1);
   REQUIRE(overlay_editor_select_page(1) && overlay_editor_rotation_partner() == 0);
   overlay_editor_close();
   REQUIRE(overlay_editor_manage(path, NULL) && !path_is_valid(path));
   REQUIRE(!overlay_editor_manage(path, NULL));
   {
      char *core = overlay_assignment_key(OVERLAY_ASSIGN_CORE, "demo");
      config_file_t *rules = config_file_new(base);
      REQUIRE(rules && !config_get_entry(rules, core));
      config_file_free(rules);
      free(core);
   }
   REQUIRE(path_is_valid(config_overlay_path()));
   task_queue_deinit();
   return true;
}
