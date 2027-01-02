/* Keep the root rail when a child replaces the selection buffer.
 * Only the main thread resolves callbacks and touches the menu stack. */
#define QUICK_ROWS 10
struct quick_item
{
   enum msg_hash_enums id;
   enum menu_button_symbol button;
   float fraction;
   unsigned picker_icon;
   bool slider;
   bool checked, favorite, recent, running;
   unsigned file_type;
   char title[192], value[96];
};

/* Simple rows are rebuilt every frame. Reset their metadata and
 * terminate both strings without clearing the unused text capacity. */
static void quick_item_reset(struct quick_item *item)
{
   memset(item, 0, offsetof(struct quick_item, title));
   item->button = MENU_SYMBOL_NONE;
   item->title[0] = item->value[0] = 0;
}

struct quick_column
{
   struct quick_item items[QUICK_ROWS];
   size_t start, total;
   int count, focus;
   bool pinned, moving, sorting;
};

struct quick_page
{
   struct quick_column root;
   char preset[192];
   char title[MENU_LABEL_MAX_LENGTH], hint[MENU_LABEL_MAX_LENGTH];
   unsigned dims;
   int row, left, rail, slide, width;
   int preview_slot, preview_x, preview_y, preview_width, preview_height;
   char action_label[2][96];
   enum menu_button_symbol action_button[2];
   enum menu_button_symbol compare_right;
   uint8_t action_prefix[2];
   bool slot_preview, slot_saved, slot_overwrite, compare_action, favorite_action;
   bool upscale_action, upscale_compare, original;
   int split_left, split_width;
   size_t level;
   bool pix16, shader_picker, slot_picker, preset_browser, compare_loading;
   /* Keep optional columns last so an idle page compares only the
    * visible layout. Level and rail geometry above detect transitions. */
   struct quick_column child, middle;
   char middle_title[192];
   /* Motion is published separately. Keep layout fields above this point. */
   int mouse_x, mouse_y, split_x;
   float focus;
};

static struct quick_page quick_main, quick_pending, quick_view;

/* Resolve input on the menu thread. Only the symbol and copied caption
 * survive a controller profile change on the render thread. */
static void quick_action_label(struct quick_page *q, int i,
      enum menu_action action, const char *verb)
{
   const char *key = action == MENU_ACTION_NOOP ? NULL : menu_button_label(action);
   size_t capacity = sizeof(q->action_label[i]);
   q->action_button[i] = menu_button_uses_keyboard(menu_state_get_ptr())
         ? menu_key_symbol_id(key) : menu_button_symbol_id(key);
   q->action_prefix[i] = 0;
   if (!q->action_button[i] && !string_is_empty(key) &&
         strlen(key) + 3 + strlen(verb) < capacity)
   {
      q->action_prefix[i] = (uint8_t)(strlen(key) + 3);
      snprintf(q->action_label[i], capacity, "[%s] %s", key, verb);
   }
   else
      strlcpy(q->action_label[i], verb, capacity);
}
static retro_atomic_int_t quick_lock, quick_visible;
enum { QUICK_HIDDEN, QUICK_ACTIVE, QUICK_BACKDROP };
/* Protected by quick_lock. The render thread retains its previous snapshot
 * while the main thread continues to resolve live settings and input. */
static bool quick_dirty;
/* Main thread only. A new page or theme may need other glyphs. */
static bool quick_icons_dirty;

static void quick_copy_motion(struct quick_page *dst, const struct quick_page *src)
{
   dst->mouse_x = src->mouse_x;
   dst->mouse_y = src->mouse_y;
   dst->split_x = src->split_x;
   dst->focus   = src->focus;
}

static retro_time_t quick_opened, quick_selected;
static size_t quick_root_depth;
static int quick_press = -1;
static struct
{
   bool bar, moved, sorting, braking;
   retro_time_t scroll_at, last_motion, released;
   int last_y, glide;
   float speed;
   int y, offset;
   size_t start, index;
} quick_drag;
static int quick_pressed_slot;
static unsigned quick_pressed_action;
static char quick_pressed_base[PATH_MAX_LENGTH];
static retro_time_t quick_pressed_overwrite_until;
enum { QUICK_HIT_OVERWRITE = -9, QUICK_HIT_CANCEL_SAVE, QUICK_HIT_COMPARE,
   QUICK_HIT_FAVORITE, QUICK_HIT_PREVIEW, QUICK_HIT_FULLSCREEN, QUICK_HIT_DELETE };
static char quick_candidate[PATH_MAX_LENGTH];
static retro_time_t quick_candidate_since;
static bool quick_preview_active, quick_split_available;
static int quick_compare;
/* Up/down can cross several presets before a preview finishes loading.
 * Keep the requested divider separate from the live renderer split. */
static int quick_compare_pending;

/* The software menu may have a different resolution from the game. */
int menu_quick_shader_split(unsigned dims, bool available)
{
   unsigned w = VIDEO_SCALE_W(quick_main.dims);
   quick_split_available = available;
   if (!available)
   {
      quick_compare = 0;
      if (quick_preview_active)
         quick_compare_pending = 0;
   }
   if (!quick_compare || !quick_preview_active || !w || !menu_quick_active())
      return 0;
   return (int)((unsigned)quick_main.split_x * VIDEO_SCALE_W(dims) / w);
}

void menu_quick_shader_preview_set_active(bool active)
{
   quick_preview_active = active;
   quick_split_available = false;
   if (!active)
      quick_compare = 0;
}

/* Only the unwrapped driver on the menu thread asks for previews.
 * Cache failed attempts too. Let a superseded build drain before
 * requesting another one, and never interrupt an explicit load. */
bool menu_quick_shader_preview_changed(char **last, const char *extension)
{
   shader_load_deferred_t *load = &video_state_get_ptr()->shader_deferred;
   const char *path = extension && *quick_candidate && menu_quick_active() &&
         menu_driver_get_current_time() - quick_candidate_since >= 650000 &&
         string_is_equal_noncase(path_get_extension(quick_candidate), extension)
         ? quick_candidate : NULL;
   if (load->preview && !load->next)
   {
      if (!*last || !string_is_equal(path, load->preset_path))
         retro_atomic_store_release_int(&load->cancel, 1);
      if (retro_atomic_load_acquire_int(&load->cancel))
         path = NULL;
   }
   else if (load->state != SHADER_LOAD_IDLE || SHADER_LOAD_IS_BEGINNING(load))
      path = NULL;
   if (string_is_equal(*last, path))
      return false;
   free(*last);
   *last = path ? strdup(path) : NULL;
   quick_preview_active = false;
   return true;
}

static int quick_start_edge;
static retro_time_t quick_overwrite_until;
static int quick_overwrite_slot;
static char quick_overwrite_base[PATH_MAX_LENGTH];

/* Drawing and input must agree on which manual save the prompt covers. */
static bool quick_overwrite_matches(const settings_t *settings)
{
   return settings->ints.state_slot == quick_overwrite_slot &&
         !settings->bools.savestate_auto_index &&
         string_is_equal(quick_overwrite_base, runloop_state_get_ptr()->name.savestate);
}

/* Consecutive visible slots never collide. Scrolling one row reuses
 * all overlapping thumbnails, including the enlarged preview. */
struct quick_image
{
   gfx_thumbnail_t thumb;
   uint64_t key;
   retro_atomic_int_t slot;
};
static struct quick_image quick_images[QUICK_ROWS];

static struct quick_image *quick_image_for(int slot)
{
   return &quick_images[((unsigned)slot + 1u) % QUICK_ROWS];
}

static gfx_thumbnail_t *quick_image_ready(int slot)
{
   struct quick_image *image = quick_image_for(slot);
   if (slot != retro_atomic_load_acquire_int(&image->slot) ||
         retro_atomic_load_acquire_int(&image->thumb.status) != GFX_THUMBNAIL_STATUS_AVAILABLE)
      return NULL;
   return &image->thumb;
}

static void quick_image_reset(struct quick_image *image)
{
   if (image->key)
   {
      retro_atomic_store_release_int(&image->slot, MENU_SAVESTATE_ROW_NONE);
      gfx_thumbnail_reset(&image->thumb);
      image->key = 0;
   }
}

void menu_quick_preview_reset(void)
{
   int i;
   for (i = 0; i < QUICK_ROWS; i++)
      quick_image_reset(&quick_images[i]);
}

static unsigned quick_preview_request(int slot, uint32_t name_hash)
{
   static char path[PATH_MAX_LENGTH];
   struct quick_image *image = quick_image_for(slot);
   uint64_t key = menu_savestate_thumbnail_key(name_hash,slot);
   if (!image->key)
      gfx_thumbnail_init_blank(&image->thumb);
   if (image->key != key || gfx_thumbnail_reset_if_orphaned(&image->thumb))
   {
      image->key = key;
      retro_atomic_store_release_int(&image->slot, MENU_SAVESTATE_ROW_NONE);
      if (menu_savestate_thumbnail_known_missing(image->key))
         gfx_thumbnail_reset(&image->thumb);
      else
      {
         /* The path buffer is shared. An orphaned request must rebuild
          * its own path even when the slot key has not changed. */
         gfx_savestate_thumbnail_get_path(path, sizeof(path),
               runloop_state_get_ptr()->name.savestate, slot);
         gfx_thumbnail_request_file(path, &image->thumb, 0);
         image->thumb.flags |= GFX_THUMB_FLAG_CORE_ASPECT | GFX_THUMB_FLAG_BG_ONLY;
         retro_atomic_store_release_int(&image->slot, slot);
      }
   }
   return 1u << (image - quick_images);
}

bool menu_quick_active(void)
{
   return retro_atomic_load_acquire_int(&quick_visible) == QUICK_ACTIVE;
}

bool menu_quick_backdrop(void)
{
   return retro_atomic_load_acquire_int(&quick_visible) == QUICK_BACKDROP;
}

#ifdef HAVE_TEMPORAL_UPSCALER
static void quick_upscale_preview(bool active, bool original)
{
   quick_main.upscale_compare = active;
   quick_main.original = active && original;
   video_upscaler_preview_original(quick_main.original);
   quick_press = -1;
}
#endif

static void quick_sort_drag_end(bool commit);

void menu_quick_hide(void)
{
   quick_sort_drag_end(false);
   quick_drag.glide = 0;
#ifdef HAVE_TEMPORAL_UPSCALER
   if (quick_main.upscale_compare)
      quick_upscale_preview(false, false);
   quick_main.upscale_action = false;
#endif
   quick_overwrite_until = 0;
   quick_candidate[0] = 0;
   quick_compare_pending = 0;
   quick_compare = 0;
   menu_quick_preview_reset();
   quick_press = -1;
   retro_atomic_store_release_int(&quick_visible, QUICK_HIDDEN);
}

