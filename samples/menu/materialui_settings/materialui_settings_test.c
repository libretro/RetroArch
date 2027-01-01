/* Exercise Settings search at tab depth, where an ordinary swipe would
 * switch tabs and therefore dispatch the opposite direction. */
#include "../../../menu/drivers/materialui.c"
#include "../../../menu/menu_cbs.h"

static unsigned switch_changes, switch_draws;
static bool switch_unblended;

static void switch_blend(void *data)
{
   switch_changes++;
}

static void switch_draw(gfx_display_ctx_draw_t *draw, void *data, unsigned dims)
{
   switch_draws++;
   if (!disp_get_ptr()->blend_on)
      switch_unblended = true;
}

static bool test_control_blending(materialui_handle_t *mui)
{
   gfx_display_t *disp = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = disp->dispctx;
   gfx_display_ctx_driver_t ctx = {0};
   gfx_surface_t mask = {0};
   gfx_surface_t *selection = mui->textures.selection;
   math_matrix_4x4 mat = {0};
   unsigned i;
   bool ok = true;
   ctx.blend_begin = ctx.blend_end = switch_blend;
   ctx.draw = switch_draw;
   disp->dispctx = &ctx;
   mask.handle = 1;
   mui->textures.selection = &mask;
   for (i = 0; i < 6; i++)
   {
      bool nested = i >= 3;
      float position = (i % 3) * 0.5f;
      if (nested)
         gfx_display_blend_begin(&ctx, NULL);
      switch_draws = switch_changes = 0;
      materialui_draw_switch(mui, disp, NULL, VIDEO_SCALE_PACK(640, 480),
            20, 40, 52, position > 0, position, mui->colors.list_switch_on,
            mui->colors.list_switch_off_background, false, position == 0.5f, &mat);
      if (!switch_draws || switch_unblended || disp->blend_on != nested
            || switch_changes != (nested ? 0 : 2))
         ok = false;
      if (nested)
         gfx_display_blend_end(&ctx, NULL);
   }
   for (i = 0; i < 2; i++)
   {
      unsigned dims = VIDEO_SCALE_PACK(640, 480);
      struct menu_row_view entry = {0};
      entry.enum_idx = MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY;
      entry.setting_type = ST_FLOAT;
      if (i)
         gfx_display_blend_begin(&ctx, NULL);
      switch_draws = switch_changes = 0;
      materialui_draw_setting_meter(mui, disp, NULL, dims, &entry,
            20, 200, 200, 0xffffffff, MENU_METER_THUMB, 150, 100);
      if (!switch_draws || switch_unblended || disp->blend_on != (i != 0)
            || switch_changes != (i ? 0 : 2))
         ok = false;
      switch_draws = switch_changes = 0;
      materialui_draw_indicator(mui, disp, NULL, dims, 20, 40, 100, 52, 12,
            mui->colors.list_icon);
      materialui_draw_icon(NULL, disp, dims, 32, 1, 24, 50, 0, 1,
            mui->colors.list_icon, &mat);
      if (switch_draws < 2 || switch_unblended || disp->blend_on != (i != 0)
            || switch_changes != (i ? 0 : 4))
         ok = false;
      if (i)
         gfx_display_blend_end(&ctx, NULL);
   }
   mui->textures.selection = selection;
   disp->dispctx = saved;
   return ok;
}

static unsigned edits;
static enum menu_action dispatched;

static int swipe_left(unsigned type, const char *label, bool wrap)
{
   edits++;
   dispatched = MENU_ACTION_LEFT;
   return 0;
}

static int swipe_right(unsigned type, const char *label, bool wrap)
{
   edits++;
   dispatched = MENU_ACTION_RIGHT;
   return 0;
}

static size_t target;

static int tap_result(struct menu_row_view *entry, size_t idx)
{
   edits++;
   dispatched = MENU_ACTION_SELECT;
   target = idx;
   return 0;
}

static int reset_result(const char *path, const char *label, unsigned type,
      size_t idx, size_t entry_idx)
{
   edits++;
   dispatched = MENU_ACTION_START;
   target = idx;
   return 0;
}

static int browser_details(menu_rows_t *list, unsigned type, unsigned i,
      const char *label, const char *path, char *s, size_t len)
{
   strlcpy(s, "Details", len);
   return 0;
}

static size_t popup_value(menu_rows_t *list, unsigned *width, unsigned type,
      unsigned i, const char *label, char *value, size_t len,
      const char *path, char *out, size_t size)
{
   strlcpy(out, path, size);
   return 0;
}

static void popup_clip_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims) {}
static void popup_clip_end(void *data, unsigned video_dims) {}

