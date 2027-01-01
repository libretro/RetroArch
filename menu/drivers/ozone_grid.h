/* Borrow strings only for the lifetime of the All Games catalog. */
static const enum msg_hash_enums ozone_grid_sorts[] = {
   MENU_ENUM_LABEL_VALUE_OZONE_GRID_RECENT,
   MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_ASCENDING,
   MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_DESCENDING,
   MENU_ENUM_LABEL_VALUE_OZONE_GRID_PLAYTIME,
   MENU_ENUM_LABEL_VALUE_OZONE_GRID_MOST_PLAYED
};

enum ozone_grid_filter
{
   OZ_FILTER_ALL, OZ_FILTER_HISTORY, OZ_FILTER_FAVORITES,
   OZ_FILTER_SYSTEM, OZ_FILTER_CORE
};

static int ozone_grid_compare_choices(const void *a, const void *b)
{
   const ozone_grid_choice_t *x = (const ozone_grid_choice_t*)a;
   const ozone_grid_choice_t *y = (const ozone_grid_choice_t*)b;
   if (x->kind != y->kind)
      return x->kind < y->kind ? -1 : 1;
   return strcasecmp(x->name, y->name);
}

static const char *ozone_grid_key(playlist_t *pl,
      const struct playlist_entry *e, unsigned kind)
{
   return playlist_entry_group_key(pl, e, kind == OZ_FILTER_SYSTEM
         ? PLAYLIST_VIEW_GROUP_SYSTEM : PLAYLIST_VIEW_GROUP_CORE, NULL);
}

/* Keep the fixed choices in front. The rest borrow catalog strings. */
static unsigned ozone_grid_unique_choices(ozone_grid_choice_t *choices,
      unsigned base, unsigned n)
{
   unsigned i;
   qsort(choices + base, n - base, sizeof(*choices), ozone_grid_compare_choices);
   for (i = base; i < n; i++)
      if (ozone_grid_compare_choices(&choices[base - 1], &choices[i]))
         choices[base++] = choices[i];
   return base;
}

static void ozone_grid_choices(ozone_handle_t *ozone, playlist_t *pl)
{
   ozone_grid_t *b = &ozone->home.browser;
   unsigned i, kind, n = 0, base;
   unsigned count = (unsigned)playlist_size(pl);
   size_t capacity = count < 256 ? 3 + 2 * count : 512;
   ozone_grid_choice_t *choices;
   if (b->choices)
      return;
   choices = (ozone_grid_choice_t*)malloc(capacity * sizeof(*choices));
   if (!choices)
      return;
   choices[n].kind = OZ_FILTER_ALL;
   choices[n++].name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_ALL);
   if (!ozone->home.collection && !b->selected
         && config_get_ptr()->bools.history_list_enable
         && ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY) >= 0)
   {
      choices[n].kind = OZ_FILTER_HISTORY;
      choices[n++].name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_GRID_RECENT);
   }
   if (ozone_home_tab(ozone, OZONE_SYSTEM_TAB_FAVORITES) >= 0
         || ozone->home.browser.pending_favorites)
   {
      choices[n].kind = OZ_FILTER_FAVORITES;
      choices[n++].name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB);
   }
   base = n;
   for (i = 0; i < count; i++)
   {
      const struct playlist_entry *e = NULL;
      /* Compact before growing so repeated systems and cores
       * do not reserve two slots per game for the whole view. */
      if (capacity - n < 2)
      {
         n = ozone_grid_unique_choices(choices, base, n);
         if (n > capacity / 2)
         {
            ozone_grid_choice_t *grown;
            /* A diverse catalog gets one final allocation. */
            size_t remaining = count - i;
            if (remaining > (SIZE_MAX / sizeof(*choices) - n) / 2
                  || remaining > ((unsigned)-1 - n) / 2)
               goto error;
            capacity = n + 2 * remaining;
            grown = (ozone_grid_choice_t*)realloc(choices,
                  capacity * sizeof(*choices));
            if (!grown)
               goto error;
            choices = grown;
         }
      }
      playlist_get_index(pl, i, &e);
      for (kind = OZ_FILTER_SYSTEM; kind <= OZ_FILTER_CORE; kind++)
      {
         const char *key = ozone_grid_key(pl, e, kind);
         if (!string_is_empty(key))
         {
            choices[n].kind = kind;
            choices[n++].name = key;
         }
      }
   }
   b->choice_count = ozone_grid_unique_choices(choices, base, n);
   if (b->choice_count < capacity / 2)
   {
      ozone_grid_choice_t *compact = (ozone_grid_choice_t*)realloc(
            choices, b->choice_count * sizeof(*choices));
      if (compact)
         choices = compact;
   }
   b->choices = choices;
   return;