/* Remap labels can be supplied by a core or translated. Use the
 * source RetroPad control even when its destination has changed. */
static enum menu_button_symbol quick_binding_symbol(unsigned type)
{
   unsigned base;
   if (type >= MENU_SETTINGS_INPUT_DESC_BEGIN && type < MENU_SETTINGS_INPUT_DESC_END)
      base = MENU_SETTINGS_INPUT_DESC_BEGIN;
   else if (type >= MENU_SETTINGS_INPUT_DESC_KBD_BEGIN && type < MENU_SETTINGS_INPUT_DESC_KBD_END)
      base = MENU_SETTINGS_INPUT_DESC_KBD_BEGIN;
   else
      return MENU_SYMBOL_NONE;

   switch ((type - base) % RARCH_ANALOG_BIND_LIST_END)
   {
      case RETRO_DEVICE_ID_JOYPAD_UP:    return MENU_SYMBOL_KEY_UP;
      case RETRO_DEVICE_ID_JOYPAD_DOWN:  return MENU_SYMBOL_KEY_DOWN;
      case RETRO_DEVICE_ID_JOYPAD_LEFT:  return MENU_SYMBOL_KEY_LEFT;
      case RETRO_DEVICE_ID_JOYPAD_RIGHT: return MENU_SYMBOL_KEY_RIGHT;
      case RETRO_DEVICE_ID_JOYPAD_A:     return MENU_SYMBOL_A;
      case RETRO_DEVICE_ID_JOYPAD_B:     return MENU_SYMBOL_B;
      case RETRO_DEVICE_ID_JOYPAD_X:     return MENU_SYMBOL_X;
      case RETRO_DEVICE_ID_JOYPAD_Y:     return MENU_SYMBOL_Y;
      default: return MENU_SYMBOL_NONE;
   }
}

#ifdef HAVE_TEMPORAL_UPSCALER
static void quick_upscaler_status(struct quick_page *q,
      enum video_temporal_upscaler kind, bool applied)
{
   enum msg_hash_enums status = MSG_QUICK_UPSCALER_INACTIVE;
   switch (video_upscaler_get_status(kind))
   {
      case VIDEO_UPSCALER_ACTIVE:
         status = MSG_QUICK_UPSCALER_ACTIVE;
         break;
      case VIDEO_UPSCALER_CORE_UNUSED:
         status = MSG_QUICK_UPSCALER_CORE;
         break;
      case VIDEO_UPSCALER_RUNTIME_MISSING:
         status = MSG_QUICK_UPSCALER_MISSING;
         break;
      default:
         /* No runtime probe for a highlighted but unselected mode. */
         if (!applied)
            return;
         break;
   }
   snprintf(q->preset, sizeof(q->preset), "%s - %s",
         video_upscaler_name(kind), msg_hash_to_str(status));
}
#endif

static void quick_capture(struct quick_item *item, size_t index, char *hint)
{
   struct menu_row_view entry;
   static char title[MENU_LABEL_MAX_LENGTH], path[NAME_MAX_LENGTH], value[NAME_MAX_LENGTH];
   MENU_ENTRY_INITIALIZE(entry);
   entry.rich_label = title;
   entry.sublabel_buffer = hint;
   entry.value_buffer = value;
   entry.path_buffer = path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_VALUE_ENABLED;
   menu_entry_get(&entry, 0, index, NULL, true);
   if (hint && entry.sublabel != hint)
      strlcpy(hint, entry.sublabel, MENU_LABEL_MAX_LENGTH);
   item->file_type = entry.type;
   item->picker_icon = 0;
   item->favorite = item->recent = item->running = false;
   item->slider = menu_shader_slider(&entry);
   item->fraction = item->slider ? entry.shader_fraction : 0.0f;
   item->button = quick_binding_symbol(entry.type);
   item->id = entry.type >= MENU_SETTINGS_REMAPPING_PORT_BEGIN
         && entry.type < MENU_SETTINGS_REMAPPING_PORT_END
         ? MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS : entry.enum_idx;
   if (item->slider)
      item->id = MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS;
   else if (menu_hdr_luminance(item->id))
   {
      item->fraction = menu_setting_meter_fraction(&entry);
      item->slider = item->fraction >= 0.0f;
   }
   strlcpy(item->title, *title ? title : entry.path, sizeof(item->title));
   item->checked = (entry.flags & MENU_ENTRY_FLAG_CHECKED) != 0;
   strlcpy(item->value, item->checked ? "[x]" :
         entry.value, sizeof(item->value));
   if (item->id == MENU_ENUM_LABEL_VIDEO_HDR_SETTINGS)
   {
      unsigned mode = video_driver_hdr_main_mode();
      strlcpy(item->value,msg_hash_to_str(mode == 2 ? MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_SCRGB :
               mode == 1 ? MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_HDR10 :
               MENU_ENUM_LABEL_VALUE_VIDEO_HDR_MODE_OFF),sizeof(item->value));
   }
#ifdef HAVE_TEMPORAL_UPSCALER
   if (item->id == MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_QUALITY)
      strlcpy(item->title, msg_hash_to_str(MSG_QUICK_UPSCALER_QUALITY), sizeof(item->title));
   else if (item->id == MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_PRESET)
      strlcpy(item->title, msg_hash_to_str(MSG_QUICK_UPSCALER_PRESET), sizeof(item->title));
   else if (item->id == MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_SHARPNESS)
      strlcpy(item->title, msg_hash_to_str(MSG_QUICK_UPSCALER_SHARPNESS), sizeof(item->title));
   else if (hint && (item->id == MENU_ENUM_LABEL_VIDEO_DLSS_DIRECTORY ||
                     item->id == MENU_ENUM_LABEL_VIDEO_FSR_DIRECTORY ||
                     item->id == MENU_ENUM_LABEL_VIDEO_XESS_DIRECTORY) &&
         config_get_ptr()->bools.menu_show_full_paths)
   {
      /* The value column clips long paths and only says Default for
       * bundled runtimes. Show the driver's resolved path on focus. */
      enum video_temporal_upscaler kind = item->id == MENU_ENUM_LABEL_VIDEO_DLSS_DIRECTORY
            ? VIDEO_TEMPORAL_UPSCALER_DLSS
            : item->id == MENU_ENUM_LABEL_VIDEO_FSR_DIRECTORY
            ? VIDEO_TEMPORAL_UPSCALER_FSR : VIDEO_TEMPORAL_UPSCALER_XESS;
      size_t len = video_upscaler_dir(kind, path, sizeof(path));
      if (len && len < sizeof(path) && len < MENU_LABEL_MAX_LENGTH)
      {
#ifdef _WIN32
         pathname_conform_slashes_to_os(path);
#endif
         strlcpy(hint, path, MENU_LABEL_MAX_LENGTH);
      }
   }
   else if (item->id == MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER)
   {
      unsigned kind = config_get_ptr()->uints.video_temporal_upscaler;
      if (kind)
         strlcpy(item->value, video_upscaler_name((enum video_temporal_upscaler)kind),
               sizeof(item->value));
      if (hint)
      {
         enum video_upscaler_status status = video_upscaler_get_status(
               (enum video_temporal_upscaler)kind);
         if (status == VIDEO_UPSCALER_RUNTIME_MISSING)
         {
            enum msg_hash_enums dir = kind == VIDEO_TEMPORAL_UPSCALER_DLSS
                  ? MENU_ENUM_LABEL_VALUE_VIDEO_DLSS_DIRECTORY
                  : kind == VIDEO_TEMPORAL_UPSCALER_FSR
                  ? MENU_ENUM_LABEL_VALUE_VIDEO_FSR_DIRECTORY
                  : MENU_ENUM_LABEL_VALUE_VIDEO_XESS_DIRECTORY;
            snprintf(hint, MENU_LABEL_MAX_LENGTH,
                  msg_hash_to_str(MSG_QUICK_UPSCALER_RETRY), msg_hash_to_str(dir));
         }
         else
            strlcpy(hint, msg_hash_to_str(status == VIDEO_UPSCALER_CORE_UNUSED
                     ? MSG_QUICK_UPSCALER_UNUSED : MSG_QUICK_UPSCALER_SELECT),
                  MENU_LABEL_MAX_LENGTH);
      }
   }
#endif
}

/* The visibility page owns the actual settings and Back stack. */
enum quick_mode { QUICK_CLOSED, QUICK_EDIT, QUICK_ITEMS, QUICK_SORT, QUICK_RESET };
struct quick_sort_row
{
   char key[96], title[192];
   enum msg_hash_enums id;
};
static struct
{
   struct quick_sort_row rows[48];
   int count, index, picked;
   enum quick_mode mode;
} quick_editor;

static const enum msg_hash_enums quick_choices[] = {
   MSG_QUICK_EDIT_ITEMS, MSG_QUICK_EDIT_SORT, MSG_QUICK_EDIT_RESET
};

static bool quick_sort_begin(void)
{
   menu_rows_t list = {0};
   size_t i;
   quick_editor.count = 0;
   menu_displaylist_quick_sort_rows(&list, config_get_ptr());
   for (i = 0; i < list.size && i < ARRAY_SIZE(quick_editor.rows); i++)
   {
      const struct menu_row *source = &list.list[i];
      struct quick_sort_row *row = &quick_editor.rows[i];
      if (!source->label || !*source->label || strlen(source->label) >= sizeof(row->key))
         continue;
      row->id = (enum msg_hash_enums)source->entry_idx;
      /* Core Options normally gets its title from a driver callback. */
      strlcpy(row->title, row->id == MENU_ENUM_LABEL_CORE_OPTIONS ?
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_OPTIONS) :
            source->path && *source->path ? source->path : source->label,
            sizeof(row->title));
      strlcpy(row->key, source->label, sizeof(row->key));
      quick_editor.count++;
   }
   menu_rows_deinitialize(&list);
   return quick_editor.count != 0;
}

static void quick_move(int from, int to)
{
   struct quick_sort_row row = quick_editor.rows[from];
   if (from < to)
      memmove(quick_editor.rows+from, quick_editor.rows+from+1, (to-from)*sizeof(row));
   else if (from > to)
      memmove(quick_editor.rows+to+1, quick_editor.rows+to, (from-to)*sizeof(row));
   quick_editor.rows[to] = row;
}

/* Refill only visible positions in the saved sequence. Hidden and
 * core-specific items keep their positions across edits. */
