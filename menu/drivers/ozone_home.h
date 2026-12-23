/* Included by ozone.c. The launcher owns no playlist or navigation stack. */
static const struct
{
   unsigned shape;
   enum msg_hash_enums label;
   unsigned color;
} ozone_home_style[OZ_HOME_COUNT] = {
   { OZONE_TAB_TEXTURE_MAIN_MENU, MENU_ENUM_LABEL_VALUE_HISTORY_TAB, 0x6886DB },
   { OZONE_SHAPE_PLAY, MENU_ENUM_LABEL_VALUE_RESUME_CONTENT, 0x21AA91 },
   { OZONE_SHAPE_FOLDER, MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_LIST, 0x368DE8 },
   { OZONE_TAB_TEXTURE_CONTENTLESS_CORES, MENU_ENUM_LABEL_VALUE_CORE_LIST, 0x765BDC },
   { OZONE_TAB_TEXTURE_SCAN_CONTENT, MENU_ENUM_LABEL_VALUE_ADD_TAB, 0x28A98B },
   { OZONE_SHAPE_PLAYLIST, MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB, 0xEE8C36 },
   { OZONE_TAB_TEXTURE_FAVORITES, MENU_ENUM_LABEL_VALUE_FAVORITES_TAB, 0xE2A220 },
   { OZONE_TAB_TEXTURE_HISTORY, MENU_ENUM_LABEL_VALUE_HISTORY_TAB, 0x348FAC },
#ifdef HAVE_NETWORKING
   { OZONE_TAB_TEXTURE_NETWORK, MENU_ENUM_LABEL_VALUE_NETPLAY_TAB, 0x9766E4 },
#else
   { 0, MSG_UNKNOWN, 0 },
#endif
   { OZONE_SHAPE_RELOAD, MENU_ENUM_LABEL_VALUE_ONLINE_UPDATER, 0x30AE79 },
   { OZONE_TAB_TEXTURE_SETTINGS, MENU_ENUM_LABEL_VALUE_SETTINGS_TAB, 0x8693A6 },
   { OZONE_SHAPE_SHUTDOWN, MENU_ENUM_LABEL_VALUE_QUIT_RETROARCH, 0xED5860 },
   { OZONE_TAB_TEXTURE_MAIN_MENU, MENU_ENUM_LABEL_VALUE_MAIN_MENU, 0x5395BA },
   { OZONE_SHAPE_HOME_CIRCLE, MSG_UNKNOWN, 0 },
   { OZONE_SHAPE_HOUSE, MENU_ENUM_LABEL_VALUE_OZONE_LAYOUT_HOME, 0 }
};

/* Small, reusable pixel landscapes for titles with no local art.
 * A white coverage map lets the renderer vary ink per game. */
static void ozone_home_scenes(ozone_home_t *h, bool rgba, uint32_t *pixels)
{
   struct texture_image image = {0};
   unsigned scene;
   if (!pixels)
      return;
   for (scene = 0; scene < ARRAY_SIZE(h->scenes); scene++)
   {
      int x, y;
      unsigned seed = 43 + 37 * scene;
      for (y = 0; y < 128; y++)
         for (x = 0; x < 128; x++)
         {
            int dx = x - (scene & 1 ? 83 : 45);
            int dy = y - 41;
            int ridge = 52 + abs((x + 11 * (int)scene) % 52 - 26) / 2;
            int near_y = 63 + abs((x + 19 * (int)scene) % 64 - 32) / 3;
            unsigned a = 0;
            seed = seed * 1664525u + 1013904223u;
            if (y < 82)
            {
               a = 10 + y;
               if ((seed >> 24) < 3 && y < 48)
                  a = 205;
               if (dx * dx + dy * dy < 420 && (dy < 0 || dy % 5 < 3))
                  a = 255;
               if (scene & 2)
                  ridge = 46 + (int)((37u * (x / 8 + scene)) % 21);
               if (y >= ridge)
                  a = scene & 2 && x % 4 == 1 && y % 5 < 2 ? 150 : 38;
               if (y >= near_y)
                  a = 12;
               if (y > 73 && y % 3 && abs(dx) < 9 + (int)(seed >> 27))
                  a = 125;
            }
            pixels[y * 128 + x] = (a << 24) | 0xffffffu;
         }
      image.width = image.height = 128;
      image.pixels = pixels;
      image.supports_rgba = rgba;
      menu_icon_submit(gfx_surface_still(&h->scenes[scene], TEXTURE_FILTER_NEAREST),
            &image, 0);
   }
}