static bool test_popup_text(materialui_handle_t *mui, menu_rows_t *list,
      menu_file_list_cbs_t *cbs)
{
   gfx_display_ctx_driver_t ctx = {0};
   gfx_display_ctx_driver_t *saved = disp_get_ptr()->dispctx;
   menu_displaylist_info_t info = {0};
   settings_t *settings = config_get_ptr();
   bool help = settings->bools.menu_show_sublabels;
   bool selected = settings->bools.menu_show_sublabels_current_selection_only;
   unsigned mode;
   bool ok = true;

   ctx.scissor_begin = popup_clip_begin;
   ctx.scissor_end = popup_clip_end;
   disp_get_ptr()->dispctx = &ctx;
   info.list = list;
   info.type = list->list[1].type = FILE_TYPE_PLAIN;
   mui->last_dims = VIDEO_SCALE_PACK(1280, 720);
   mui->last_onscreen_entry = 1;
   mui->list_view_type = MUI_LIST_VIEW_DEFAULT;
   cbs->action_sublabel = browser_details;
   for (mode = 0; mode < 3; mode++)
   {
      materialui_popup_row_t *rows;
      bool parent_settings = mui->settings_page;
      mui->settings_page = mode == 2;
      settings->bools.menu_show_sublabels = mode != 0;
      settings->bools.menu_show_sublabels_current_selection_only = mode == 1;
      cbs->action_get_value = mode ? popup_value : NULL;
      cbs->action_label = mode == 2 ? browser_details : NULL;
      materialui_list_push(NULL, mui, &info, DISPLAYLIST_DROPDOWN_LIST_VIDEO_SHADER_PARAMETER);
      rows = mui->popup.rows;
      mui->settings_page = false;
      if (materialui_settings_text_layout(mui) != (mode == 2))
         ok = false;
      mui->settings_page = parent_settings;
      if (!rows || mui->popup.count != 2 || mui->popup.anchor != 1
            || rows[1].node.y != 100 || rows[1].node.entry_width != 1280
            || rows[1].node.switch_progress != -1.0f
            || !rows[1].entry.value_buffer
            || (!mode && (rows[0].entry.value_buffer || rows[0].entry.path_buffer))
            || (mode == 2 ? !string_is_equal(rows[0].entry.rich_label, "Details")
                          : rows[0].entry.rich_label || strcmp(rows[0].entry.path, mode ? "test" : ""))
            || (mode == 2 ? !string_is_equal(rows[0].entry.sublabel, "Details")
                          : rows[0].entry.sublabel_buffer != NULL)
            || (mode ? !string_is_equal(rows[1].entry.sublabel, "Details")
                     : rows[1].entry.sublabel_buffer != NULL))
         ok = false;
      materialui_popup_close(mui);
   }
   settings->bools.menu_show_sublabels = help;
   settings->bools.menu_show_sublabels_current_selection_only = selected;
   cbs->action_get_value = NULL;
   cbs->action_label = cbs->action_sublabel = NULL;
   list->list[1].type = 0;
   mui->last_dims = mui->last_onscreen_entry = 0;
   disp_get_ptr()->dispctx = saved;
   return ok;
}

/* Different initial contents expose pixels left behind when the upload
 * buffer is reused. Check both channel orders and the replay aliases. */
static bool test_builtin_icons(void)
{
   unsigned i;
   /* The shared QR masks are loaded separately from the built-in set. */
   for (i = 0; i < MUI_TEXTURE_QR_FIRST; i++)
   {
      unsigned side = mui_icon_size(i);
      unsigned j, count = side * side;
      size_t bytes = count * sizeof(uint32_t);
      uint32_t *rgba = (uint32_t*)malloc(bytes);
      uint32_t *argb = (uint32_t*)malloc(bytes);
      bool visible = false;
      bool ok = rgba && argb && side && side <= 256;
      if (ok)
      {
         memset(rgba, 0x55, bytes);
         memset(argb, 0xaa, bytes);
         ok = mui_icon_render(rgba, i, true) && mui_icon_render(argb, i, false);
      }
      for (j = 0; ok && j < count; j++)
      {
         uint32_t c = rgba[j];
         if (c >> 24)
            visible = true;
         ok = argb[j] == ((c & 0xff00ff00u)
               | ((c & 255) << 16) | ((c >> 16) & 255));
      }
      for (j = 0; ok && j < i; j++)
         if (string_is_equal(materialui_texture_path(j), materialui_texture_path(i)))
            ok = mui_icon_size(j) == side && mui_icon_render(argb, j, true)
                  && !memcmp(rgba, argb, bytes);
      free(rgba);
      free(argb);
      if (!ok || !visible)
      {
         fprintf(stderr, "Invalid built-in MaterialUI texture %u\n", i);
         return false;
      }
   }
   return true;
}