static void quick_save_order(void)
{
   settings_t *settings = config_get_ptr();
   static char result[sizeof(settings->arrays.menu_quick_order)];
   const char *old = settings->arrays.menu_quick_order;
   int next = 0;
   size_t used = 0;
   while (*old || next < quick_editor.count)
   {
      int i;
      const char *key = old;
      size_t len = strcspn(old, ",");
      old += len;
      if (*old)
         old++;
      for (i = 0; i < quick_editor.count; i++)
         if (strlen(quick_editor.rows[i].key) == len &&
               !memcmp(key, quick_editor.rows[i].key, len))
            break;
      if (!len || i < quick_editor.count)
      {
         if (next >= quick_editor.count)
            continue;
         key = quick_editor.rows[next++].key;
         len = strlen(key);
      }
      if (used + len + 1 >= sizeof(result))
         return;
      if (used)
         result[used++] = ',';
      memcpy(result+used,key,len);
      used += len;
   }
   result[used] = 0;
   strlcpy(settings->arrays.menu_quick_order,result,sizeof(result));
}

static int quick_edit_count(void)
{
   return quick_editor.mode == QUICK_EDIT ? 3 :
         quick_editor.mode == QUICK_RESET ? 2 : quick_editor.count;
}

static void quick_edit_select(int index)
{
   if (quick_editor.picked >= 0)
      quick_move(quick_editor.index,index);
   quick_editor.index = index;
}

static void quick_sort_drag_end(bool commit)
{
   if (!quick_drag.sorting)
      return;
   if (quick_drag.moved && quick_editor.picked >= 0)
   {
      if (!commit)
         quick_edit_select(quick_editor.picked);
      else if (quick_editor.index != quick_editor.picked)
         quick_save_order();
      quick_editor.picked = -1;
   }
   quick_drag.sorting = false;
   quick_press = -1;
}

/* Keep the list still under the grab point. Only scroll at an edge,
 * one row at a time, independently of the display refresh rate. */
static void quick_sort_drag_to(const struct quick_column *col, int row, int y)
{
   int delta = y - quick_drag.y;
   int steps = (delta + (delta < 0 ? -row/2 : row/2)) / row;
   int target = quick_press + steps;
   retro_time_t now = menu_driver_get_current_time();
   if (!quick_drag.moved)
   {
      if (!steps)
         return;
      quick_editor.index = (int)quick_drag.start + quick_press;
      quick_editor.picked = quick_editor.index;
      quick_drag.moved = true;
      quick_drag.scroll_at = now + 300000;
   }
   if (now >= quick_drag.scroll_at)
   {
      if (y < row + row/3 && quick_drag.start)
         quick_drag.start--;
      else if (y > (col->count+1)*row-row/3 &&
               quick_drag.start + col->count < col->total)
         quick_drag.start++;
      quick_drag.scroll_at = now + 130000;
   }
   quick_edit_select((int)quick_drag.start + MAX(0, MIN(col->count-1, target)));
}

/* Paths here are identifiers only. The browser always opens a real row
 * from the current directory, never a path taken from configuration. */
static char quick_recent[4096];
static char quick_requested[PATH_MAX_LENGTH];

static void quick_normalize(char *path)
{
#ifdef _WIN32
   for (; *path; path++)
      if (*path == '\\')
         *path = '/';
#else
   (void)path;
#endif
}

/* Only the preset browser can confirm a preview. Its paths use forward
 * slashes, while the file action may supply native separators. */
bool menu_quick_shader_preview_matches(const char *path)
{
   static char selected[PATH_MAX_LENGTH];
   shader_load_deferred_t *load = &video_state_get_ptr()->shader_deferred;
   if (!path || !*quick_candidate || !menu_quick_active() ||
         video_driver_thread_wrapper_active() ||
         config_get_ptr()->bools.video_shader_watch_files ||
         strlcpy(selected, path, sizeof(selected)) >= sizeof(selected))
      return false;
   quick_normalize(selected);
   if (!string_is_equal(selected, quick_candidate) || load->next)
      return false;
   if (load->preview)
      return load->state == SHADER_LOAD_COMPILING &&
            !retro_atomic_load_acquire_int(&load->cancel) &&
            string_is_equal(selected, load->preset_path);
   return quick_preview_active && load->state == SHADER_LOAD_IDLE;
}

/* The driver takes ownership of the running chain. Leave it out of
 * preview cleanup when the browser disappears on the next frame. */
bool menu_quick_shader_preview_take(char **path)
{
   if (!video_state_get_ptr()->shader_deferred.confirm_preview ||
         !string_is_equal(*path, quick_candidate))
      return false;
   free(*path);
   *path = NULL;
   quick_preview_active = false;
   return true;
}

bool menu_quick_shader_collection(const char *path)
{
   return path && (string_is_equal(path, QUICK_SHADER_FAVORITES) ||
         string_is_equal(path, QUICK_SHADER_RECENT));
}

/* Collection rows carry the full path, even for identically named
 * presets in different directories. Only offer the driver's formats. */
void menu_quick_shader_collect(menu_rows_t *list, const char *path, const char *extensions)
{
   settings_t *settings = config_get_ptr();
   bool recent = string_is_equal(path, QUICK_SHADER_RECENT);
   const char *paths = recent ? quick_recent : settings->arrays.menu_shader_favorites;
   if (settings->bools.kiosk_mode_enable || (recent && !settings->bools.history_list_enable))
      return;
   while (*paths)
   {
      size_t len = strcspn(paths,"|");
      if (len && len < PATH_MAX_LENGTH)
      {
         static char full[PATH_MAX_LENGTH];
         const char *format = extensions;
         const char *ext;
         memcpy(full,paths,len);
         full[len] = 0;
         ext = path_get_extension(full);
         while (format && *format)
         {
            size_t n = strcspn(format,"|");
            if (n == strlen(ext) && string_starts_with_case_insensitive(format,ext))
            {
               if (path_is_absolute(full) && path_is_valid(full))
                  menu_entries_append(list,full,"",MSG_UNKNOWN,
                        FILE_TYPE_SHADER_PRESET,0,0,NULL);
               break;
            }
            format += n;
            if (*format)
               format++;
         }
      }
      paths += len;
      if (*paths)
         paths++;
   }
}