static int ozone_home_tab(const ozone_handle_t *ozone, unsigned tab)
{
   unsigned i;
   for (i = 0; i <= ozone->system_tab_end; i++)
      if (ozone->tabs[i] == tab)
         return (int)i;
   return -1;
}

static int ozone_home_row(const menu_rows_t *rows, enum msg_hash_enums id)
{
   size_t i;
   for (i = 0; rows && i < rows->size; i++)
   {
      const menu_file_list_cbs_t *cbs =
            (const menu_file_list_cbs_t*)rows->list[i].actiondata;
      if (cbs && cbs->enum_idx == id)
         return (int)i;
   }
   return -1;
}

static void ozone_home_add(ozone_home_t *h, bool lower, enum ozone_home_id id,
      int index, const char *label)
{
   ozone_home_item_t *item;
   if (index < 0 || (lower ? h->shortcuts >= ARRAY_SIZE(h->dock)
                           : h->count >= ARRAY_SIZE(h->tiles)))
      return;
   item = lower ? &h->dock[h->shortcuts++] : &h->tiles[h->count++];
   item->id = id;
   item->index = (unsigned)index;
   item->seed = 0;
   if (label)
   {
      const unsigned char *ch = (const unsigned char*)label;
      while (*ch)
         item->seed = 33 * item->seed + *ch++;
   }
   strlcpy(item->label, string_is_empty(label)
         ? msg_hash_to_str(ozone_home_style[id].label) : label, sizeof(item->label));
}

static void ozone_home_clear(ozone_home_t *h)
{
   unsigned i;
   if (!h->covers)
      return;
   gfx_thumbnail_cancel_pending_requests();
   for (i = 0; i < OZONE_HOME_RECENT; i++)
      gfx_thumbnail_reset(&h->covers[i]);
   free(h->covers);
   h->covers = NULL;
}

static bool ozone_home_root(const ozone_handle_t *ozone)
{
   return ozone->depth == 1 && !ozone->categories_selection_ptr
         && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !menu_entries_search_get_terms() && !menu_settings_search_active();
}