error:
   free(choices);
}

static int ozone_grid_compare_rows(const void *a, const void *b)
{
   const ozone_grid_row_t *x = (const ozone_grid_row_t*)a;
   const ozone_grid_row_t *y = (const ozone_grid_row_t*)b;
   int cmp = strcasecmp(x->key.name, y->key.name);
   if (cmp)
      return cmp;
   return (x->index > y->index) - (x->index < y->index);
}

static int ozone_grid_compare_runtime(const void *a, const void *b)
{
   const ozone_grid_row_t *x = (const ozone_grid_row_t*)a;
   const ozone_grid_row_t *y = (const ozone_grid_row_t*)b;
   if (x->key.value != y->key.value)
      return x->key.value > y->key.value ? -1 : 1;
   return (x->index > y->index) - (x->index < y->index);
}

static int ozone_grid_reverse(const void *a, const void *b)
{
   return ozone_grid_compare_rows(b, a);
}

/* Pack forward in the sort allocation. Each index replaces only
 * bytes already read. A failed shrink leaves the packed order valid. */
static void ozone_grid_finish_order(ozone_grid_t *b)
{
   const ozone_grid_row_t *rows = (const ozone_grid_row_t*)b->order;
   unsigned *order = (unsigned*)b->order;
   unsigned i;
   if (ozone_grid_effective_sort(b))
      for (i = 0; i < b->matches; i++)
         order[i] = rows[i].index;
   /* A non-NULL empty order distinguishes no matches from no filter. */
   order = (unsigned*)realloc(b->order,
         (b->matches ? b->matches : 1) * sizeof(*order));
   if (order)
      b->order = order;
}

/* Never reorder the underlying playlist. The source index travels with
 * each tile through filtering, sorting, thumbnail lookup and dispatch. */
static void ozone_grid_rebuild(ozone_home_t *h, playlist_t *pl)
{
   ozone_grid_t *b = &h->browser;
   unsigned i, count = (unsigned)playlist_size(pl);
   const ozone_grid_choice_t *choice = b->filter ? &b->choices[b->filter] : NULL;
   unsigned sort = ozone_grid_effective_sort(b);
   size_t stride = sort ? sizeof(ozone_grid_row_t) : sizeof(unsigned);
   playlist_t *favorites = g_defaults.content_favorites;
   playlist_dedup_t *seen = NULL;
   free(b->order);
   b->order = NULL;
   b->dirty = b->reading = false;
   b->next = b->matches = 0;
   h->page_start = h->tile = 0;
   if (!count || (!b->filter && !sort && !*b->query))
      return;
   if (choice && choice->kind == OZ_FILTER_HISTORY && h->catalog
         && h->catalog->view && count > h->catalog->ends[0])
      count = h->catalog->ends[0];
   if (count <= SIZE_MAX / stride)
      b->order = malloc((count ? count : 1) * stride);
   if (!b->order)
   {
      b->filter = b->sort = 0;
      return;
   }
   if (choice && choice->kind == OZ_FILTER_FAVORITES && favorites)
   {
      seen = playlist_dedup_init();
      if (seen)
         playlist_dedup_seed_step(seen, favorites, NULL, NULL);
   }
   for (i = 0; i < count; i++)
   {
      const struct playlist_entry *e = NULL;
      ozone_grid_row_t *row;
      playlist_get_index(pl, i, &e);
      if (!e)
         continue;
      if (*b->query && !compat_strcasestr(!string_is_empty(e->label) ? e->label :
               e->path ? path_basename(e->path) : "", b->query))
         continue;
      if (choice)
      {
         if (choice->kind == OZ_FILTER_FAVORITES && (!favorites
               || !playlist_dedup_check_add(seen, favorites, e->path, false)))
            continue;
         if (choice->kind >= OZ_FILTER_SYSTEM
               && strcasecmp(ozone_grid_key(pl, e, choice->kind), choice->name))
            continue;
      }
      if (!sort)
      {
         ((unsigned*)b->order)[b->matches++] = i;
         continue;
      }
      row = &((ozone_grid_row_t*)b->order)[b->matches++];
      row->index = i;
      if (sort == 1 || sort == 2)
         row->key.name = !string_is_empty(e->label) ? e->label :
               e->path ? path_basename(e->path) : "";
      else
         row->key.value = 0;
   }
   playlist_dedup_free(seen);
   if (sort == 1 || sort == 2)
   {
      qsort(b->order, b->matches, sizeof(ozone_grid_row_t),
            sort == 1 ? ozone_grid_compare_rows : ozone_grid_reverse);
      ozone_grid_finish_order(b);
   }
   else if (sort >= 3)
      b->reading = true;
   else if (b->matches < count / 2)
      ozone_grid_finish_order(b);
}