static bool quick_preset_path(char *out, const char *directory, const char *name)
{
   if (menu_quick_shader_collection(directory))
      return name && strlcpy(out,name,PATH_MAX_LENGTH) < PATH_MAX_LENGTH;
   if (!directory || !name || !*name ||
         fill_pathname_join_special(out,directory,name,PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
      return false;
   quick_normalize(out);
   return !strchr(out,'|');
}

static const char *quick_saved(const char *paths, const char *path)
{
   size_t len = strlen(path);
   while (*paths)
   {
      size_t n = strcspn(paths,"|");
      if (n == len && !memcmp(paths,path,n))
         return paths;
      paths += n;
      if (*paths)
         paths++;
   }
   return NULL;
}

static bool quick_bookmark(char *paths, size_t capacity, const char *path, bool favorite)
{
   const char *match = quick_saved(paths,path);
   size_t len = strlen(path);
   size_t used;
   if (match)
   {
      size_t offset = match-paths;
      const char *next = match+len;
      if (*next)
         next++;
      else if (offset)
         offset--;
      memmove(paths+offset,next,strlen(next)+1);
      if (favorite)
         return true;
   }
   used = strlen(paths);
   if (!favorite)
   {
      /* Keep at most five recently applied presets in this session. */
      unsigned count = 0;
      size_t i;
      for (i = 0; i < used; i++)
         if (paths[i] == '|' && ++count == 4)
            used = i;
      while (used && len+used+2 > capacity)
      {
         while (used && paths[used-1] != '|')
            used--;
         if (used)
            used--;
      }
   }
   if (len + !!used + used >= capacity)
      return false;
   if (used)
   {
      memmove(paths+len+1,paths,used);
      paths[len] = '|';
   }
   memcpy(paths,path,len);
   paths[len+!!used+used] = 0;
   return true;
}

/* Place pins, then recent presets, after the directory entries. */
void menu_quick_preset_order(menu_rows_t *list, const char *directory)
{
   settings_t *settings = config_get_ptr();
   size_t dst = 0;
   unsigned group;
   static char prefix[PATH_MAX_LENGTH];
   size_t prefix_len;
   if (!menu_quick_active() || !quick_preset_path(prefix,directory,"_"))
      return;
   /* Only the first Load Preset page gets the two shortcuts. */
   {
      menu_rows_t *stack = MENU_LIST_GET(menu_state_get_ptr()->entries.list,0);
      if (stack && stack->size >= 2 &&
            !string_is_equal(stack->list[stack->size-2].label,MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR))
      {
         if (settings->bools.history_list_enable && *quick_recent)
            menu_entries_prepend(list,msg_hash_to_str(MSG_QUICK_SHADER_RECENT),
                  QUICK_SHADER_RECENT,MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY,FILE_TYPE_DIRECTORY,0,0);
         menu_entries_prepend(list,msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB),
               QUICK_SHADER_FAVORITES,MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY,FILE_TYPE_DIRECTORY,0,0);
      }
   }
   prefix_len = strlen(prefix)-1;
   while (dst < list->size && list->list[dst].type != FILE_TYPE_SHADER_PRESET)
      dst++;
   for (group = 0; group < 2 && dst < list->size; group++)
   {
      const char *paths = group ? quick_recent : settings->arrays.menu_shader_favorites;
      if (group && !settings->bools.history_list_enable)
         break;
      while (*paths)
      {
         size_t i, n = strcspn(paths,"|");
         if (n > prefix_len && !memcmp(paths,prefix,prefix_len))
         {
            const char *name = paths+prefix_len;
            size_t len = n-prefix_len;
            for (i = dst; i < list->size; i++)
            {
               struct menu_row row = list->list[i];
               if (row.type != FILE_TYPE_SHADER_PRESET || !row.path ||
                     strlen(row.path) != len || memcmp(row.path,name,len))
                  continue;
               if (i > dst)
                  memmove(list->list+dst+1,list->list+dst,(i-dst)*sizeof(row));
               list->list[dst++] = row;
               break;
            }
         }
         paths += n;
         if (*paths)
            paths++;
      }
   }
}

bool menu_quick_edit_action(enum menu_action *input)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *stack = MENU_LIST_GET(st->entries.list,0);
   menu_rows_t *list = MENU_LIST_GET_SELECTION(st->entries.list,0);
   enum menu_action action = *input;
   size_t i;
   int index = quick_editor.index;
   if (action != MENU_ACTION_NOOP)
      quick_drag.glide = 0;
   if (quick_drag.sorting && action != MENU_ACTION_NOOP)
   {
      if (action == MENU_ACTION_CANCEL)
         quick_sort_drag_end(false);
      return true;
   }
   if (!stack || !list || !stack->size || !list->size)
      return false;
#ifdef HAVE_TEMPORAL_UPSCALER
   if (quick_main.upscale_compare)
   {
      if (action == MENU_ACTION_CANCEL)
         quick_upscale_preview(false, false);
      else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         quick_upscale_preview(true, action == MENU_ACTION_LEFT);
      else if (action == MENU_ACTION_OK || action == MENU_ACTION_SCAN)
         quick_upscale_preview(true, !quick_main.original);
      return action != MENU_ACTION_NOOP;
   }
   if (quick_main.upscale_action && action == MENU_ACTION_SCAN &&
         st->selection_ptr < list->size &&
         string_is_equal(list->list[st->selection_ptr].label,
               MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_STR))
   {
      quick_upscale_preview(true, true);
      return true;
   }
#endif
   if (action != MENU_ACTION_NOOP && !quick_editor.mode)
   {
      settings_t *settings = config_get_ptr();
      int slot = settings->ints.state_slot;
      retro_time_t now = menu_driver_get_current_time();
      bool pending = quick_overwrite_until > now;
      quick_overwrite_until = 0;
      if (pending && action == MENU_ACTION_CANCEL)
         return true;
      if (pending && action == MENU_ACTION_OK && !quick_overwrite_matches(settings))
         return true;
      /* Auto-index advances before writing. For a manual save, check
       * the actual target even outside the picker range: another
       * process may have populated a slot we cached as empty. */
      if (!pending && action == MENU_ACTION_OK && st->selection_ptr < list->size &&
            string_is_equal(list->list[st->selection_ptr].label, MENU_ENUM_LABEL_SAVE_STATE_STR) &&
            !settings->bools.savestate_auto_index && runloop_savestate_exists(slot))
      {
         /* A newly occupied slot needs its date and actions back
          * even if the user cancels the overwrite. */
         if (quick_main.preview_slot == slot && !quick_main.slot_saved &&
               !quick_main.slot_overwrite)
            runloop_savestate_files_changed();
         quick_overwrite_slot = slot;
         strlcpy(quick_overwrite_base, runloop_state_get_ptr()->name.savestate,
               sizeof(quick_overwrite_base));
         quick_overwrite_until = now + 8000000;
         return true;
      }
   }
   if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
   {
      if (quick_compare)
         quick_compare_pending = quick_compare;
   }
   else if (quick_compare_pending && action != MENU_ACTION_NOOP)
   {
      quick_compare_pending = 0;
      /* Back exits comparison even during the preview delay. */
      if (action == MENU_ACTION_CANCEL)
         return true;
   }
   if (quick_preview_active && quick_split_available && *quick_candidate && quick_main.preset_browser &&
         st->selection_ptr < list->size &&
         list->list[st->selection_ptr].type == FILE_TYPE_SHADER_PRESET)
   {
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         int step = action == MENU_ACTION_LEFT ? -5 : 5;
         quick_compare = quick_compare ? MAX(5, MIN(95, quick_compare + step)) : 50;
         return true;
      }
      if (quick_compare && action == MENU_ACTION_CANCEL)
      {
         quick_compare = 0;
         return true;
      }
      if (action != MENU_ACTION_NOOP)
         quick_compare = 0;
   }
   if ((action == MENU_ACTION_START || action == MENU_ACTION_OK) &&
         st->selection_ptr < list->size &&
         list->list[st->selection_ptr].type == FILE_TYPE_SHADER_PRESET &&
         string_is_equal(stack->list[stack->size-1].label,MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR))
   {
      static char full[PATH_MAX_LENGTH];
      settings_t *settings = config_get_ptr();
      if (!settings->bools.kiosk_mode_enable && quick_preset_path(full,
               stack->list[stack->size-1].path,list->list[st->selection_ptr].path))
      {
         if (action == MENU_ACTION_START)
         {
            if (!quick_bookmark(settings->arrays.menu_shader_favorites,
                     sizeof(settings->arrays.menu_shader_favorites),full,true))
            {
               const char *msg = msg_hash_to_str(MSG_ADD_TO_FAVORITES_FAILED);
               runloop_msg_queue_push(msg,strlen(msg),1,120,true,NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT,MESSAGE_QUEUE_CATEGORY_INFO);
            }
            else if (string_is_equal(stack->list[stack->size-1].path, QUICK_SHADER_FAVORITES))
               st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
            return true;
         }
         if (settings->bools.history_list_enable)
            strlcpy(quick_requested,full,sizeof(quick_requested));
      }
   }
   if (stack->size == quick_root_depth && action == MENU_ACTION_OK &&
         st->selection_ptr == list->size-1 &&
         string_is_equal(list->list[list->size-1].label,MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS_STR))
   {
      quick_editor.mode = QUICK_EDIT;
      quick_editor.index = 0;
      quick_editor.picked = -1;
      return false;
   }
   if (!quick_editor.mode || stack->size != quick_root_depth+1 ||
         !string_is_equal(stack->list[stack->size-1].label,
            MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST_STR))
      return false;
   if (action == MENU_ACTION_CANCEL)
   {
      if (quick_editor.mode == QUICK_EDIT)
      {
         quick_editor.mode = QUICK_CLOSED;
         return false;
      }
      if (quick_editor.picked >= 0)
      {
         quick_edit_select(quick_editor.picked);
         quick_editor.picked = -1;
      }
      else
      {
         quick_editor.index = quick_editor.mode - QUICK_ITEMS;
         quick_editor.mode = QUICK_EDIT;
      }
      return true;
   }
   if (quick_editor.mode == QUICK_ITEMS)
      return false;
   if (action == MENU_ACTION_UP && index > 0)
      quick_edit_select(index-1);
   else if (action == MENU_ACTION_DOWN && index+1 < quick_edit_count())
      quick_edit_select(index+1);
   else if (action == MENU_ACTION_OK)
   {
      if (quick_editor.mode == QUICK_EDIT)
      {
         if (index == 1 && !quick_sort_begin())
            return true;
         quick_editor.mode = (enum quick_mode)(QUICK_ITEMS+index);
         quick_editor.index = 0;
         menu_tiles_select(0);
      }
      else if (quick_editor.mode == QUICK_SORT)
      {
         if (quick_editor.picked < 0)
            quick_editor.picked = index;
         else
         {
            quick_save_order();
            quick_editor.picked = -1;
         }
      }
      else if (index == 0)
      {
         quick_editor.mode = QUICK_EDIT;
         quick_editor.index = 2;
      }
      else
      {
         for (i = 0; i < list->size; i++)
         {
            const menu_file_list_cbs_t *cb = (const menu_file_list_cbs_t*)list->list[i].actiondata;
            if (cb && cb->setting && cb->setting->type == ST_BOOL)
               menu_setting_reset_to_default(cb->setting);
         }
         config_get_ptr()->arrays.menu_quick_order[0] = 0;
         quick_editor.mode = QUICK_CLOSED;
         *input = MENU_ACTION_CANCEL;
         return false;
      }
   }
   return true;
}

static void quick_edit_column(struct quick_column *col, enum quick_mode mode, int index)
{
   int i;
   col->pinned = false;
   col->sorting = mode == QUICK_SORT;
   col->moving = col->sorting && quick_editor.picked >= 0;
   col->total = mode == QUICK_EDIT ? 3 : quick_edit_count();
   col->count = (int)MIN(col->total,QUICK_ROWS);
   col->start = MIN(MAX(index-QUICK_ROWS/2,0),(int)col->total-col->count);
   if (col->sorting && quick_drag.sorting)
      col->start = quick_drag.start;
   col->focus = index-(int)col->start;
   for (i = 0; i < col->count; i++)
   {
      struct quick_item *item = &col->items[i];
      int n = (int)col->start+i;
      const char *title;
      quick_item_reset(item);
      if (mode == QUICK_SORT)
      {
         item->id = quick_editor.rows[n].id;
         title = quick_editor.rows[n].title;
      }
      else if (mode == QUICK_RESET)
         title = msg_hash_to_str(n ? MENU_ENUM_LABEL_VALUE_YES : MENU_ENUM_LABEL_VALUE_NO);
      else
      {
         item->id = n == 2 ? MENU_ENUM_LABEL_RESTART_CONTENT :
               n == 0 ? MENU_ENUM_LABEL_CORE_OPTIONS : MSG_QUICK_EDIT_SORT;
         title = msg_hash_to_str(quick_choices[n]);
         strlcpy(item->value,"...",sizeof(item->value));
      }
      strlcpy(item->title,title,sizeof(item->title));
   }
}

static float quick_progress(retro_time_t elapsed)
{
   float t = elapsed <= 0 ? 0.0f : elapsed >= 180000 ? 1.0f : elapsed / 180000.0f;
   return 1.0f - (1.0f-t)*(1.0f-t)*(1.0f-t);
}

/* The pinned Edit tile is outside both the track and its range. */
static int quick_thumb(const struct quick_column *col, int row, int *height)
{
   int track = (col->count - col->pinned) * row;
   *height = MAX(MAX(1, row/16), (int)((size_t)track *
         (col->count - col->pinned) / (col->total - col->pinned)));
   return row + (int)((track - *height) * col->start / (col->total - col->count));
}

static bool quick_custom_list(void)
{
   return quick_editor.mode && quick_editor.mode != QUICK_ITEMS;
}

static void quick_scroll_to(struct menu_state *st, int64_t index)
{
   bool custom = quick_custom_list();
   menu_rows_t *list = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   size_t count = custom ? (size_t)quick_edit_count() : (list ? list->size : 0);
   if (!count)
      return;
   index = MAX(0, MIN(index, (int64_t)count - 1));
   if (custom)
      quick_edit_select((int)index);
   else
      menu_tiles_select((size_t)index);
}

/* Keep the grab point fixed even if the pointer leaves the narrow bar.
 * The list normally centres its selection, so select the middle row of
 * the requested window except at the two ends. */