/* Use one destination for controller cancel, header taps and the footer. */
static bool ozone_back_to_home(const ozone_handle_t *ozone)
{
   return !config_get_ptr()->uints.menu_ozone_main_menu_layout
         && ozone->depth == 1 && !ozone->more_open
         && ((ozone->home.classic && !ozone->categories_selection_ptr)
            || (!ozone->show_sidebar && ozone->categories_selection_ptr)
            || (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         && !menu_entries_search_get_terms() && !menu_settings_search_active();
}

static void ozone_home_build(ozone_handle_t *ozone, const menu_rows_t *rows,
      const settings_t *settings)
{
   ozone_home_t *h = &ozone->home;
   int load = ozone_home_row(rows, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
   int library = ozone_home_row(rows, MENU_ENUM_LABEL_PLAYLISTS_TAB);
   int history = ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY);
   playlist_t *pl = history >= 0 && settings->bools.history_list_enable
         ? g_defaults.content_history : NULL;
   size_t i, n = pl ? MIN(playlist_size(pl), OZONE_HOME_RECENT) : 0;
   const char *active = runloop_content_loaded() ? path_get(RARCH_PATH_CONTENT) : NULL;
   h->count = h->shortcuts = 0;
   h->press = -1;
   h->pointer_pos = ozone->pointer.pos;
   if (!string_is_empty(active) && settings->bools.quick_menu_show_resume_content)
      ozone_home_add(h, false, OZ_HOME_RESUME,
            ozone_home_row(rows, MENU_ENUM_LABEL_CONTENT_SETTINGS), path_basename(active));
   for (i = 0; i < n; i++)
   {
      const struct playlist_entry *e = NULL;
      playlist_get_index(pl, i, &e);
      if (!e || string_is_empty(e->path))
         continue;
      if (h->count && h->tiles[0].id == OZ_HOME_RESUME && string_is_equal(active, e->path))
         continue;
      ozone_home_add(h, false, OZ_HOME_RECENT, (int)i,
            string_is_empty(e->label) ? path_basename(e->path) : e->label);
   }
   if (!h->count)
   {
      ozone_home_add(h, false, OZ_HOME_LOAD, load, NULL);
      ozone_home_add(h, false, OZ_HOME_CORE, ozone_home_row(rows, MENU_ENUM_LABEL_CORE_LIST), NULL);
      ozone_home_add(h, false, OZ_HOME_IMPORT, ozone_home_tab(ozone, OZONE_SYSTEM_TAB_ADD), NULL);
   }
   else
      ozone_home_add(h, true, OZ_HOME_LOAD, load, NULL);
   ozone_home_add(h, false, OZ_HOME_LIBRARY, library,
         n ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_ALL_GAMES) : NULL);
   if (!h->count)
      ozone_home_add(h, false, OZ_HOME_MENU, 0, NULL);
   if (n)
      ozone_home_add(h, true, OZ_HOME_LIBRARY, library, NULL);
   else
      ozone_home_add(h, true, OZ_HOME_HISTORY, history, NULL);
   ozone_home_add(h, true, OZ_HOME_FAVORITES, ozone_home_tab(ozone, OZONE_SYSTEM_TAB_FAVORITES), NULL);
#ifdef HAVE_NETWORKING
   ozone_home_add(h, true, OZ_HOME_NETPLAY, ozone_home_tab(ozone, OZONE_SYSTEM_TAB_NETPLAY), NULL);
#endif
   ozone_home_add(h, true, OZ_HOME_UPDATE, ozone_home_row(rows, MENU_ENUM_LABEL_ONLINE_UPDATER), NULL);
   ozone_home_add(h, true, OZ_HOME_SETTINGS, ozone_home_tab(ozone, OZONE_SYSTEM_TAB_SETTINGS), NULL);
   ozone_home_add(h, true, OZ_HOME_MENU, 0, NULL);
   ozone_home_add(h, true, OZ_HOME_QUIT, ozone_home_row(rows, MENU_ENUM_LABEL_QUIT_RETROARCH), NULL);
   h->tile = MIN(h->tile, h->count - 1);
   h->button = MIN(h->button, h->shortcuts - 1);
   h->last_time = 0;
}

static void ozone_home_layout(ozone_handle_t *ozone, unsigned dims)
{
   ozone_home_t *h = &ozone->home;
   int w = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   int start = ozone->dimensions.header_height;
   int body = height - start - ozone->dimensions.footer_height;
   int gap = MAX(4, MIN(w, body) / 42);
   bool portrait = height > w;
   unsigned capacity = portrait ? 2 : w > body * 2 ? 5 : 4;
   retro_time_t now = menu_driver_get_current_time();
   float blend = h->last_time && !ozone->reduce_motion
         ? MIN(1.0f, (now - h->last_time) / 70000.0f) : 1.0f;
   h->last_time = now;
   h->columns = MIN(capacity, h->count);
   h->size = MAX(1, MIN(body * 43 / 100, (w - gap * 4) / (int)h->columns - gap));
   h->pitch = h->size + gap;
   h->left = (w - (int)h->columns * h->pitch + gap) / 2;
   h->top = start + body * (portrait ? 32 : 37) / 100 - h->size / 2;
   h->dock_columns = portrait && h->shortcuts > 4
         ? (h->shortcuts + 1) / 2 : h->shortcuts;
   h->row_step = MAX(1, body / 5);
   h->step = MAX(1, MIN(body / 6, (w - 2 * gap) / (int)h->dock_columns));
   h->diameter = h->step * 4 / 5;
   h->dock_x = (w - (int)h->dock_columns * h->step) / 2;
   h->dock_y = start + body * (h->shortcuts > h->dock_columns ? 68 : 76) / 100
         - h->diameter / 2;
   h->first = MIN(h->first, MIN(h->tile, h->count - h->columns));
   if (h->tile >= h->first + h->columns)
      h->first = h->tile + 1 - h->columns;
   h->scroll += (h->first - h->scroll) * blend;
   if (fabsf(h->first - h->scroll) < 0.002f)
      h->scroll = (float)h->first;
}

static int ozone_home_tile_x(const ozone_home_t *h, unsigned i)
{
   return h->left + (int)roundf(((float)i - h->scroll) * h->pitch);
}

static int ozone_home_button_x(const ozone_home_t *h, unsigned i)
{
   unsigned column = i % h->dock_columns;
   unsigned count = MIN(h->dock_columns, h->shortcuts - i + column);
   return h->dock_x + (int)(h->dock_columns - count) * h->step / 2
         + (int)column * h->step;
}

static int ozone_home_button_y(const ozone_home_t *h, unsigned i)
{
   return h->dock_y + (int)(i / h->dock_columns) * h->row_step;
}

/* The same rectangles drive rendering, hover, press and release. */
static int ozone_home_hit(const ozone_home_t *h, int x, int y)
{
   unsigned i;
   if (y >= h->top && y < h->top + h->size)
      for (i = 0; i < h->count; i++)
      {
         int left = ozone_home_tile_x(h, i);
         if (x >= left && x < left + h->size)
            return (int)i;
      }
   for (i = 0; i < h->shortcuts; i++)
   {
      int left = ozone_home_button_x(h, i);
      int top  = ozone_home_button_y(h, i);
      if (x >= left && x < left + h->step && y >= top && y < top + h->step)
         return (int)(h->count + i);
   }
   return -1;
}

static void ozone_home_focus(ozone_home_t *h, int hit)
{
   if (hit < 0)
      return;
   h->lower = (unsigned)hit >= h->count;
   if (h->lower)
      h->button = (unsigned)hit - h->count;
   else
      h->tile = (unsigned)hit;
}

static void ozone_home_update(ozone_handle_t *ozone, const menu_rows_t *rows,
      const settings_t *settings, unsigned dims, bool pointer)
{
   ozone_home_t *h = &ozone->home;
   playlist_t *pl = g_defaults.content_history;
   unsigned i;
   gfx_thumbnail_cover_batch_t batch;
   bool initial = !h->active;
   /* Entering the Main Menu tab from the sidebar opens its list.
    * Keep that choice across tab changes until an explicit return Home. */
   if (settings->uints.menu_ozone_main_menu_layout)
      h->classic = false;
   else if (ozone->depth == 1 && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
      h->classic = true;
   if (settings->uints.menu_ozone_main_menu_layout || !ozone_home_root(ozone)
         || h->classic || !rows || !rows->size)
   {
      h->active = false;
      ozone_home_clear(h);
      return;
   }
   if (initial)
      ozone_home_build(ozone, rows, settings);
   h->active = true;
   ozone_home_layout(ozone, dims);
   if (h->press >= 0 && (ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      h->dragged = true;
   if (pointer && ozone->pointer.type == MENU_POINTER_MOUSE
         && h->pointer_pos != ozone->pointer.pos && h->press < 0)
      ozone_home_focus(h, ozone_home_hit(h, VIDEO_POS_X(ozone->pointer.pos),
            VIDEO_POS_Y(ozone->pointer.pos)));
   h->pointer_pos = ozone->pointer.pos;
   h->subtitle[0] = 0;
   if (!pl || !playlist_size(pl) || !settings->bools.history_list_enable
         || ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY) < 0)
      return;
   if (!ozone->cover_path)
      ozone->cover_path = gfx_thumbnail_path_init();
   if (!ozone->cover_path)
      return;
   if (!h->covers)
   {
      h->covers = (gfx_thumbnail_t*)calloc(OZONE_HOME_RECENT, sizeof(*h->covers));
      if (!h->covers)
         return;
      for (i = 0; i < OZONE_HOME_RECENT; i++)
         gfx_thumbnail_init_blank(&h->covers[i]);
      memset(h->attempts, 0, sizeof(h->attempts));
      gfx_thumbnail_set_system(ozone->cover_path, "history", pl);
   }
   gfx_thumbnail_cover_batch_init(&batch, ozone->cover_path, pl,
         menu_driver_get_current_time(), initial);
   batch.network_on_demand = false;
   for (i = h->first; i < h->first + h->columns; i++)
   {
      ozone_home_item_t *item = &h->tiles[i];
      if (item->id != OZ_HOME_RECENT || item->index >= playlist_size(pl))
         continue;
      {
         static const enum playlist_thumbnail_mode types[] = {
            PLAYLIST_THUMBNAIL_MODE_BOXARTS, PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS,
            PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS
         };
         unsigned char *attempt = &h->attempts[item->index];
         gfx_thumbnail_t *cover = &h->covers[item->index];
         if (cover->status == GFX_THUMBNAIL_STATUS_MISSING && *attempt + 1u < ARRAY_SIZE(types))
         {
            gfx_thumbnail_reset(cover);
            (*attempt)++;
         }
         ozone->cover_path->playlist_right_mode = types[*attempt];
         gfx_thumbnail_process_cover(&batch, item->index, cover, true);
      }
      if (i == h->tile)
      {
         const struct playlist_entry *e = NULL;
         playlist_get_index(pl, item->index, &e);
         if (e && !string_is_empty(e->db_name))
         {
            strlcpy(h->subtitle, e->db_name, sizeof(h->subtitle));
            path_remove_extension(h->subtitle);
         }
         else if (e && !string_is_empty(e->core_name))
            strlcpy(h->subtitle, e->core_name, sizeof(h->subtitle));
      }
   }
}

static void ozone_home_move(ozone_home_t *h, int delta, bool wrap)
{
   unsigned *index = h->lower ? &h->button : &h->tile;
   int count = (int)(h->lower ? h->shortcuts : h->count);
   int pos = (int)*index + delta;
   if (wrap)
      pos = (pos % count + count) % count;
   *index = (unsigned)MAX(0, MIN(pos, count - 1));
}

static int ozone_home_activate(ozone_handle_t *ozone, bool options)
{
   ozone_home_t *h = &ozone->home;
   const ozone_home_item_t *item = h->lower ? &h->dock[h->button] : &h->tiles[h->tile];
   enum ozone_home_id id = item->id;
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   struct menu_row_view entry;
   size_t row = item->index;
   int tab;
   if (!ozone_home_root(ozone) || !h->active)
      return 0;
   h->active = false;
   ozone_home_clear(h);
   switch (id)
   {
      case OZ_HOME_MENU:
         h->classic = true;
         ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
         return 0;
      case OZ_HOME_RESUME:
         if (!options)
         {
            if (runloop_content_loaded())
               command_event(CMD_EVENT_MENU_TOGGLE, NULL);
            return 0;
         }
         break;
      case OZ_HOME_SETTINGS:
      case OZ_HOME_FAVORITES:
      case OZ_HOME_HISTORY:
      case OZ_HOME_NETPLAY:
      case OZ_HOME_IMPORT:
         if (row <= ozone->system_tab_end)
         {
            ozone_sidebar_goto(ozone, row);
            ozone->categories_active_idx_old = ozone->categories_selection_ptr;
         }
         return 0;
      case OZ_HOME_RECENT:
         tab = ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY);
         if (tab < 0)
            return 0;
         ozone_sidebar_goto(ozone, (unsigned)tab);
         ozone->categories_active_idx_old = ozone->categories_selection_ptr;
         rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
         /* History can be filtered or sorted. Match its playlist index. */
         for (row = 0; row < rows->size; row++)
            if (rows->list[row].type == FILE_TYPE_RPL_ENTRY
                  && rows->list[row].entry_idx == item->index)
               break;
         break;
      default:
         break;
   }
   if (row >= rows->size)
      return 0;
   menu->selection_ptr = row;
   ozone_selection_changed(ozone, false);
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = menu->iterate_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, row, NULL, false);
   menu_entry_keep_label(&entry, menu->iterate_label);
   {
      int ret = generic_menu_entry_action(ozone, &entry, row, MENU_ACTION_OK);
      /* Use the playlist's Run action, including its core selection
       * and content checks. Never assume that the first row is Run. */
      if (!ret && id == OZ_HOME_RECENT && !options && menu->userdata == ozone
            && menu->entries.list && ozone->depth == 2)
      {
         int run;
         rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
         run = ozone_home_row(rows, MENU_ENUM_LABEL_RUN);
         if (run >= 0)
         {
            menu->selection_ptr = (size_t)run;
            MENU_ENTRY_INITIALIZE(entry);
            entry.path_buffer = menu->iterate_path;
            entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
            menu_entry_get(&entry, 0, run, NULL, false);
            menu_entry_keep_label(&entry, menu->iterate_label);
            return generic_menu_entry_action(ozone, &entry, run, MENU_ACTION_OK);
         }
      }
      return ret;
   }
}

static int ozone_home_input(ozone_handle_t *ozone, enum menu_action action,
      const settings_t *settings)
{
   ozone_home_t *h = &ozone->home;
   bool wrap = settings->bools.menu_navigation_wraparound_enable;
   switch (action)
   {
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         ozone_home_move(h, action == MENU_ACTION_LEFT ? -1 : 1, wrap);
         break;
      case MENU_ACTION_SCROLL_UP:
      case MENU_ACTION_SCROLL_DOWN:
         ozone_home_move(h, (action == MENU_ACTION_SCROLL_UP ? -1 : 1) * (int)h->columns, false);
         break;
      case MENU_ACTION_DOWN:
         if (!h->lower)
            h->button %= h->dock_columns;
         else if (h->button < h->dock_columns && h->shortcuts > h->dock_columns)
            h->button = MIN(h->button + h->dock_columns, h->shortcuts - 1);
         h->lower = true;
         break;
      case MENU_ACTION_UP:
         if (h->lower && h->button >= h->dock_columns)
            h->button -= h->dock_columns;
         else
            h->lower = false;
         break;
      case MENU_ACTION_OK:
         return ozone_home_activate(ozone, false);
      case MENU_ACTION_SCAN:
      case MENU_ACTION_INFO:
      case MENU_ACTION_START:
         if (!h->lower && (h->tiles[h->tile].id == OZ_HOME_RECENT
                  || h->tiles[h->tile].id == OZ_HOME_RESUME))
            return ozone_home_activate(ozone, true);
         break;
      case MENU_ACTION_CANCEL:
         if (h->lower)
            h->lower = false;
         else if (runloop_content_loaded())
            command_event(CMD_EVENT_MENU_TOGGLE, NULL);
         else
         {
            h->active = false;
            ozone_go_to_sidebar(ozone, settings->bools.ozone_collapse_sidebar,
                  (uintptr_t)MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0));
         }
         break;
      default:
         break;
   }
   return 0;
}