static bool ozone_grid_runtime_step(ozone_home_t *h, playlist_t *pl,
      const settings_t *settings)
{
   ozone_grid_t *b = &h->browser;
   retro_time_t deadline = cpu_features_get_time_usec() + 1500;
   while (b->next < b->matches)
   {
      const struct playlist_entry *e = NULL;
      ozone_grid_row_t *row = &((ozone_grid_row_t*)b->order)[b->next++];
      playlist_get_index(pl, row->index, &e);
      if (e && !string_is_empty(e->core_path) && !string_is_equal(e->core_path, "DETECT"))
      {
         runtime_log_t *log = runtime_log_init(e->path, e->core_path,
               settings->paths.directory_runtime_log, settings->paths.directory_playlist,
               !settings->bools.content_runtime_log_aggregate);
         if (log)
         {
            row->key.value = b->sort == 3 ? (uint64_t)log->runtime.hours * 3600
                  + log->runtime.minutes * 60 + log->runtime.seconds : log->play_count;
            free(log);
         }
      }
      if (!ozone_catalog_budget(&deadline))
         return false;
   }
   qsort(b->order, b->matches, sizeof(ozone_grid_row_t), ozone_grid_compare_runtime);
   ozone_grid_finish_order(b);
   b->reading = false;
   h->page_start = h->tile = 0;
   return true;
}

static unsigned ozone_grid_options(const ozone_grid_t *b)
{
   return b->popup == OZ_GRID_SORT ? ARRAY_SIZE(ozone_grid_sorts) : b->choice_count;
}

static unsigned ozone_grid_first(const ozone_grid_t *b)
{
   unsigned n = ozone_grid_options(b);
   return n > 6 && b->choice > 2 ? MIN(n - 6, b->choice - 2) : 0;
}

static void ozone_grid_choice_move(ozone_grid_t *b, int delta)
{
   int max = (int)ozone_grid_options(b) - 1;
   b->choice = (unsigned)MAX(0, MIN(max, (int)b->choice + delta));
}

/* Keep the original 0..3 scale so existing presets remain valid. */
static float ozone_grid_value(const ozone_grid_t *b, unsigned field)
{
   unsigned screen = b->lists ? MENU_LAYOUT_LISTS : MENU_LAYOUT_GAMES;
#ifdef HAVE_HOME_PLACEMENT
   return menu_grid_placement_value(screen, field);
#else
   return config_get_ptr()->floats.ozone_grid_layout[screen][field];
#endif
}

static float ozone_grid_target(const ozone_grid_t *b)
{
   float value = ozone_grid_value(b, 0);
   return value >= 0.0f ? MIN(value, 3.0f) : 0.0f;
}