/* OK needs the owning setting label, the option text and its stored value.
 * A popup click may point at a different row from the menu input's ptr. */
static int choose_popup(const char *path, const char *label, unsigned type,
      size_t idx, size_t entry_idx)
{
   if (string_is_equal(path, "Option B") && string_is_equal(label, "123")
         && idx == 1 && entry_idx == 7)
      edits++;
   return 0;
}

static bool test_node_storage(materialui_handle_t *mui)
{
   menu_rows_t rows = {0};
   materialui_node_t *first = NULL;
   struct mempool_chunk *chunks;
   size_t i;
   bool ok = false;

   rows.size = rows.capacity = 256;
   rows.list = (struct menu_row*)calloc(rows.size, sizeof(*rows.list));
   if (!rows.list)
      return false;
   for (i = 0; i < rows.size; i++)
   {
      materialui_node_t *node;
      materialui_list_insert(mui, &rows, "", "", "", i, FILE_TYPE_PLAIN);
      node = (materialui_node_t*)rows.list[i].userdata;
      if (!node || node->thumbnails)
         goto done;
      if (!i)
         first = node;
   }
   if (materialui_images.chunks || first != rows.list[0].userdata
         || !materialui_ensure_thumbnails(first))
      goto done;
   {
      materialui_thumbnails_t *images = first->thumbnails;
      uint64_t id = gfx_thumb_get_ptr()->list_id;
      images->primary.delay_timer = 1;
      if (materialui_prepare_stream(first, false) || first->thumbnails
            || materialui_images.live || gfx_thumb_get_ptr()->list_id != id
            || !materialui_prepare_stream(first, true)
            || first->thumbnails != images || images->primary.delay_timer)
         goto done;
      images->secondary.list_id = id;
      if (!materialui_prepare_stream(first, false) || first->thumbnails != images
            || gfx_thumb_get_ptr()->list_id != id)
         goto done;
   }
   {
      uint64_t id = gfx_thumb_get_ptr()->list_id;
      menu_rows_free_userdata(&rows, 0);
      if (gfx_thumb_get_ptr()->list_id == id || materialui_images.live)
         goto done;
   }
   /* Scroll past every remaining row before a request can start.
    * Only the eight rows in the viewport should retain targets. */
   {
      struct mempool_chunk *images = materialui_images.chunks;
      float delay = gfx_thumb_get_ptr()->stream_delay;
      float delta = anim_get_ptr()->delta_time;
      uint64_t id = gfx_thumb_get_ptr()->list_id;
      anim_get_ptr()->delta_time = 1;
      gfx_thumbnail_set_stream_delay(100);
      for (i = 1; i < rows.size; i++)
      {
         if (i > 8)
            materialui_render_process_entry_playlist_thumb_list(mui,
                  menu_state_get_ptr(), (materialui_node_t*)rows.list[i - 8].userdata,
                  i - 8, i, i - 8, false, false, 0, false);
         materialui_render_process_entry_playlist_thumb_list(mui,
               menu_state_get_ptr(), (materialui_node_t*)rows.list[i].userdata,
               i, i, i, true, false, 0, false);
         if (materialui_images.live != MIN(i, 8))
            break;
      }
      gfx_thumbnail_set_stream_delay(delay);
      anim_get_ptr()->delta_time = delta;
      if (i != rows.size || images != materialui_images.chunks
            || gfx_thumb_get_ptr()->list_id != id)
         goto done;
   }
   chunks = materialui_nodes.chunks;
   materialui_list_clear(&rows);
   if (materialui_nodes.live)
      goto done;
   for (i = 0; i < rows.size; i++)
      materialui_list_insert(mui, &rows, "", "", "", i, FILE_TYPE_PLAIN);
   if (materialui_nodes.chunks != chunks || materialui_nodes.live != rows.size)
      goto done;
   materialui_release_pools = true;
   materialui_release_idle_pools();
   ok = materialui_nodes.chunks == chunks;
done:
   materialui_list_clear(&rows);
   free(rows.list);
   return ok && !materialui_nodes.chunks && !materialui_images.chunks;
}