static int ozone_home_release(ozone_handle_t *ozone, unsigned x, unsigned y,
      enum menu_input_pointer_gesture gesture)
{
   ozone_home_t *h = &ozone->home;
   int press = h->press;
   int dx = (int)x - VIDEO_POS_X(h->press_pos);
   int dy = (int)y - VIDEO_POS_Y(h->press_pos);
   int slop = MAX(6, h->diameter / 6);
   h->press = -1;
   if (gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)
      return ozone_home_input(ozone, gesture == MENU_INPUT_GESTURE_SWIPE_UP
            ? MENU_ACTION_DOWN : MENU_ACTION_UP, config_get_ptr());
   else if (gesture == MENU_INPUT_GESTURE_SWIPE_LEFT || gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT
         || (press >= 0 && abs(dx) > h->pitch / 4 && abs(dx) > abs(dy)))
   {
      if (press >= 0)
         h->lower = (unsigned)press >= h->count;
      ozone_home_move(h, dx < 0 ? 1 : -1, false);
   }
   else if (!h->dragged && press >= 0 && abs(dx) <= slop && abs(dy) <= slop
         && press == ozone_home_hit(h, x, y))
   {
      ozone_home_focus(h, press);
      if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
         return ozone_home_activate(ozone, false);
      if (gesture == MENU_INPUT_GESTURE_LONG_PRESS && !h->lower)
         return ozone_home_input(ozone, MENU_ACTION_INFO, config_get_ptr());
   }
   return 0;
}