static void ozone_grid_zoom(const ozone_grid_t *b, float level)
{
   settings_t *settings = config_get_ptr();
   float zoom = MAX(0.0f, MIN(3.0f, level));
   unsigned screen = b->lists ? MENU_LAYOUT_LISTS : MENU_LAYOUT_GAMES;
   if (zoom != settings->floats.ozone_grid_layout[screen][0])
      configuration_set_float(settings, settings->floats.ozone_grid_layout[screen][0], zoom);
}

static void ozone_grid_zoom_at(const ozone_grid_t *b, int x, bool drag)
{
   int dx = x - b->zoom_x;
   if (!drag && (dx < 0 || dx > b->zoom_w))
      ozone_grid_zoom(b, ozone_grid_target(b)
            + (dx < 0 ? -0.15f : 0.15f));
   else if (b->zoom_w)
      ozone_grid_zoom(b, 3.0f * dx / b->zoom_w);
}

/* Work in fractional rows so changing the UI scale preserves the view. */
static int ozone_source_limit(const ozone_grid_t *b)
{
   return MAX(0, (int)b->source_count + 1 - (int)b->visible_sources);
}

static int ozone_source_thumb(const ozone_grid_t *b)
{
   int height = b->source_h * (int)b->visible_sources;
   return MIN(height, MAX(b->source_h / 2,
         (int)(height * (float)b->visible_sources / (b->source_count + 1))));
}

static void ozone_grid_source_move(ozone_grid_t *b, int delta)
{
   int pos = (int)b->cursor + delta;
   b->cursor = (unsigned)MAX(0, MIN((int)b->source_count, pos));
   b->focus = OZ_GRID_SOURCES;
   if (b->cursor < b->source_target)
      b->source_target = (float)b->cursor;
   else if (b->visible_sources && b->cursor + 1 > b->source_target + b->visible_sources)
      b->source_target = (float)(b->cursor + 1 - b->visible_sources);
}

static void ozone_grid_source_scroll(ozone_grid_t *b, int delta)
{
   if (!b->source_drag)
   {
      float old = b->source_target;
      b->source_target = MAX(0.0f, MIN((float)ozone_source_limit(b), old + delta));
      if (b->focus == OZ_GRID_SOURCES && b->visible_sources)
      {
         int first = (int)roundf(b->source_target);
         int last = MIN((int)b->source_count, first + (int)b->visible_sources - 1);
         int cursor = (int)b->cursor + first - (int)roundf(old);
         b->cursor = (unsigned)MAX(first, MIN(last, cursor));
      }
   }
}

static void ozone_source_tick(ozone_grid_t *b, retro_time_t now, bool reduced)
{
   float limit = (float)ozone_source_limit(b);
   float dt = now > b->source_time ? (float)(now - b->source_time) : 0.0f;
   int pixels;
   b->source_time = now;
   b->source_target = MAX(0.0f, MIN(limit, b->source_target));
   if (reduced || b->source_drag || fabsf(b->source_target - b->source_pos) < 0.001f)
      b->source_pos = b->source_target;
   else
      b->source_pos += (b->source_target - b->source_pos) * (1.0f - expf(-dt / 85000.0f));
   b->source_pos = MAX(0.0f, MIN(limit, b->source_pos));
   pixels = (int)roundf(b->source_pos * b->source_h);
   b->first_source = pixels / b->source_h;
   b->source_offset = pixels % b->source_h;
}

static void ozone_source_drag(ozone_home_t *h, int y, retro_time_t now)
{
   ozone_grid_t *b = &h->browser;
   int dy = VIDEO_POS_Y(h->press_pos) - y;
   int limit = ozone_source_limit(b);
   float next;
   if (!b->scrolling && abs(dy) <= MAX(4, b->source_h / 12))
      return;
   b->scrolling = h->dragged = true;
   if (b->source_thumb)
   {
      int travel = b->source_h * (int)b->visible_sources - ozone_source_thumb(b);
      next = b->source_start - dy * (float)limit / MAX(1, travel);
   }
   else
      next = b->source_start + (float)dy / b->source_h;
   next = MAX(0.0f, MIN((float)limit, next));
   if (next != b->source_target)
   {
      float dt = (float)MAX(1000, now - b->sample_time);
      float speed = (next - b->source_target) * 1000000.0f / dt;
      b->source_speed += (speed - b->source_speed) * (1.0f - expf(-dt / 40000.0f));
      b->sample_time = now;
      b->source_target = next;
   }
}

