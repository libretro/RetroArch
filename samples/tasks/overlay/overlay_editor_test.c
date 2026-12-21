#include <stdio.h>
#include <string.h>
#include <compat/strl.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <queues/task_queue.h>

#include "../../../input/overlay_editor.h"
#include "../../../input/overlay_v2_builtin.h"
#include "../../../input/input_driver.h"
#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../paths.h"

/* Stand in for the frontend; use the real editor, CFG writer and task queue. */
static input_driver_state_t input_state;
static settings_t settings;
static unsigned activated;

input_driver_state_t *input_state_get_ptr(void) { return &input_state; }
settings_t *config_get_ptr(void) { return &settings; }
const char *path_get(enum rarch_path_type type) { return ""; }
void retroarch_override_setting_set(enum rarch_override_setting type, void *arg) { }
void input_overlay_reload_preset(void) { activated++; }

#define REQUIRE(expr) do { if (!(expr)) { \
   fprintf(stderr, "editor check at %u: %s\n", (unsigned)__LINE__, #expr); \
   return false; } } while (0)

bool overlay_editor_test(const char *dir)
{
   struct input_overlay pack;
   float x, y, w, h, dx, dy, dw, dh;
   unsigned n, added, ticks;
   char saved[PATH_MAX_LENGTH], value[64];
   config_file_t *saved_doc;
   memset(&pack, 0, sizeof(pack));
   strlcpy(settings.paths.directory_overlay, dir, sizeof(settings.paths.directory_overlay));
   REQUIRE(overlay_editor_open());
   REQUIRE(!strcmp(overlay_editor_page_name(), "landscape-digital"));
   n = overlay_editor_count();
   REQUIRE(n > 14 && overlay_editor_bounds(0, true, &x, &y, &w, &h));
   REQUIRE(overlay_editor_bounds(1, true, &dx, &dy, &dw, &dh));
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
   REQUIRE(overlay_editor_add(&added) && added == n);
   REQUIRE(overlay_editor_adjust(added, OVERLAY_EDIT_SHAPE, 1));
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
      REQUIRE(overlay_editor_paste(1.0f, 0.5f, &added) && added == n + 1);
      REQUIRE(overlay_editor_count() == n + 4);
      REQUIRE(overlay_editor_group_parent(added + 1) == added);
      REQUIRE(overlay_editor_group_parent(added + 2) == added + 2);
      REQUIRE(overlay_editor_bounds(added + 2, false, &x, &y, &w, &h) && x == 1.0f);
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
   REQUIRE(overlay_editor_discard() && overlay_editor_count() == n);
   REQUIRE(overlay_editor_resize(14, 0.09f, 0.12f));
   REQUIRE(overlay_editor_bounds(14, false, &x, &y, &w, &h) && w < 0.04f);
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_DISPLAY, 1));
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_ANIM_TRIGGER, 1));
   REQUIRE(overlay_editor_adjust(14, OVERLAY_EDIT_ANIM_MS, 1));
   task_queue_init(false, NULL);
   REQUIRE(overlay_editor_save());
   REQUIRE(!overlay_editor_open());
   for (ticks = 0; !activated && ticks < 1000; ticks++)
      task_queue_check();
   REQUIRE(activated == 1);
   strlcpy(saved, settings.paths.path_overlay, sizeof(saved));
   REQUIRE(path_is_valid(saved));
   saved_doc = config_file_new_from_path_to_string(saved);
   REQUIRE(saved_doc);
   overlay_editor_close();
   REQUIRE(!overlay_editor_open() && overlay_editor_loading());
   for (ticks = 0; overlay_editor_loading() && ticks < 1000; ticks++)
      task_queue_check();
   REQUIRE(overlay_editor_open() && !strcmp(overlay_editor_source(), saved));
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_ANIM_TRIGGER, value, sizeof(value)), "press"));
   overlay_editor_close();
   pack.path = saved;
   pack.editable_conf = saved_doc;
   input_state.overlay_ptr = &pack;
   REQUIRE(overlay_editor_open());
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_ANIM_TRIGGER, value, sizeof(value)), "press"));
   REQUIRE(!strcmp(overlay_editor_value(14, OVERLAY_EDIT_ANIM_MS, value, sizeof(value)), "175 ms"));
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
   task_queue_deinit();
   return true;
}