static void ozone_home_text(ozone_handle_t *ozone, unsigned dims,
      const char *label, int x, int center, int width, uint32_t color, bool large)
{
   gfx_animation_ctx_ticker_smooth_t ticker = {0};
   unsigned offset = 0;
   const char *text = label;
   char clipped[NAME_MAX_LENGTH];
   if (width <= 0 || string_is_empty(label))
      return;
   ticker.font = large ? ozone->fonts.entries_label.font : ozone->fonts.footer.font;
   ticker.font_scale = 1.0f;
   ticker.x_offset = &offset;
   ticker.field_width = width;
   ticker.src_str = label;
   ticker.dst_str = clipped;
   ticker.dst_str_len = sizeof(clipped);
   gfx_animation_ticker_smooth_view(&ticker, &text);
   gfx_display_draw_text(ticker.font, text, x,
         center + (large ? ozone->fonts.entries_label.line_centre_offset
                         : ozone->fonts.footer.line_centre_offset),
         dims, color, TEXT_ALIGN_CENTER, 1.0f, false, 1.0f, false);
}

static void ozone_home_glyph(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      enum ozone_home_id id, int x, int y, int size, float *tint)
{
   if (size > 0 && disp->dispctx && disp->dispctx->draw)
      ozone_draw_icon(disp, userdata, dims, size, size,
            GFX_SURFACE_HANDLE(ozone->home.icons[id]), x - size / 2, y - size / 2,
            0.0f, 1.0f, tint, matrix);
}