int main(void)
{
   static materialui_handle_t mui;
   static menu_handle_t handle;
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t lists = {0};
   menu_rows_t stack = {0}, results = {0};
   menu_rows_t *top = &stack, *rows = &results;
   struct menu_row tab = {0}, row[2] = {0};
   menu_file_list_cbs_t frame = {0}, cbs = {0};
   menu_search_terms_t search = {0};
   char entry_value_text[NAME_MAX_LENGTH];
   struct menu_row_view entry = {0};
   materialui_node_t nodes[2] = {0};
   unsigned i, device;
   static const struct
   {
      unsigned start_y, end_y, hover;
      enum menu_input_pointer_gesture gesture;
      enum menu_action expected;
   } cases[] = {
      /* A release without a press, then stale and updated hover indices. */
      {  0, 120, 0, MENU_INPUT_GESTURE_SWIPE_RIGHT, MENU_ACTION_NOOP},
      {220, 120, 0, MENU_INPUT_GESTURE_SWIPE_RIGHT, MENU_ACTION_NOOP},
      {120, 220, 0, MENU_INPUT_GESTURE_SWIPE_LEFT,  MENU_ACTION_NOOP},
      {120, 220, 1, MENU_INPUT_GESTURE_SWIPE_RIGHT, MENU_ACTION_NOOP},
      {220, 220, 1, MENU_INPUT_GESTURE_SWIPE_LEFT,  MENU_ACTION_NOOP},
      {120, 120, 0, MENU_INPUT_GESTURE_SWIPE_RIGHT, MENU_ACTION_RIGHT},
      {120, 120, 0, MENU_INPUT_GESTURE_SWIPE_LEFT,  MENU_ACTION_LEFT}
   };

   static const struct
   {
      unsigned start_y, end_y;
      enum menu_input_pointer_gesture gesture;
      bool cancel;
      unsigned selection;
      enum menu_action expected;
   } presses[] = {
      /* A cancelled press must not swallow the next tap. */
      {120, 120, MENU_INPUT_GESTURE_TAP,         true,  0, MENU_ACTION_NOOP},
      {120, 120, MENU_INPUT_GESTURE_TAP,         false, 0, MENU_ACTION_SELECT},
      {120, 220, MENU_INPUT_GESTURE_TAP,         false, 0, MENU_ACTION_NOOP},
      {220, 120, MENU_INPUT_GESTURE_LONG_PRESS,  false, 0, MENU_ACTION_NOOP},
      {220, 220, MENU_INPUT_GESTURE_SHORT_PRESS, false, 1, MENU_ACTION_NOOP},
      {220, 220, MENU_INPUT_GESTURE_TAP,         false, 1, MENU_ACTION_SELECT},
      {120, 120, MENU_INPUT_GESTURE_LONG_PRESS,  false, 0, MENU_ACTION_START}
   };

   retroarch_config_init();
   menu->driver_ctx  = &menu_ctx_mui;
   menu->userdata    = &mui;
   menu->driver_data = &handle;
   menu->entries.list = &lists;
   lists.menu_stack = &top;
   lists.selection_buf = &rows;
   lists.menu_stack_size = lists.selection_buf_size = 1;
   stack.list = &tab;
   stack.size = 1;
   results.list = row;
   results.size = 2;
   tab.label = (char*)MENU_ENUM_LABEL_SETTINGS_TAB_STR;
   tab.actiondata = &frame;
   frame.data.search = &search;
   search.settings_scope = true;
   search.size = 1;
   menu_search_set_term(&search, 0, "Sync");
   cbs.action_left  = swipe_left;
   cbs.action_right = swipe_right;
   for (i = 0; i < 2; i++)
   {
      row[i].actiondata = &cbs;
      row[i].userdata = &nodes[i];
      row[i].label = row[i].path = "test";
      nodes[i].layout.entry_width  = 1280;
      nodes[i].layout.entry_height = 100;
      nodes[i].layout.y = i * 100;
   }

   {
      gfx_thumbnail_t *primary = NULL, *secondary = NULL;
      mui.flags |= MUI_FLAG_IS_SAVESTATE_LIST;
      if (!materialui_get_selected_thumbnails(&mui, 1, &primary, &secondary)
            || primary != &mui.thumbnails.savestate || nodes[1].thumbnails)
      {
         fprintf(stderr, "slot preview depends on native list layout\n");
         return 1;
      }
      mui.flags &= ~MUI_FLAG_IS_SAVESTATE_LIST;
   }
   if (!test_popup_text(&mui, &results, &cbs))
   {
      fprintf(stderr, "popup text storage failed\n");
      return 1;
   }

   {
      static const enum msg_hash_enums empty[] = {
         MENU_ENUM_LABEL_NO_FAVORITES_AVAILABLE, MENU_ENUM_LABEL_NO_IMAGES_AVAILABLE,
         MENU_ENUM_LABEL_NO_VIDEOS_AVAILABLE, MENU_ENUM_LABEL_NO_MUSIC_AVAILABLE,
         MENU_ENUM_LABEL_NO_SHADER_PARAMETERS
      };
      for (i = 0; i < ARRAY_SIZE(empty); i++)
      {
         cbs.enum_idx = empty[i];
         results.size = 1;
         if (materialui_empty_message_icon(&results) == MUI_TEXTURE_LAST
               || materialui_pointer_on_row(0, &results, 0, 20, 20, 0))
            return 1;
         results.size = 2;
         if (materialui_empty_message_icon(&results) != MUI_TEXTURE_LAST)
            return 1;
      }
      cbs.enum_idx = MSG_UNKNOWN;
   }

   /* A pending rebuild may leave the selected row at its old position.
    * Keep the same centre after layout and clamp a stale selection. */
   mui.last_dims = VIDEO_SCALE_PACK(1280, 100);
   menu->selection_ptr = 2;
   nodes[1].layout.y = 0;
   if (materialui_get_scroll(&mui, disp_get_ptr(), false) != 100.0f)
      return 1;
   nodes[1].layout.y = 100;
   if (materialui_get_scroll(&mui, disp_get_ptr(), true) != 100.0f)
      return 1;
   row[1].userdata = NULL;
   if (materialui_get_scroll(&mui, disp_get_ptr(), true) != 50.0f)
      return 1;
   row[1].userdata = &nodes[1];
   menu->selection_ptr = 0;
   mui.last_dims = 0;

   /* Missing callbacks skip layout work, but both dynamic details
    * and the section prefix of a settings result need line height. */
   {
      rarch_setting_t setting = {0};
      settings_t *settings = config_get_ptr();
      bool show = settings->bools.menu_show_sublabels;
      settings->bools.menu_show_sublabels = true;
      mui.font_data.hint.glyph_width = 8;
      cbs.enum_idx = MSG_UNKNOWN;
      cbs.action_sublabel = browser_details;
      menu_cbs_init_bind_sublabel(&cbs, "test", "", FILE_TYPE_PLAIN, 0);
      if (cbs.action_sublabel ||
          materialui_count_sublabel_lines(&mui, 640, &results, 0, false, true))
         return 1;
      cbs.action_sublabel = browser_details;
      if (materialui_count_sublabel_lines(&mui, 640, &results, 0, false, true) != 1)
         return 1;
      cbs.action_sublabel = NULL;
      cbs.setting = &setting;
      row[0].alt = "Video";
      if (materialui_count_sublabel_lines(&mui, 640, &results, 0, false, true) != 1)
         return 1;
      row[0].alt = NULL;
      cbs.setting = NULL;
      settings->bools.menu_show_sublabels = show;
   }

   /* Both shader pickers use the eye in place of the type badge. */
   {
      static const unsigned types[] = {FILE_TYPE_SHADER_PRESET, FILE_TYPE_SHADER};
      settings_t *settings = config_get_ptr();
      bool icons = settings->bools.menu_materialui_icons_enable;
      menu_file_list_cbs_t file = {0};
      materialui_node_t node = {0};
      struct menu_row item = {0};
      menu_rows_t picker = {0};
      picker.size = 1;
      picker.list = &item;
      item.userdata = &node;
      item.actiondata = &file;
      item.path = "test";
      item.label = "";
      file.enum_idx = MSG_UNKNOWN;
      settings->bools.menu_materialui_icons_enable = true;
      for (i = 0; i < ARRAY_SIZE(types); i++)
      {
         item.type = types[i];
         materialui_list_insert(&mui, &picker, item.path, "shaders", "", 0, item.type);
         menu_cbs_init_bind_get_string_representation(&file, item.path, "", item.type, 0);
         MENU_ENTRY_INITIALIZE(entry);
         entry.value_buffer = entry_value_text;
         entry.flags = MENU_ENTRY_FLAG_VALUE_ENABLED;
         menu_entry_get_draw(&entry, 0, &picker);
         if (node.layout.icon_type != MUI_ICON_TYPE_INTERNAL || node.layout.icon_texture_index != MUI_TEXTURE_SHADERS
               || !*entry.value || materialui_get_entry_value_type(&mui, entry.value, false,
                     item.type, materialui_default_file_type(&entry, entry.value), 0) != MUI_ENTRY_VALUE_NONE)
            return 1;
      }
      settings->bools.menu_materialui_icons_enable = icons;
   }

   /* Check the actual badge callbacks against the default renderer.
    * Image and archive tags also drive fallback icons. */
   {
      static const unsigned types[] = {
         FILE_TYPE_PLAIN, FILE_TYPE_DIRECTORY, FILE_TYPE_IN_CARCHIVE,
         FILE_TYPE_MUSIC, FILE_TYPE_MOVIE, FILE_TYPE_IMAGE,
         FILE_TYPE_IMAGEVIEWER, FILE_TYPE_CARCHIVE
      };
      menu_file_list_cbs_t file = {0};
      results.browser_sortable = true;
      row[0].actiondata = &file;
      file.enum_idx = MSG_UNKNOWN;
      for (i = 0; i < ARRAY_SIZE(types); i++)
      {
         enum msg_file_type tag;
         bool icon;
         row[0].type = types[i];
         menu_cbs_init_bind_get_string_representation(&file, "test", "", types[i], 0);
         MENU_ENTRY_INITIALIZE(entry);
         entry.value_buffer = entry_value_text;
         entry.flags = MENU_ENTRY_FLAG_VALUE_ENABLED;
         menu_entry_get_draw(&entry, 0, &results);
         tag = msg_hash_to_file_type(entry.value);
         icon = tag == FILE_TYPE_IMAGE || tag == FILE_TYPE_COMPRESSED;
         if (!entry.value[0] || !menu_entry_has_browser_badge(&results, 0)
               || materialui_get_entry_value_type(&mui, entry.value, false,
                     types[i], tag, 0) != MUI_ENTRY_VALUE_NONE)
            return 1;
         MENU_ENTRY_INITIALIZE(entry);
         menu_entry_get_draw(&entry, 0, &results);
         if (*entry.value || materialui_default_file_type(&entry, entry.value)
               != (icon ? tag : FILE_TYPE_NONE))
            return 1;
         file.file_unit = 1;
         file.data.file_value = 20000229;
         MENU_ENTRY_INITIALIZE(entry);
         entry.value_buffer = entry_value_text;
         entry.flags = MENU_ENTRY_FLAG_VALUE_ENABLED;
         menu_entry_get_draw(&entry, 0, &results);
         if (menu_entry_has_browser_badge(&results, 0)
               || !string_is_equal(entry.value, "2000-02-29")
               || materialui_default_file_type(&entry, entry.value) != FILE_TYPE_NONE)
            return 1;
         file.file_unit = 0;
      }
      results.browser_sortable = false;
      row[0].type = 0;
      row[0].actiondata = &cbs;
      MENU_ENTRY_INITIALIZE(entry);
   }

   disp_get_ptr()->header_height = 80;
   mui.last_dims = VIDEO_SCALE_PACK(1280, 720);
   mui.nav_bar.location = MUI_NAV_BAR_LOCATION_BOTTOM;
   mui.last_onscreen_entry = 1;
   mui.pointer.type = menu->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   mui.settings_page = mui.settings_results = menu_settings_search_active();
   if (!mui.settings_results)
      return 1;

   for (i = 0; i < ARRAY_SIZE(cases); i++)
   {
      unsigned x = cases[i].gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT ? 900 : 300;
      edits = 0;
      dispatched = MENU_ACTION_NOOP;
      if (cases[i].start_y)
         materialui_pointer_down(&mui, 600, cases[i].start_y,
               cases[i].start_y >= 180, &cbs, &entry, 0);
      materialui_pointer_up(&mui, x, cases[i].end_y, cases[i].hover,
            cases[i].gesture, &cbs, &entry, 0);
      if (menu->selection_ptr != 0 || dispatched != cases[i].expected ||
          edits != (unsigned)(cases[i].expected != MENU_ACTION_NOOP))
      {
         fprintf(stderr, "Swipe %u failed: selection %u, edits %u, action %d (expected %d)\n",
               i, (unsigned)menu->selection_ptr, edits, dispatched, cases[i].expected);
         return 1;
      }
   }
   cbs.action_select = tap_result;
   cbs.action_start  = reset_result;
   mui.scroll_y = 25;
   mui.content_height = 1000;
   menu->selection_ptr = 1;
   dispatched = MENU_ACTION_NOOP;
   mui.margin = 20;
   mui.scrollbar.x = 1275;
   mui.scrollbar.y = 95;
   mui.scrollbar.width = 5;
   mui.scrollbar.height = 100;
   mui.flags |= MUI_FLAG_SCROLLBAR_ACTIVE;
   materialui_pointer_down(&mui, 1250, 180, 1, &cbs, &entry, 0);
   if (mui.flags & MUI_FLAG_SCROLLBAR_DRAGGED)
   {
      fprintf(stderr, "Scrollbar captured a Settings control\n");
      return 1;
   }
   materialui_pointer_up(&mui, 1250, 180, 1, MENU_INPUT_GESTURE_LONG_PRESS, &cbs, &entry, 0);
   if (mui.scroll_y != 25 || dispatched != MENU_ACTION_START)
   {
      fprintf(stderr, "Reset moved the pressed setting\n");
      return 1;
   }
   mui.flags &= ~MUI_FLAG_SCROLLBAR_ACTIVE;
   mui.scroll_y = 0;
   mui.content_height = 0;
   mui.margin = 0;
   for (device = 0; device < 2; device++)
   {
      mui.pointer.type = menu->input_state.pointer.type =
            device ? MENU_POINTER_MOUSE : MENU_POINTER_TOUCHSCREEN;
      for (i = 0; i < ARRAY_SIZE(presses); i++)
      {
         menu->selection_ptr = 0;
         edits = 0;
         target = results.size;
         dispatched = MENU_ACTION_NOOP;
         materialui_pointer_down(&mui, 600, presses[i].start_y,
               presses[i].start_y >= 180, &cbs, &entry, 0);
         if (presses[i].cancel)
            materialui_cancel_pointer_press(&mui);
         materialui_pointer_up(&mui, 600, presses[i].end_y,
               presses[i].end_y >= 180, presses[i].gesture, &cbs, &entry, 0);
         if (menu->selection_ptr != presses[i].selection ||
             dispatched != presses[i].expected ||
             edits != (unsigned)(presses[i].expected != MENU_ACTION_NOOP) ||
             (edits && target != presses[i].selection))
         {
            fprintf(stderr, "%s press %u failed: selection %u, edits %u, action %d, target %u\n",
                  device ? "Mouse" : "Touch", i, (unsigned)menu->selection_ptr,
                  edits, dispatched, (unsigned)target);
            return 1;
         }
      }
   }
   /* A pointer scroll left row zero selected above the viewport.
    * The first controller action should only restore visible focus. */
   {
      static const enum menu_action actions[] = {
         MENU_ACTION_RIGHT, MENU_ACTION_LEFT, MENU_ACTION_START,
         MENU_ACTION_OK, MENU_ACTION_SELECT
      };
      mui.first_onscreen_entry = 1;
      mui.scroll_y = 100;
      for (i = 0; i < ARRAY_SIZE(actions); i++)
      {
         menu->selection_ptr = 0;
         edits = 0;
         materialui_menu_entry_action(&mui, &entry, 0, actions[i]);
         if (edits || menu->selection_ptr != 1)
         {
            fprintf(stderr, "Offscreen action %d: selection %u, edits %u\n",
                  actions[i], (unsigned)menu->selection_ptr, edits);
            return 1;
         }
      }
      materialui_menu_entry_action(&mui, &entry, 1, MENU_ACTION_RIGHT);
      if (edits != 1 || dispatched != MENU_ACTION_RIGHT)
         return 1;
   }
   {
      materialui_popup_row_t parent = {0};
      mui.popup.rows = &parent;
      mui.popup.x = 40;
      mui.popup.y = 25;
      mui.popup.width = 120;
      mui.popup.slots = 1;
      mui.popup.row_height = 48;
      row[1].path = "Option B";
      row[1].label = "123";
      row[1].entry_idx = 7;
      cbs.action_ok = choose_popup;
      menu->selection_ptr = 0;
      edits = 0;
      materialui_wheel_scroll(&mui, 1);
      if (mui.popup.first != 1 || menu->selection_ptr != 1 ||
            materialui_popup_hit(&mui.popup, 39, 25) >= 0 ||
            materialui_popup_hit(&mui.popup, 40, 73) >= 0)
         return 1;
      materialui_pointer_down(&mui, 50, 30, 0, &cbs, &entry, 0);
      materialui_pointer_up(&mui, 50, 30, 0, MENU_INPUT_GESTURE_TAP, &cbs, &entry, 0);
      if (edits != 1)
         return 1;
      mui.popup.rows = NULL;
   }
   /* Drive the shared input path with real mouse and touchscreen samples.
    * A release inside the option list still belongs to the captured slider. */
   {
      materialui_popup_row_t parent = {0};
      struct menu_row values[101] = {{0}};
      char id[16];
      char slider_value[NAME_MAX_LENGTH] = {0};
      rarch_setting_t *opacity;
      menu->entries.list_settings = menu_setting_new();
      opacity = menu_setting_find_enum(MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY);
      if (!opacity)
         return 1;
      snprintf(id, sizeof(id), "%u", (unsigned)opacity->enum_idx);
      for (i = 0; i < ARRAY_SIZE(values); i++)
      {
         values[i].path = i == 50 ? "0.500" : "value";
         values[i].type = MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM;
         values[i].label = id;
      }
      results.list = values;
      results.size = ARRAY_SIZE(values);
      parent.entry.value = parent.entry.value_buffer = slider_value;
      parent.entry.enum_idx = opacity->enum_idx;
      mui.popup.rows = &parent;
      mui.popup.slots = 4;
      for (device = MENU_POINTER_MOUSE; device <= MENU_POINTER_TOUCHSCREEN; device++)
      {
         *opacity->value.target.fraction = 0.9f;
         menu->selection_ptr = 90;
         menu->input_state.pointer.type = (enum menu_pointer_type)device;
         menu->input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_SELECT;
         menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(98, 20);
         menu_slider_track(&parent.entry, 10, 20, 101, 6, 0.9f);
         menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 0);
         menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(60, 60);
         menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 1);
         menu->input_pointer_hw_state.flags = 0;
         if (device == MENU_POINTER_TOUCHSCREEN)
            menu->input_pointer_hw_state.pos = 0;
         menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 2);
         if (fabsf(*opacity->value.target.fraction - 0.5f) > 0.011f
               || !mui.popup.rows || mui.popup.slider_choice != menu->selection_ptr + 1
               || strcmp(parent.entry.value, values[menu->selection_ptr].path))
         {
            fprintf(stderr, "slider device %u: value %.3f, focus %u, checked %u\n",
                  device, *opacity->value.target.fraction, (unsigned)menu->selection_ptr,
                  (unsigned)mui.popup.slider_choice);
            return 1;
         }
      }
      mui.popup.rows = NULL;
      results.list = row;
      results.size = 2;
      for (i = 0; i < 2; i++)
      {
         parent.entry.enum_idx = i ? MENU_ENUM_LABEL_MENU_FRAMEBUFFER_OPACITY
               : MENU_ENUM_LABEL_MENU_WALLPAPER_OPACITY;
         opacity = menu_setting_find_enum(parent.entry.enum_idx);
         if (!opacity)
            return 1;
         cbs.setting = opacity;
         row[1].actiondata = &cbs;
         parent.entry.idx = 1;
         for (device = MENU_POINTER_MOUSE; device <= MENU_POINTER_TOUCHSCREEN; device++)
         {
            struct menu_row_view scale = {0};
            scale.enum_idx = MENU_ENUM_LABEL_MENU_SCALE_FACTOR;
            menu_picker_tracks_clear();
            menu_slider_track(&parent.entry, 10, 70, 101, 6, 0.9f);
            menu_slider_track(&scale, 10, 20, 101, 6, 0.2f);
            *opacity->value.target.fraction = 0.9f;
            menu->selection_ptr = 0;
            menu->input_state.pointer.type = (enum menu_pointer_type)device;
            menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(98, 70);
            menu->input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_SELECT;
            menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 3);
            menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(60, 70);
            menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 4);
            menu->input_pointer_hw_state.flags = 0;
            menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 5);
            if (menu->selection_ptr != 1 || fabsf(*opacity->value.target.fraction - 0.5f) > 0.011f)
            {
               fprintf(stderr, "First press missed opacity with pointer %u\n", device);
               return 1;
            }
         }
         menu->selection_ptr = 0;
         menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(35, 70);
         menu->input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_SELECT;
         menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 6);
         menu->input_pointer_hw_state.pos = VIDEO_POS_PACK(35, 40);
         menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 7);
         menu->input_pointer_hw_state.flags = 0;
         menu_driver_iterate(menu, disp_get_ptr(), anim_get_ptr(), config_get_ptr(), MENU_ACTION_NOOP, 8);
         if (fabsf(*opacity->value.target.fraction - 0.5f) > 0.011f)
         {
            fprintf(stderr, "Vertical swipe changed opacity\n");
            return 1;
         }
      }
   }
   if (materialui_category_icon(MENU_ENUM_LABEL_MENU_FILE_BROWSER_SETTINGS)
            != MUI_TEXTURE_FILE_BROWSER_SETTINGS
         || materialui_category_icon(MENU_ENUM_LABEL_SETTINGS_SHOW_FILE_BROWSER)
            != MUI_TEXTURE_FILE_BROWSER_SETTINGS)
      return 1;
   if (!test_control_blending(&mui))
      return 1;
   if (!test_builtin_icons())
      return 1;
   if (!test_node_storage(&mui))
   {
      fprintf(stderr, "MaterialUI node storage failed\n");
      return 1;
   }
   puts("MaterialUI Settings input, icon and node storage tests passed");
   return 0;
}