static void ozone_grid_source_toggle(ozone_home_t *h, unsigned index)
{
   ozone_grid_t *b = &h->browser;
   if (!b->source_w || index > b->source_count)
      return;
   b->cursor = index;
   ozone_grid_source_move(b, 0);
   if (!index)
   {
      free(b->sources);
      b->sources = NULL;
      b->selected = 0;
   }
   else
   {
      if (!b->sources)
         b->sources = (bool*)calloc(b->source_count, sizeof(bool));
      if (!b->sources)
         return;
      if (b->sources[index - 1])
         b->selected--;
      else
         b->selected++;
      b->sources[index - 1] = !b->sources[index - 1];
   }
   ozone_home_clear_catalog(h);
   b->position = b->destination = 0;
   b->offset = b->scroll_rows = 0;
   h->page_start = h->tile = h->count = h->total = 0;
   h->active = false;
}

static int ozone_grid_back_width(const ozone_grid_t *b)
{
   return MIN(b->tab_x, b->tab_y * 3 / 2);
}

static int ozone_grid_hit(const ozone_home_t *h, int x, int y)
{
   const ozone_grid_t *b = &h->browser;
   if (b->popup)
   {
      int dy = y - b->menu_y - b->line / 4;
      if (x >= b->menu_x && x < b->menu_x + b->menu_w && dy >= 0 && dy < b->line * 6)
      {
         unsigned i = ozone_grid_first(b) + dy / b->line;
         if (i < ozone_grid_options(b))
            return OZ_GRID_CHOICE + (int)i;
      }
      return OZ_GRID_DISMISS;
   }
   if (b->zoom_w && abs(y - b->zoom_y) < b->zoom_pad && x >= b->zoom_x - 2 * b->zoom_pad
         && x <= b->zoom_x + b->zoom_w + 2 * b->zoom_pad)
      return OZ_GRID_ZOOM;
   if (y >= 0 && y < b->tab_y && x >= 0 && x < ozone_grid_back_width(b))
      return OZ_GRID_BACK;
#ifdef HAVE_HOME_PLACEMENT
   if (y >= 0 && y < b->tab_y && x >= 2 * (b->tab_x + b->tab_w) - ozone_grid_back_width(b)
         && !config_get_ptr()->bools.kiosk_mode_enable)
      return OZ_GRID_EDIT;
#endif
   if (y < b->tab_y && (x < b->tab_x || x >= b->tab_x + 2 * b->tab_w))
      return (b->lists || h->collection) ? OZ_GRID_GAMES : OZ_GRID_LISTS;
   if (y < b->tab_y)
      return x < b->tab_x + b->tab_w ? OZ_GRID_GAMES : OZ_GRID_LISTS;
   if (x >= 0 && x < b->source_w && y >= b->source_y)
   {
      unsigned row = (y - b->source_y + b->source_offset) / b->source_h;
      if (y - b->source_y < (int)b->visible_sources * b->source_h && b->first_source + row <= b->source_count)
         return OZ_GRID_CHOICE + b->first_source + row;
   }
   if (!b->lists && y >= b->tab_y && y < h->top && x >= 0)
   {
      if (x < b->zoom_margin)
         return OZ_GRID_FILTER;
      if (x > 2 * (b->tab_x + b->tab_w) - b->zoom_margin)
         return OZ_GRID_SORT;
   }
   return -1;
}

static void ozone_grid_tab(ozone_home_t *h, bool lists)
{
   ozone_grid_t *b = &h->browser;
   if (h->collection)
      ozone_home_leave_collection(h);
   if (lists != b->lists)
   {
      b->saved[b->lists] = h->page_start + h->tile;
      b->lists = lists;
      h->page_start = b->saved[lists];
      h->tile = 0;
      h->active = false;
   }
   b->focus = b->popup = 0;
}