static void ozone_draw_home(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   ozone_home_t *h = &ozone->home;
   unsigned i;
   int w = VIDEO_SCALE_W(dims);
   int size = h->size;
   int gap = h->pitch - size;
   int pad = MAX(2, gap / 3);
   float ink[16], accent[16], surface[16];
   memcpy(ink, ozone->theme->text, sizeof(ink));
   memcpy(accent, ozone->theme_dynamic.cursor_border, sizeof(accent));
   gfx_display_set_alpha(ink, 1.0f);
   gfx_display_set_alpha(accent, 1.0f);
   memcpy(surface, ink, sizeof(surface));
   gfx_display_set_alpha(surface, 0.08f);

   ozone_home_text(ozone, dims, h->lower ? h->dock[h->button].label
         : h->tiles[h->tile].label, w / 2,
         (ozone->dimensions.header_height + h->top) / 2, w - 4 * gap,
         h->lower ? ozone->theme->text_rgba : ozone->theme->text_selected_rgba, true);

   for (i = 0; i < h->count; i++)
   {
      const ozone_home_item_t *item = &h->tiles[i];
      int x = ozone_home_tile_x(h, i);
      int y = h->top;
      bool focused = !h->lower && h->tile == i;
      static const unsigned palette[] = {
         0xFF9864, 0x65BDF6, 0xAE94FF, 0x57DBBC, 0xFF7096, 0xFFD269
      };
      uint32_t rgb = item->id == OZ_HOME_RECENT ? palette[item->seed % ARRAY_SIZE(palette)]
            : ozone_home_style[item->id].color;
      float tint[16] = COLOR_HEX_TO_FLOAT(rgb, 1.0f);
      if (x + size < 0 || x >= w)
         continue;
      if (focused)
         gfx_display_draw_quad(disp, userdata, dims, x - pad, y - pad,
               VIDEO_SCALE_PACK(size + 2 * pad, size + 2 * pad), dims, accent, NULL);
      gfx_display_draw_quad(disp, userdata, dims, x, y,
            VIDEO_SCALE_PACK(size, size), dims, ozone->theme->selection, NULL);
      if (item->id == OZ_HOME_RECENT && h->covers
            && h->covers[item->index].status == GFX_THUMBNAIL_STATUS_AVAILABLE)
         gfx_thumbnail_draw(userdata, dims, &h->covers[item->index],
               x, y, VIDEO_SCALE_PACK(size, size), GFX_THUMBNAIL_ALIGN_CENTRE,
               1.0f, 1.0f, NULL);
      else
      {
         int center = x + size / 2;
         int middle = y + size * 2 / 5;
         gfx_display_set_alpha(tint, focused ? 0.21f : 0.11f);
         gfx_display_draw_quad(disp, userdata, dims, x, y, VIDEO_SCALE_PACK(size, size),
               dims, tint, NULL);
         gfx_display_set_alpha(tint, 1.0f);
         gfx_display_blend_begin(disp->dispctx, userdata);
         if (item->id == OZ_HOME_RECENT)
         {
            unsigned scene = (item->seed >> 5) % ARRAY_SIZE(h->scenes);
            ozone_draw_icon(disp, userdata, dims, size, size,
                  GFX_SURFACE_HANDLE(h->scenes[scene]), x, y, 0, 1, tint, matrix);
         }
         else
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, item->id,
                  center, middle, size / 2, tint);
         gfx_display_blend_end(disp->dispctx, userdata);
         ozone_home_text(ozone, dims, item->id == OZ_HOME_RESUME
               ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RESUME_CONTENT) : item->label,
               center, y + size * 4 / 5, size - gap, ozone->theme->text_rgba, true);
      }
   }
   if (!h->lower)
      ozone_home_text(ozone, dims, h->subtitle, w / 2, h->top + size + gap * 2,
            w - 4 * gap, ozone->theme->text_sublabel_rgba, false);

   gfx_display_blend_begin(disp->dispctx, userdata);
   for (i = 0; i < h->shortcuts; i++)
   {
      enum ozone_home_id id = h->dock[i].id;
      int cx = ozone_home_button_x(h, i) + h->step / 2;
      int cy = ozone_home_button_y(h, i) + h->diameter / 2;
      bool focused = h->lower && h->button == i;
      uint32_t rgb = ozone_home_style[id].color;
      float tint[16] = COLOR_HEX_TO_FLOAT(rgb, 1.0f);
      if (focused)
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
               cx, cy, h->diameter + pad * 2, accent);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
            cx, cy, h->diameter, focused ? ozone->theme->selection : surface);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, id,
            cx, cy, h->diameter * 3 / 4, id == OZ_HOME_MENU ? ink : tint);
   }
   gfx_display_blend_end(disp->dispctx, userdata);
   for (i = 0; i < h->shortcuts; i++)
      ozone_home_text(ozone, dims, h->dock[i].label,
            ozone_home_button_x(h, i) + h->step / 2,
            ozone_home_button_y(h, i) + h->diameter + gap,
            h->step - pad, h->lower && h->button == i
                  ? ozone->theme->text_selected_rgba : ozone->theme->text_rgba, false);
}