static void quick_drag_to(struct menu_state *st, const struct quick_column *col,
      int row, int y)
{
   int rows = col->count - col->pinned;
   int delta = quick_drag.y - y;
   int64_t first, last = (int64_t)col->total - col->count;
   if (last <= 0 || !rows)
      return;
   if (quick_drag.bar)
   {
      int height, travel, pos;
      quick_thumb(col, row, &height);
      travel = rows * row - height;
      if (travel <= 0)
         return;
      pos = MAX(0, MIN(travel, y - row - quick_drag.offset));
      first = (last * pos + travel/2) / travel;
   }
   else
   {
      int steps = (delta + (delta < 0 ? -row/2 : row/2)) / row;
      if (!steps && !quick_drag.moved)
         return;
      first = MAX(0, MIN(last, (int64_t)quick_drag.start + steps));
   }
   if (first == (int64_t)quick_drag.start)
   {
      if (quick_drag.moved)
         quick_scroll_to(st, quick_drag.index);
      return;
   }
   quick_drag.moved = true;
   quick_scroll_to(st, !first ? 0 : first == last ?
         last + rows - 1 : first + rows/2);
}

/* Sample recent motion in pixels per microsecond. A pause or reversal
 * discards the old velocity, including when a swipe ends in a hold. */
static void quick_track_touch(int y, retro_time_t now)
{
   retro_time_t elapsed = now - quick_drag.last_motion;
   int delta = y - quick_drag.last_y;
   if (!delta || elapsed <= 0)
      return;
   if (elapsed > 100000)
      quick_drag.speed = 0.0f;
   else
   {
      float speed = (float)delta / MAX(elapsed, 4000);
      quick_drag.speed = speed * quick_drag.speed > 0.0f
            ? 0.6f * speed + 0.4f * quick_drag.speed : speed;
   }
   quick_drag.last_motion = now;
   quick_drag.last_y = y;
}

static bool quick_update(struct menu_state *st, unsigned dims, bool blocked, bool software)
{
   struct quick_page *q = &quick_main;
   menu_rows_t *stack = st->entries.list ? MENU_LIST_GET(st->entries.list, 0) : NULL;
   menu_rows_t *list = stack ? MENU_LIST_GET_SELECTION(st->entries.list, 0) : NULL;
   size_t depth = stack ? stack->size : 0;
   size_t selected = st->selection_ptr;
   size_t level;
   struct quick_column *col;
   int i, w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   bool changed;
   float expand;
   int root_width, panel_limit, target;
   int rows = QUICK_ROWS;
   unsigned visible_images = 0;
   uint32_t preview_hash = 0;
   bool dropdown = false;
   bool tuning, presets, candidate = false;
   static char running[PATH_MAX_LENGTH];
   bool parameter_title = false;
   retro_time_t now = menu_driver_get_current_time();
   unsigned pos = st->input_state.pointer.pos;
#ifdef HAVE_OVERLAY
   /* The Quick Menu completes the frame before the driver can draw
    * the layout editor. Yield while the canvas owns the input. */
   if (menu_overlay_canvas_visible())
      goto inactive;
#endif
   /* The confirmation pushes a new stack entry before its text arrives.
    * Keep the published page and previews, but release all picker input. */
   if (!software && !q->pix16 && st->dialog_st.confirm_cmd &&
         !blocked && dims == q->dims && retro_atomic_load_acquire_int(&quick_visible))
   {
      quick_press = -1;
      quick_drag.glide = 0;
      retro_atomic_store_release_int(&quick_visible, QUICK_BACKDROP);
      return true;
   }
   if (!depth || !list || selected >= list->size || blocked || w < 160 || h < 120 ||
         config_get_ptr()->bools.menu_quick_classic || (!software && !disp_get_ptr()->dispctx) ||
         menu_input_dialog_get_display_kb() || !st->driver_data ||
         BIT64_GET(st->driver_data->state, MENU_STATE_RENDER_MESSAGEBOX))
      goto inactive;

#if defined(HAVE_OVERLAY) && defined(HAVE_OZONE)
   /* Ozone Home puts Browse first in its visual overlay picker and
    * handles tile actions itself. Keep the parent Quick Menu on Back. */
   if (list->list[0].type == FILE_TYPE_OVERLAY_BROWSE
         && st->driver_ctx == &menu_ctx_ozone
         && !config_get_ptr()->uints.menu_ozone_main_menu_layout
         && !config_get_ptr()->bools.kiosk_mode_enable)
      goto inactive;
#endif
   quick_root_depth = menu_quick_stack_root(stack, st->driver_data);
   if (!quick_root_depth)
      goto inactive;
   level = depth - quick_root_depth;
   presets = level >= 2 && string_is_equal(stack->list[depth-1].label,
         MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_STR);
   q->preset_browser = presets;
   q->compare_action = q->favorite_action = false;
   q->compare_right = MENU_SYMBOL_NONE;
   q->upscale_action = false;
   q->shader_picker = level >= 2 &&
         (list->list[0].type == MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PARAM ||
          list->list[0].type == MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PRESET_PARAM);
   tuning = q->shader_picker || (level >= 2 && menu_shader_parameter_type(list->list[0].type));
   if (level != 1 || !string_is_equal(stack->list[depth-1].label,
            MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST_STR))
      quick_editor.mode = QUICK_CLOSED;
   if (quick_editor.mode > QUICK_EDIT)
      level = 2;
   if (quick_editor.mode && quick_editor.mode != QUICK_ITEMS)
      selected = quick_editor.index;
   if (list->browser_sortable || list->browser_preview ||
         string_is_equal(stack->list[depth-1].label, MENU_ENUM_LABEL_CUSTOM_BIND_STR) ||
         string_is_equal(stack->list[depth-1].label, MENU_ENUM_LABEL_CUSTOM_BIND_ALL_STR) ||
         string_is_equal(stack->list[depth-1].label, MENU_ENUM_LABEL_INFO_SCREEN_STR) ||
         string_is_equal(stack->list[depth-1].label, MENU_ENUM_LABEL_HELP_STR))
      goto inactive;
   changed = !retro_atomic_load_acquire_int(&quick_visible) || q->level != level || q->dims != dims;
   col = level ? &q->child : &q->root;
   if (changed)
   {
      quick_sort_drag_end(false);
      quick_drag.glide = 0;
      quick_start_edge = menu_quick_active() && q->dims == dims
            ? q->left + q->slide + q->width : 0;
      quick_opened = now;
      quick_press = -1;
   }
   if (quick_press >= 0 && (st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED) &&
         (quick_drag.bar || (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED)) &&
         (unsigned)VIDEO_POS_Y(pos) < (unsigned)h)
   {
      if (quick_drag.sorting)
         quick_sort_drag_to(col, q->row, VIDEO_POS_Y(pos));
      else
      {
         if (!quick_drag.bar && st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN)
            quick_track_touch(VIDEO_POS_Y(pos), now);
         quick_drag_to(st, col, q->row, VIDEO_POS_Y(pos));
      }
      selected = quick_custom_list() ? (size_t)quick_editor.index : st->selection_ptr;
   }
   else if (quick_drag.glide)
   {
      retro_time_t elapsed = now - quick_drag.released;
      if (elapsed < 0 || col->total != list->size || quick_custom_list())
         quick_drag.glide = 0;
      else
      {
         /* Integrate linear deceleration from the release position. */
         float t = MIN(1.0f, elapsed / 300000.0f);
         int y = quick_drag.last_y + (int)(quick_drag.glide * t * (2.0f-t));
         quick_drag_to(st, col, q->row, y);
         selected = st->selection_ptr;
         if (t >= 1.0f || (!selected && quick_drag.glide > 0) ||
               (selected + 1 + col->pinned >= list->size && quick_drag.glide < 0))
            quick_drag.glide = 0;
      }
   }
   if (quick_overwrite_until && (now >= quick_overwrite_until ||
         !quick_overwrite_matches(config_get_ptr()) ||
         !string_is_equal(list->list[selected].label, MENU_ENUM_LABEL_SAVE_STATE_STR)))
      quick_overwrite_until = 0;
   if (changed || col->start + col->focus != selected)
      quick_selected = now;
   if (level < 2)
      q->middle.count = 0;
   else if (quick_editor.mode)
   {
      quick_edit_column(&q->middle,QUICK_EDIT,quick_editor.mode-QUICK_ITEMS);
      strlcpy(q->middle_title,msg_hash_to_str(MSG_REMOTE_PAD_EDIT),sizeof(q->middle_title));
   }
   else if (q->level == 1 && level == 2)
   {
      size_t parent = stack->list[quick_root_depth+1].directory_ptr;
      q->middle = q->child;
      if (parent >= q->middle.start && parent - q->middle.start < (size_t)q->middle.count)
         q->middle.focus = (int)(parent - q->middle.start);
      strlcpy(q->middle_title, q->title, sizeof(q->middle_title));
   }
   if (level && changed)
   {
      size_t parent = stack->list[quick_root_depth].directory_ptr;
      if (q->root.pinned && parent == q->root.total-1)
         q->root.focus = q->root.count-1;
      else if (parent >= q->root.start && parent - q->root.start < (size_t)q->root.count)
         q->root.focus = (int)(parent - q->root.start);
   }
   q->pix16 = string_is_equal(st->driver_ctx->ident, "pix16");
   q->dims = dims;
   q->level = level;
   q->row = MIN(h / (QUICK_ROWS + 2), w / 8);
   expand = quick_progress(now - quick_opened);
   q->focus = quick_progress(now - quick_selected);

   /* Keep at least a fifth of the game uncovered. Hold the root tiles
    * in place when both columns fit, otherwise retain their icon rail. */
   root_width = MIN(6*q->row, w*3/5);
   panel_limit = w*4/5;
   /* Fixed-width bitmap captions need more room than scalable text. */
   q->left = level ? (level == 1 && panel_limit >= root_width + (software ? 8 : 6)*q->row
         ? root_width : q->row) : 0;
   q->rail = q->left;
   target = level ? MIN(panel_limit, q->left + 9*q->row) : root_width;
   /* Leave the game visible for live shader comparisons. Keep the
    * root rail and full parameter width, including in the value picker. */
   if (level >= 2 && !tuning && !presets)
   {
      /* Keep the first submenu beside the active list when there is
       * enough room for both labels and values. */
      target = MIN(panel_limit, 17*q->row);
      if (q->middle.count && target >= 13*q->row)
         q->left += MIN(7*q->row, target - 8*q->row);
   }
   q->slide = 0;
   if (quick_start_edge)
   {
      int edge = quick_start_edge + (int)((target - quick_start_edge)*expand);
      q->width = MAX(0, edge - q->left);
   }
   else
   {
      q->slide = (int)((1.0f-expand)*(target-q->left)*0.18f);
      q->width = target - q->left - 2*q->slide;
   }
   q->mouse_x = VIDEO_POS_X(pos);
   q->mouse_y = VIDEO_POS_Y(pos);
   q->preview_slot = MENU_SAVESTATE_ROW_NONE;
   q->preview_width = 0;
   q->preset[0] = 0;
   running[0] = 0;
#ifdef HAVE_TEMPORAL_UPSCALER
   if (level && string_is_equal(stack->list[depth-1].label,
            MENU_ENUM_LABEL_DEFERRED_VIDEO_SCALING_SETTINGS_LIST_STR))
   {
      enum video_temporal_upscaler kind = (enum video_temporal_upscaler)
            config_get_ptr()->uints.video_temporal_upscaler;
      if (kind && kind < VIDEO_TEMPORAL_UPSCALER_LAST)
      {
         quick_upscaler_status(q, kind, true);
         if (string_is_equal(list->list[selected].label,
                  MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER_STR) &&
               !config_get_ptr()->bools.menu_pause_libretro &&
               video_upscaler_get_status(kind) == VIDEO_UPSCALER_ACTIVE)
         {
            q->compare_action = q->upscale_action = true;
            quick_action_label(q, 1, MENU_ACTION_SCAN, msg_hash_to_str(MSG_QUICK_COMPARE));
            if (q->upscale_compare)
               strlcpy(q->preset, video_upscaler_name(kind), sizeof(q->preset));
         }
      }
   }
#endif
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   /* Show the running preset, even when the pass list has pending edits. */
   if (level && config_get_ptr()->bools.video_shader_enable &&
         (presets || tuning || string_is_equal(list->list[0].label,MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE_STR)))
   {
      video_shader_ctx_t live = {0};
      video_shader_driver_get_current_shader(&live);
      if (q->shader_picker && live.data)
      {
         /* Each choice stores its parent parameter type in entry_idx. */
         unsigned base = list->list[0].type == MENU_SETTING_DROPDOWN_ITEM_VIDEO_SHADER_PARAM
               ? MENU_SETTINGS_SHADER_PARAMETER_0 : MENU_SETTINGS_SHADER_PRESET_PARAMETER_0;
         size_t index = list->list[0].entry_idx - base;
         if (index < live.data->num_parameters && *live.data->parameters[index].desc)
         {
            strlcpy(q->title,live.data->parameters[index].desc,sizeof(q->title));
            parameter_title = true;
         }
      }
      if (live.data && *live.data->loaded_preset_path)
      {
         strlcpy(running,live.data->loaded_preset_path,sizeof(running));
         quick_normalize(running);
         strlcpy(q->preset,path_basename(running),sizeof(q->preset));
         if (*quick_requested && string_is_equal(quick_requested,running))
         {
            if (config_get_ptr()->bools.history_list_enable)
               quick_bookmark(quick_recent,sizeof(quick_recent),running,false);
            quick_requested[0] = 0;
         }
      }
   }
#endif
   q->slot_picker = false;
   if (level && !quick_editor.mode)
   {
      int slot = menu_savestate_row_slot(selected, config_get_ptr()->ints.state_slot, &dropdown);
      q->slot_picker = dropdown;
      q->preview_slot = slot;
      if (slot != MENU_SAVESTATE_ROW_NONE && config_get_ptr()->bools.savestate_thumbnail_enable)
      {
         /* A wide picker leaves the Save States actions in the middle.
          * Otherwise reserve a stable space below the active rows. */
         bool beside = dropdown && q->left > q->rail && q->middle.count <= 6;
         int width = beside ? q->left - q->rail : q->width;
         int start = beside ? q->rail : q->left + q->slide;
         if (dropdown && !beside)
            rows = 6;
         if ((beside || dropdown || list->size <= 6) && width >= 3*q->row)
         {
            q->preview_width = MIN(width - q->row/2, 5*q->row);
            q->preview_height = 3*q->row + (software ? 0 : (int)(q->focus*q->row*0.75f));
            q->preview_x = start + (width-q->preview_width)/2;
            q->preview_y = 9*q->row - q->preview_height/2;
         }
      }
   }
   if (!software && q->preview_width)
      preview_hash = runloop_savestate_name_hash(runloop_state_get_ptr()->name.savestate);
   q->slot_preview = q->slot_saved = false;
   q->slot_overwrite = quick_overwrite_until != 0;
   if (q->preview_slot != MENU_SAVESTATE_ROW_NONE)
   {
      if (!q->slot_picker && !quick_overwrite_until)
         q->slot_saved = runloop_state_slot_mtime(
               runloop_state_get_ptr()->name.savestate, q->preview_slot) != 0;
      for (i = 0; i < 2; i++)
      {
         enum menu_action action = q->slot_overwrite
               ? (i ? MENU_ACTION_OK : MENU_ACTION_CANCEL)
               : (i ? MENU_ACTION_SCAN : MENU_ACTION_SEARCH);
         const char *verb = msg_hash_to_str(q->slot_overwrite
               ? (i ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CONFIRM
                    : MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL)
               : (i ? MENU_ENUM_LABEL_VALUE_DELETE
                    : MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_FULLSCREEN));
         quick_action_label(q, i, action, verb);
      }
   }
   if (quick_editor.mode && quick_editor.mode != QUICK_ITEMS)
   {
      quick_edit_column(col,quick_editor.mode,quick_editor.index);
      strlcpy(q->title,msg_hash_to_str(quick_editor.mode == QUICK_EDIT ?
               MSG_REMOTE_PAD_EDIT : quick_choices[quick_editor.mode-QUICK_ITEMS]),sizeof(q->title));
      q->hint[0] = 0;
      if (quick_editor.mode == QUICK_SORT)
         strlcpy(q->hint,msg_hash_to_str(quick_editor.picked < 0 ?
                  MSG_QUICK_EDIT_PICK : MSG_QUICK_EDIT_MOVE),sizeof(q->hint));
      else if (quick_editor.mode == QUICK_RESET)
         strlcpy(q->hint,msg_hash_to_str(MSG_QUICK_EDIT_CONFIRM),sizeof(q->hint));
      goto publish;
   }
   col->sorting = col->moving = false;
   col->total = list->size;
   /* Edit stays last in the actual list for normal navigation, but
    * occupies a fixed row outside the scrolling viewport. */
   col->pinned = !level && string_is_equal(list->list[list->size-1].label,
         MENU_ENUM_LABEL_QUICK_MENU_VIEWS_SETTINGS_STR);
   if (col->pinned)
      rows--;
   col->count = (int)MIN(list->size - col->pinned, (size_t)rows);
   col->start = selected > (size_t)rows/2 ? MIN(selected-rows/2, list->size-col->count-col->pinned) : 0;
   col->focus = (int)(selected - col->start);
   q->hint[0] = 0;
   for (i = 0; i < col->count; i++)
   {
      size_t row = col->start + i;
      struct quick_item *item = &col->items[i];
      char *hint = i == col->focus && config_get_ptr()->bools.menu_show_sublabels
            ? q->hint : NULL;
      unsigned type = list->list[row].type;
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
            list->list[row].actiondata;
      const char *action = !level && !hint ? menu_cbs_plain_action_value(cbs) : NULL;
      bool preset = presets && type == FILE_TYPE_SHADER_PRESET;
      /* Slot dates and shader parameter choices are formatted when the
       * list is built. Presets get their filename and format below.
       * Resolve focused help through the normal callbacks. */
      if (!hint && list->list[row].path && (action || preset || q->shader_picker ||
               (q->slot_picker && (type == MENU_SETTING_DROPDOWN_SETTING_INT_ITEM ||
                     type == MENU_SETTING_ACTION_STATE_SLOT_RUN))))
      {
         quick_item_reset(item);
         item->file_type = type;
         item->id = cbs ? (enum msg_hash_enums)cbs->enum_idx : MSG_UNKNOWN;
         item->checked = cbs && cbs->checked;
         if (!preset)
         {
            strlcpy(item->title,list->list[row].path,sizeof(item->title));
            if (item->checked)
               strlcpy_lit(item->value,"[x]",sizeof(item->value));
            else if (action && *action)
               strlcpy(item->value,action,sizeof(item->value));
         }
      }
      else
         quick_capture(item,row,hint);
   }
   if (quick_overwrite_until)
   {
      struct quick_item *item = &col->items[col->focus];
      char number[16];
      if (quick_overwrite_slot >= 0)
         snprintf(number,sizeof(number),"#%d",quick_overwrite_slot);
      snprintf(item->title,sizeof(item->title),"%s  %s",
            quick_overwrite_slot < 0 ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO) : number,
            msg_hash_to_str(MSG_QUICK_SAVE_OVERWRITE));
      strlcpy(q->hint, msg_hash_to_str(MSG_QUICK_SAVE_AGAIN), sizeof(q->hint));
   }