static void ozone_grid_search_cb(void *userdata, const char *text)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   ozone_handle_t *ozone = (ozone_handle_t*)menu_st->userdata;
   if (text && ozone && menu_st->driver_ctx == &menu_ctx_ozone &&
         ozone->home.grid && !ozone->home.browser.lists)
   {
      ozone_grid_t *b = &ozone->home.browser;
      strlcpy(b->query, text, sizeof(b->query));
      b->focus = 0;
      b->dirty = true;
   }
   menu_input_dialog_end();
}

static void ozone_grid_search(ozone_grid_t *b)
{
   menu_input_ctx_line_t line = {0};
   line.label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH);
   line.label_setting = "no_setting";
   line.cb = ozone_grid_search_cb;
   line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
   line.initial_text = b->query;
   menu_input_dialog_start(&line);
}

static void ozone_grid_back(ozone_home_t *h)
{
   if (!h->browser.lists && *h->browser.query)
   {
      h->browser.query[0] = '\0';
      h->browser.dirty = true;
      return;
   }
   if (h->collection)
   {
      ozone_grid_tab(h, true);
      return;
   }
   ozone_home_clear(h);
   h->active = h->grid = false;
   h->tile = h->saved_tile;
   h->lower = h->saved_lower;
}

static void ozone_grid_control(ozone_handle_t *ozone, unsigned control)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   if (!b->popup && (control == OZ_GRID_SOURCES || control >= OZ_GRID_CHOICE))
      ozone_grid_source_toggle(h, control == OZ_GRID_SOURCES
            ? b->cursor : control - OZ_GRID_CHOICE);
#ifdef HAVE_HOME_PLACEMENT
   else if (control == OZ_GRID_EDIT)
      menu_grid_placement_open(b->lists ? MENU_LAYOUT_LISTS : MENU_LAYOUT_GAMES, 0);
#endif
   else if (control == OZ_GRID_BACK)
      ozone_grid_back(h);
   else if (control == OZ_GRID_DISMISS)
      b->popup = 0;
   else if (control >= OZ_GRID_CHOICE && b->popup)
   {
      unsigned i = control - OZ_GRID_CHOICE;
      if (i >= ozone_grid_options(b))
         return;
      if (b->popup == OZ_GRID_FILTER)
         b->filter = i;
      else
         b->sort = i;
      b->popup = b->focus = 0;
      b->dirty = true;
   }
   else if (control == OZ_GRID_GAMES || control == OZ_GRID_LISTS)
      ozone_grid_tab(h, control == OZ_GRID_LISTS);
   else if (control == OZ_GRID_FILTER || control == OZ_GRID_SORT)
   {
      if (h->catalog && !h->catalog->done)
         return;
      if (control == OZ_GRID_FILTER)
      {
         ozone_grid_choices(ozone, h->catalog && h->catalog->view
               ? h->catalog->view : g_defaults.content_history);
         if (!b->choice_count)
            return;
      }
      b->focus = b->popup = control;
      b->choice = control == OZ_GRID_FILTER ? b->filter : b->sort;
   }
}