#ifdef HAVE_TEMPORAL_UPSCALER
   /* The dropdown stores the setting ID in its label and the actual
    * mode in entry_idx. MetalFX, for example, need not be row four. */
   if (level && list->list[0].type == MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM &&
         list->list[0].label && string_to_unsigned(list->list[0].label) ==
               MENU_ENUM_LABEL_VIDEO_TEMPORAL_UPSCALER)
   {
      static const struct
      {
         unsigned icon;
         enum msg_hash_enums hint;
      } modes[VIDEO_TEMPORAL_UPSCALER_LAST] = {
         { QUICK_ICON_NATIVE,  MSG_QUICK_UPSCALER_HINT_OFF },
         { QUICK_ICON_DLSS,    MSG_QUICK_UPSCALER_HINT_DLSS },
         { QUICK_ICON_FSR,     MSG_QUICK_UPSCALER_HINT_FSR },
         { QUICK_ICON_XESS,    MSG_QUICK_UPSCALER_HINT_XESS },
         { QUICK_ICON_METALFX, MSG_QUICK_UPSCALER_HINT_METALFX }
      };
      for (i = 0; i < col->count; i++)
      {
         struct quick_item *item = &col->items[i];
         size_t mode = list->list[col->start + i].entry_idx;
         enum video_temporal_upscaler kind = (enum video_temporal_upscaler)mode;
         if (mode >= VIDEO_TEMPORAL_UPSCALER_LAST)
            continue;
         item->picker_icon = modes[mode].icon;
         item->running = item->checked;
         item->value[0] = 0;
         if (i == col->focus)
         {
            if (mode)
               quick_upscaler_status(q, kind, item->checked);
            if (config_get_ptr()->bools.menu_show_sublabels)
               strlcpy(q->hint, msg_hash_to_str(modes[mode].hint), sizeof(q->hint));
         }
         if (mode)
            strlcpy(item->title, video_upscaler_name(kind), sizeof(item->title));
      }
   }
#endif
   if (q->slot_picker && list->size <= SAVESTATE_SLOT_COUNT_MAX + 1)
   {
      const int64_t *times = runloop_state_slot_mtimes(
            runloop_state_get_ptr()->name.savestate, (int)list->size - 1, NULL);
      /* Delete belongs to the save itself, even without a PNG. */
      q->slot_saved = !quick_overwrite_until && times[selected] != 0;
      for (i = 0; i < col->count; i++)
      {
         size_t row = col->start + i;
         struct quick_item *item = &col->items[i];
         if (!times[row])
         {
            strlcat(item->title, "   ", sizeof(item->title));
            strlcat(item->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_EMPTY),
                  sizeof(item->title));
         }
         else if (!software && q->preview_width && i != col->focus && q->width >= 5*q->row)
            visible_images |= quick_preview_request((int)row - 1,preview_hash);
      }
   }
   /* An orphaned screenshot must never make an empty slot appear
    * loadable. Wait for the picker timestamp cache before requesting it. */
   if (!software && q->preview_width && (q->slot_saved || q->slot_overwrite))
   {
      visible_images |= quick_preview_request(q->preview_slot,preview_hash);
      q->slot_preview = !q->slot_overwrite && quick_image_ready(q->preview_slot);
   }
   if (col->pinned)
   {
      if (selected == list->size-1)
         col->focus = col->count;
      quick_capture(&col->items[col->count], list->size-1,
            col->focus == col->count && config_get_ptr()->bools.menu_show_sublabels ? q->hint : NULL);
      /* The settings callback supplies its generic Quick Menu title. */
      strlcpy(col->items[col->count].title, msg_hash_to_str(MSG_REMOTE_PAD_EDIT),
            sizeof(col->items[col->count].title));
      col->count++;
   }
   if (presets)
   {
      static char full[PATH_MAX_LENGTH];
      const char *folder = stack->list[depth-1].path;
      settings_t *settings = config_get_ptr();
      for (i = 0; i < col->count; i++)
      {
         struct quick_item *item = &col->items[i];
         const char *name = list->list[col->start+i].path;
         const char *label = list->list[col->start+i].label;
         if (item->file_type == FILE_TYPE_DIRECTORY && menu_quick_shader_collection(label))
            item->picker_icon = string_is_equal(label, QUICK_SHADER_RECENT) ?
                  QUICK_ICON_CLOCK : QUICK_ICON_HEART;
         if (item->file_type == FILE_TYPE_DIRECTORY ||
               item->file_type == FILE_TYPE_PARENT_DIRECTORY)
            item->value[0] = 0;
         if (item->file_type != FILE_TYPE_SHADER_PRESET || !name)
            continue;
         strlcpy(item->title,path_basename(name),sizeof(item->title));
         path_remove_extension(item->title);
         strlcpy(item->value,path_get_extension(name),sizeof(item->value));
         string_to_upper(item->value);
         if (string_is_equal(item->value,"GLSLP") || string_is_equal(item->value,"SLANGP") ||
               string_is_equal(item->value,"CGP") || string_is_equal(item->value,"HLSLP"))
            item->value[strlen(item->value)-1] = 0;
         if (!quick_preset_path(full,folder,name))
            continue;
         if (menu_quick_shader_collection(folder))
            fill_pathname_parent_dir_name(item->value,full,sizeof(item->value));
         item->running = string_is_equal(running,full);
         if (i == col->focus && !item->running &&
               settings->bools.video_shader_enable)
         {
            candidate = true;
            if (!string_is_equal(quick_candidate,full))
            {
               strlcpy(quick_candidate,full,sizeof(quick_candidate));
               quick_compare = 0;
               quick_candidate_since = now;
               quick_preview_active = false;
            }
            if (quick_preview_active)
               strlcpy(item->value,msg_hash_to_str(MSG_WIDGET_PREVIEW),sizeof(item->value));
         }
         if (settings->bools.kiosk_mode_enable)
            continue;
         item->favorite = quick_saved(settings->arrays.menu_shader_favorites,full) != NULL;
         item->recent = settings->bools.history_list_enable && quick_saved(quick_recent,full);
         if (i == col->focus)
         {
            const char *verb = msg_hash_to_str(item->favorite ? MSG_PIX16_REMOVE_FROM_FAVORITES :
                  MENU_ENUM_LABEL_VALUE_ADD_TO_FAVORITES);
            q->favorite_action = true;
            quick_action_label(q, 0, settings->bools.menu_show_sublabels
                  ? MENU_ACTION_START : MENU_ACTION_NOOP, verb);
         }
      }
      if (candidate && quick_preview_active && quick_split_available)
      {
         q->compare_action = true;
         quick_action_label(q, 1, MENU_ACTION_NOOP, msg_hash_to_str(MSG_QUICK_COMPARE));
         if (settings->bools.menu_show_sublabels && !menu_button_touch_only(st))
         {
            bool keyboard = menu_button_uses_keyboard(st);
            enum menu_button_symbol left = keyboard
                  ? menu_key_symbol_id(menu_button_label(MENU_ACTION_LEFT)) : MENU_SYMBOL_KEY_LEFT;
            enum menu_button_symbol right = keyboard
                  ? menu_key_symbol_id(menu_button_label(MENU_ACTION_RIGHT)) : MENU_SYMBOL_KEY_RIGHT;
            if (left && right)
            {
               q->action_button[1] = left;
               q->compare_right = right;
            }
            else
               strlcpy(q->action_label[1],msg_hash_to_str(MSG_QUICK_SHADER_COMPARE),
                     sizeof(q->action_label[1]));
         }
      }
      strlcpy(q->title,msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET),sizeof(q->title));
      if (menu_quick_shader_collection(folder))
         strlcpy(q->preset,msg_hash_to_str(string_is_equal(folder, QUICK_SHADER_RECENT) ?
               MSG_QUICK_SHADER_RECENT : MENU_ENUM_LABEL_VALUE_FAVORITES_TAB),sizeof(q->preset));
      else if (folder && *folder)
      {
         size_t len = strlcpy(full,folder,sizeof(full));
         if (len && len < sizeof(full) && (full[len-1] == '/' || full[len-1] == '\\'))
            full[len-1] = 0;
         strlcpy(q->preset,path_basename(full),sizeof(q->preset));
      }
      goto publish;
   }
   if (tuning && software)
   {
      if (!*q->hint)
         strlcpy(q->hint,q->preset,sizeof(q->hint));
      q->preset[0] = 0;
   }
   if (parameter_title)
      goto publish;
   else if (quick_editor.mode == QUICK_ITEMS)
      strlcpy(q->title,msg_hash_to_str(MSG_QUICK_EDIT_ITEMS),sizeof(q->title));
   else if (level && string_is_equal(stack->list[depth-1].label,
            MENU_ENUM_LABEL_DEFERRED_QUICK_MENU_VIEWS_SETTINGS_LIST_STR))
      strlcpy(q->title, msg_hash_to_str(MSG_REMOTE_PAD_EDIT), sizeof(q->title));
   else if (level)
      menu_entries_get_title(q->title, sizeof(q->title));
   else
      strlcpy(q->title, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENT_SETTINGS), sizeof(q->title));
publish:
#ifdef HAVE_TEMPORAL_UPSCALER
   if (q->upscale_compare && !q->upscale_action)
      quick_upscale_preview(false, false);
#endif
   /* Drop off-screen requests and their textures as the list moves. */
   for (i = 0; i < QUICK_ROWS; i++)
      if (quick_images[i].key && !(visible_images & (1u << i)))
         quick_image_reset(&quick_images[i]);
   if (!candidate)
   {
      quick_candidate[0] = 0;
      quick_compare_pending = 0;
   }
   else if (quick_compare_pending && quick_preview_active && quick_split_available)
   {
      quick_compare = quick_compare_pending;
      quick_compare_pending = 0;
   }
   /* Keep the comparison header through the debounce and deferred build.
    * Unsupported or failed presets must give the browser back. */
   if (quick_compare_pending && !quick_preview_active &&
         now - quick_candidate_since >= 1000000 &&
         !video_state_get_ptr()->shader_deferred.preview)
      quick_compare_pending = 0;
   q->compare_loading = quick_compare_pending != 0;
   if (!candidate || !quick_preview_active)
      quick_compare = 0;
   q->split_x = 0;
   if (quick_compare)
   {
      struct video_viewport vp = {0};
      q->split_left = 0;
      q->split_width = w;
      if (video_driver_get_viewport_info(&vp) && VIDEO_SCALE_W(vp.full_dims))
      {
         int full = VIDEO_SCALE_W(vp.full_dims);
         int left = VIDEO_POS_X(vp.pos);
         int right = left + (int)VIDEO_SCALE_W(vp.dims);
         if (right > 0 && left < full && right > left)
         {
            q->split_left = MAX(0,left)*w/full;
            q->split_width = MIN(right,full)*w/full - q->split_left;
         }
      }
      if (q->split_width > 0 && q->mouse_y >= q->row &&
            (st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED) &&
            (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
         quick_compare = MAX(5,MIN(95,(q->mouse_x-q->split_left)*100/q->split_width));
      q->split_x = q->split_left + q->split_width*quick_compare/100;
   }
   if (software)
      retro_atomic_store_release_int(&quick_visible, QUICK_ACTIVE);
   else if (retro_atomic_cas_int(&quick_lock, 0, 1))
   {
      size_t bytes = !q->level ? offsetof(struct quick_page, child)
            : q->left <= q->rail ? offsetof(struct quick_page, middle)
            : offsetof(struct quick_page, mouse_x);
      if (memcmp(&quick_pending,q,bytes))
      {
         quick_pending = *q;
         quick_dirty = true;
         quick_icons_dirty = true;
      }
      else
         quick_copy_motion(&quick_pending,q);
      retro_atomic_store_release_int(&quick_lock, 0);
      retro_atomic_store_release_int(&quick_visible, QUICK_ACTIVE);
   }
   return true;
inactive:
   menu_quick_hide();
   return false;
}

/* A tap can target a row other than the highlighted preview. */
static int quick_pointer_slot(size_t index)
{
   bool dropdown;
   return menu_savestate_row_slot(index, config_get_ptr()->ints.state_slot, &dropdown);
}

/* Save and Load share a slot and path. Keep the action ID, since a
 * list rebuild can replace the row and its callbacks during a press. */
static unsigned quick_row_action(const struct menu_row *row)
{
   const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)row->actiondata;
   return cbs ? cbs->enum_idx : MSG_UNKNOWN;
}