static bool ozone_grid_input(ozone_handle_t *ozone, enum menu_action action)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   if (b->popup)
   {
      switch (action)
      {
         case MENU_ACTION_CANCEL: b->popup = 0; break;
         case MENU_ACTION_OK: ozone_grid_control(ozone, OZ_GRID_CHOICE + b->choice); break;
         case MENU_ACTION_UP: ozone_grid_choice_move(b, -1); break;
         case MENU_ACTION_DOWN: ozone_grid_choice_move(b, 1); break;
         case MENU_ACTION_LEFT:
         case MENU_ACTION_SCROLL_UP: ozone_grid_choice_move(b, -6); break;
         case MENU_ACTION_RIGHT:
         case MENU_ACTION_SCROLL_DOWN: ozone_grid_choice_move(b, 6); break;
         default: break;
      }
      return true;
   }
   if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
   {
      ozone_grid_tab(h, !b->lists && !h->collection);
      return true;
   }
   if (action == MENU_ACTION_SCROLL_HOME || action == MENU_ACTION_SCROLL_END)
   {
      ozone_home_move(h, action == MENU_ACTION_SCROLL_HOME
            ? -(int)h->total : (int)h->total, false);
      return true;
   }
   if (b->focus == OZ_GRID_ZOOM)
   {
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
         ozone_grid_zoom(b, ozone_grid_target(b)
               + (action == MENU_ACTION_LEFT ? -0.15f : 0.15f));
      else if (action == MENU_ACTION_UP)
         b->focus = (b->lists || h->collection) ? OZ_GRID_LISTS : OZ_GRID_GAMES;
      else if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_DOWN || action == MENU_ACTION_OK)
         b->focus = 0;
      return true;
   }
   if (b->focus)
   {
      if (action == MENU_ACTION_CANCEL)
         b->focus = 0;
      else if (action == MENU_ACTION_OK)
         ozone_grid_control(ozone, b->focus);
      else if (b->focus == OZ_GRID_SOURCES)
      {
         if (action == MENU_ACTION_RIGHT)
            b->focus = 0;
         else if (action == MENU_ACTION_UP && !b->cursor)
            b->focus = OZ_GRID_FILTER;
         else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
            ozone_grid_source_move(b, action == MENU_ACTION_UP ? -1 : 1);
      }
#ifdef HAVE_HOME_PLACEMENT
      else if (b->focus == OZ_GRID_LISTS && action == MENU_ACTION_RIGHT
            && !config_get_ptr()->bools.kiosk_mode_enable)
         b->focus = OZ_GRID_EDIT;
      else if (b->focus == OZ_GRID_EDIT)
      {
         if (action == MENU_ACTION_LEFT)
            b->focus = OZ_GRID_LISTS;
         else if (action == MENU_ACTION_DOWN)
            b->focus = 0;
      }
#endif
      else if (b->focus == OZ_GRID_BACK)
      {
         if (action == MENU_ACTION_RIGHT)
            b->focus = OZ_GRID_GAMES;
         else if (action == MENU_ACTION_DOWN)
            b->focus = 0;
      }
      else if (b->focus == OZ_GRID_GAMES && action == MENU_ACTION_LEFT)
         b->focus = OZ_GRID_BACK;
      else if (b->focus == OZ_GRID_GAMES || b->focus == OZ_GRID_LISTS)
      {
         if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
            b->focus = b->focus == OZ_GRID_GAMES ? OZ_GRID_LISTS : OZ_GRID_GAMES;
         else if (action == MENU_ACTION_DOWN)
            ozone_grid_tab(h, b->focus == OZ_GRID_LISTS);
      }
      else if (action == MENU_ACTION_RIGHT || action == MENU_ACTION_LEFT)
         b->focus = action == MENU_ACTION_RIGHT ? OZ_GRID_SORT : OZ_GRID_FILTER;
      else if (action == MENU_ACTION_UP)
         b->focus = b->zoom_w ? OZ_GRID_ZOOM : OZ_GRID_GAMES;
      else if (action == MENU_ACTION_DOWN)
      {
         if (b->focus == OZ_GRID_FILTER && b->source_w)
            ozone_grid_source_move(b, 0);
         else
            b->focus = 0;
      }
      return true;
   }
   if (action == MENU_ACTION_UP && h->page_start + h->tile < h->columns)
   {
      b->focus = b->zoom_w ? OZ_GRID_ZOOM : OZ_GRID_FILTER;
      return true;
   }
   if (action == MENU_ACTION_LEFT && !b->lists && !(h->tile % h->columns))
   {
      if (b->source_w)
         ozone_grid_source_move(b, 0);
      else
         b->focus = h->tile ? OZ_GRID_SORT : OZ_GRID_FILTER;
      return true;
   }
   return !h->count && action != MENU_ACTION_CANCEL;
}