static bool quick_pointer(int x, int y, unsigned dims, bool down,
      enum menu_input_pointer_gesture gesture, int *result)
{
   struct quick_page *q = &quick_main;
   struct quick_column *col = q->level ? &q->child : &q->root;
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *list = st->entries.list ? MENU_LIST_GET_SELECTION(st->entries.list, 0) : NULL;
   struct menu_row_view entry;
   static char path[NAME_MAX_LENGTH], label[MENU_LABEL_MAX_LENGTH];
   int hit, press = quick_press;
   size_t row_index;
   bool custom = quick_custom_list();
   *result = 0;
   if (!list || (!custom && list->size != col->total) || q->width < 2*q->row ||
         !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return true;
   x = x * (int)VIDEO_SCALE_W(q->dims) / (int)VIDEO_SCALE_W(dims);
   y = y * (int)VIDEO_SCALE_H(q->dims) / (int)VIDEO_SCALE_H(dims);
#ifdef HAVE_TEMPORAL_UPSCALER
   if (q->upscale_compare)
   {
      if (!down && (gesture == MENU_INPUT_GESTURE_TAP ||
                    gesture == MENU_INPUT_GESTURE_SHORT_PRESS))
      {
         int w = VIDEO_SCALE_W(q->dims);
         if (y >= q->row)
            quick_upscale_preview(true, !q->original);
         else if (x >= w/3 && x < 2*w/3)
            quick_upscale_preview(false, false);
         else
            quick_upscale_preview(true, x < w/3);
      }
      return true;
   }
#endif
   if (q->compare_loading)
   {
      if (!down && y < q->row)
         quick_compare_pending = 0;
      return true;
   }
   if (quick_preview_active && quick_split_available && q->preset_browser && *quick_candidate &&
         (quick_compare || x >= q->left + q->slide + q->width))
   {
      if (!down)
      {
         if (quick_compare && y < q->row)
            quick_compare = 0;
         else if (quick_compare && q->split_width > 0)
            quick_compare = MAX(5,MIN(95,(x-q->split_left)*100/q->split_width));
         else
            quick_compare = 50;
      }
      return true;
   }
   hit = x < q->left + q->slide || x >= q->left + q->slide + q->width || y < q->row ? -2 : y/q->row - 1;
   if (col->pinned && hit >= col->count-1)
      hit = hit == QUICK_ROWS-1 ? col->count-1 : QUICK_ROWS;
   if ((q->favorite_action || q->compare_action) &&
         y >= (QUICK_ROWS+1)*q->row && y < (QUICK_ROWS+2)*q->row &&
         x >= 0 && x < q->left + q->slide + q->width)
      hit = q->favorite_action && (!q->compare_action || x < (q->left + q->slide + q->width)/2) ?
            QUICK_HIT_FAVORITE : QUICK_HIT_COMPARE;
   if (q->slot_preview || q->slot_saved || q->slot_overwrite)
   {
      int end = q->left + q->slide + q->width;
      if (y >= (QUICK_ROWS+1)*q->row && y < (QUICK_ROWS+2)*q->row && x >= 0 && x < end)
         hit = q->slot_overwrite ? (x >= end/2 ? QUICK_HIT_OVERWRITE : QUICK_HIT_CANCEL_SAVE) :
               x >= end/2 ? QUICK_HIT_DELETE :
               q->slot_preview ? QUICK_HIT_FULLSCREEN : QUICK_ROWS;
      else if (q->slot_preview && x >= q->preview_x && x < q->preview_x + q->preview_width
            && y >= q->preview_y && y < q->preview_y + q->preview_height)
         hit = QUICK_HIT_PREVIEW;
   }
   row_index = hit >= 0 && hit < col->count && !custom
         ? (col->pinned && hit == col->count-1 ? list->size-1 : col->start + hit)
         : list->size;
   if (down)
   {
      int edge = q->left + q->slide + q->width;
      int reach = MAX(4, q->row / (st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN ? 4 : 7));
      /* A lost release must not carry a drag into the next press. */
      if (quick_drag.sorting)
      {
         quick_sort_drag_end(false);
         return true;
      }
      quick_drag.bar = quick_drag.moved = false;
      /* A tap brakes the list without activating the row underneath.
       * Keep tracking the press so a second swipe can start immediately. */
      quick_drag.braking = quick_drag.glide && hit >= 0;
      quick_drag.glide = 0;
      quick_drag.last_motion = menu_driver_get_current_time();
      quick_drag.speed = 0.0f;
      quick_drag.last_y = quick_drag.y = y;
      quick_drag.start = col->start;
      quick_drag.index = custom ? (size_t)quick_editor.index : st->selection_ptr;
      if (col->total > (size_t)col->count && x >= edge - reach && x < edge &&
            y >= q->row && y < (col->count-col->pinned+1)*q->row)
      {
         int height, top = quick_thumb(col, q->row, &height);
         quick_drag.bar = true;
         quick_drag.offset = y >= top && y < top + height ? y - top : height/2;
         quick_drag_to(st, col, q->row, y);
      }
      else if (col->sorting && !col->moving && hit >= 0 && hit < col->count &&
               x >= edge - q->row)
         quick_drag.sorting = true;
      quick_press = hit;
      quick_pressed_action = row_index < list->size
            ? quick_row_action(&list->list[row_index]) : MSG_UNKNOWN;
      quick_pressed_slot = row_index < list->size
            ? quick_pointer_slot(row_index) : q->preview_slot;
      if (quick_pressed_slot != MENU_SAVESTATE_ROW_NONE)
         strlcpy(quick_pressed_base, runloop_state_get_ptr()->name.savestate,
               sizeof(quick_pressed_base));
      quick_pressed_overwrite_until = quick_overwrite_until;
      return true;
   }
   if (quick_drag.sorting)
   {
      if (!col->sorting || quick_editor.mode != QUICK_SORT)
      {
         quick_sort_drag_end(false);
         return true;
      }
      quick_sort_drag_to(col, q->row, y);
      quick_sort_drag_end(true);
      if (quick_drag.moved)
         return true;
   }
   quick_press = -1;
   if (press >= 0 && (quick_drag.bar || quick_drag.moved ||
         gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN ||
         (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED)))
   {
      quick_drag_to(st, col, q->row, y);
      if (!custom && !quick_drag.bar && col->total > (size_t)col->count &&
            st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN &&
            (gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN))
      {
         retro_time_t now = menu_driver_get_current_time();
         int limit = 6*q->row;
         quick_track_touch(y, now);
         if (now - quick_drag.last_motion < 80000 &&
               (y-quick_drag.y)*quick_drag.speed > 0.0f)
         {
            int distance = (int)(quick_drag.speed * 150000.0f);
            quick_drag.released = now;
            if (abs(distance) >= q->row/2 &&
                  (distance > 0 ? st->selection_ptr > 0 :
                   st->selection_ptr + 1 + col->pinned < list->size))
               quick_drag.glide = MAX(-limit, MIN(limit, distance));
         }
      }
      return true;
   }
   /* The same slot can be cancelled and reopened by another input
    * while the pointer is held. Neither the footer nor the save row
    * may answer a different prompt on release. */
   if (quick_pressed_overwrite_until != quick_overwrite_until ||
         (quick_pressed_overwrite_until &&
          (quick_pressed_overwrite_until <= menu_driver_get_current_time() ||
           quick_pressed_slot != config_get_ptr()->ints.state_slot)))
      return true;
   if (quick_drag.braking || press != hit || hit >= col->count || st->selection_ptr >= list->size ||
         (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      return true;
   if (hit == QUICK_HIT_COMPARE || hit == QUICK_HIT_FAVORITE)
   {
#ifdef HAVE_TEMPORAL_UPSCALER
      if (hit == QUICK_HIT_COMPARE && q->upscale_action)
      {
         if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
            quick_upscale_preview(true, true);
         return true;
      }
#endif
      if ((gesture != MENU_INPUT_GESTURE_TAP && gesture != MENU_INPUT_GESTURE_SHORT_PRESS) ||
            st->selection_ptr != col->start + col->focus ||
            list->list[st->selection_ptr].type != FILE_TYPE_SHADER_PRESET)
         return true;
      if (hit == QUICK_HIT_COMPARE)
      {
         if (quick_preview_active && quick_split_available && *quick_candidate)
            quick_compare = 50;
         return true;
      }
      if (config_get_ptr()->bools.kiosk_mode_enable)
         return true;
   }
   else if (hit >= 0 && !custom)
   {
      if (row_index >= list->size ||
            quick_pressed_action != quick_row_action(&list->list[row_index]) ||
            quick_pressed_slot != quick_pointer_slot(row_index) ||
            (quick_pressed_slot != MENU_SAVESTATE_ROW_NONE &&
             !string_is_equal(quick_pressed_base, runloop_state_get_ptr()->name.savestate)))
         return true;
   }
   else if (hit <= QUICK_HIT_DELETE)
   {
      /* The same slot number can now belong to different content. */
      if (!string_is_equal(quick_pressed_base, runloop_state_get_ptr()->name.savestate))
         return true;
      if (hit == QUICK_HIT_OVERWRITE && (!quick_pressed_overwrite_until
            || !string_is_equal(list->list[st->selection_ptr].label, MENU_ENUM_LABEL_SAVE_STATE_STR)))
         return true;
      if ((gesture != MENU_INPUT_GESTURE_TAP && gesture != MENU_INPUT_GESTURE_SHORT_PRESS)
            || quick_pressed_slot != q->preview_slot
            || quick_pressed_slot != quick_pointer_slot(st->selection_ptr))
         return true;
   }
   if (custom && hit >= 0)
      quick_edit_select((int)col->start+hit);
   else if (hit >= 0)
      menu_tiles_select(row_index);
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, st->selection_ptr, NULL, true);
   menu_entry_keep_label(&entry, label);
   *result = menu_entry_action(&entry, st->selection_ptr,
         hit == QUICK_HIT_FAVORITE ? MENU_ACTION_START :
         hit == QUICK_HIT_OVERWRITE ? MENU_ACTION_OK :
         hit == QUICK_HIT_DELETE ? MENU_ACTION_SCAN :
         hit == QUICK_HIT_FULLSCREEN || hit == QUICK_HIT_PREVIEW ? MENU_ACTION_SEARCH :
         hit < 0 ? MENU_ACTION_CANCEL :
         (gesture == MENU_INPUT_GESTURE_LONG_PRESS && q->preset_browser &&
          entry.type == FILE_TYPE_SHADER_PRESET &&
          !config_get_ptr()->bools.kiosk_mode_enable) ? MENU_ACTION_START : MENU_ACTION_OK);
   return true;
}
