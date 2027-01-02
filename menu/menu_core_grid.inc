/* Category tiles share the menu's selection, stack and search terms. */
/* Group indices are one-based. Zero displays all native rows including
 * Load Core actions. Keep the menu selection in native coordinates. */
struct core_group
{
   char name[256], label[256];
   size_t *indices;
   size_t count, capacity;
   bool system;
};

static struct
{
   struct core_group *groups;
   size_t count, active, focus, top;
   bool focused;
} core_sidebar;

static void core_sidebar_clear(void)
{
   size_t i;
   for (i = 0; i < core_sidebar.count; i++)
      free(core_sidebar.groups[i].indices);
   free(core_sidebar.groups);
   memset(&core_sidebar, 0, sizeof(core_sidebar));
}

#ifdef HAVE_OZONE
void menu_core_sidebar_begin(void)
{
   core_sidebar_clear();
   menu_driver_state.selection_ptr = 0;
   core_grid.first[2] = 1;
   core_grid.scroll_offset = 0;
}

void menu_core_sidebar_add(const char *name, const char *label, bool system, size_t index)
{
   size_t i;
   struct core_group *group;
   for (i = 0; i < core_sidebar.count; i++)
   {
      int order;
      group = &core_sidebar.groups[i];
      order = (int)group->system - (int)system;
      if (!order)
         order = strcasecmp(group->name, name);
      if (order >= 0)
         break;
   }
   if (i == core_sidebar.count || core_sidebar.groups[i].system != system
         || !string_is_equal_noncase(core_sidebar.groups[i].name, name))
   {
      struct core_group *groups = (struct core_group*)realloc(core_sidebar.groups,
            (core_sidebar.count + 1) * sizeof(*groups));
      if (!groups)
         return;
      core_sidebar.groups = groups;
      group = &groups[i];
      memmove(group + 1, group, (core_sidebar.count - i) * sizeof(*group));
      core_sidebar.count++;
      memset(group, 0, sizeof(*group));
      strlcpy(group->name, name, sizeof(group->name));
      strlcpy(group->label, label, sizeof(group->label));
      group->system = system;
   }
   group = &core_sidebar.groups[i];
   if (group->count && group->indices[group->count - 1] == index)
      return;
   if (group->count == group->capacity)
   {
      size_t capacity = group->capacity ? group->capacity * 2 : 4;
      size_t *indices = (size_t*)realloc(group->indices, capacity * sizeof(size_t));
      if (!indices)
         return;
      group->indices = indices;
      group->capacity = capacity;
   }
   group->indices[group->count++] = index;
}
#endif

static const char *core_sidebar_label(size_t id)
{
   return id ? core_sidebar.groups[id - 1].label
         : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_ALL);
}

static size_t core_native_index(const struct core_group *group, size_t index)
{
   return group && index ? group->indices[index - 1] : index;
}

static size_t core_visible_index(const struct core_group *group, size_t index)
{
   size_t lo = 0, hi;
   if (!group || !index)
      return index;
   hi = group->count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (group->indices[mid] < index)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo < group->count ? lo + 1 : 0;
}

static void core_grid_reset(void)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(core_grid.icons); i++)
      gfx_surface_free(core_grid.icons[i].surface);
   memset(&core_grid, 0, sizeof(core_grid));
}

static bool core_grid_is_load(void)
{
   const menu_rows_t *stack = MENU_LIST_GET(menu_driver_state.entries.list, 0);
   return stack && stack->size && string_is_equal(
         stack->list[stack->size - 1].label, MENU_ENUM_LABEL_CORE_LIST_STR);
}

static const char *core_grid_category(void)
{
   const menu_rows_t *stack = MENU_LIST_GET(menu_driver_state.entries.list, 0);
   if (stack && stack->size && stack->list[stack->size - 1].type == FILE_TYPE_CORE_CATEGORY)
      return core_grid_is_load() ? stack->list[stack->size - 1].alt
            : stack->list[stack->size - 1].path;
   return NULL;
}

#ifdef HAVE_HOME_PLACEMENT
static bool core_grid_has_layout(void)
{
   const char *driver = menu_driver_ident();
   return string_is_equal(driver, "ozone") || string_is_equal(driver, "xmb");
}

static unsigned core_grid_screen(void)
{
   return core_grid_is_load() ? MENU_LAYOUT_LOAD : MENU_LAYOUT_DOWNLOADER;
}

static float core_grid_level(bool list)
{
   float value = menu_grid_placement_value(core_grid_screen(), list ? 2 : 0);
   return value >= 0.0f && value <= 3.0f ? 2.0f - value : 0.0f;
}
#endif

static void core_grid_set_zoom(bool list, float target)
{
   core_grid.zoom_target = target;
#ifdef HAVE_HOME_PLACEMENT
   if (core_grid_has_layout())
   {
      settings_t *settings = config_get_ptr();
      unsigned screen = core_grid_screen();
      configuration_set_float(settings, grid_layout_fields(settings, screen)[list ? 2 : 0],
            2.0f - target);
   }
#else
   (void)list;
#endif
}

static void core_grid_slide(bool list, int width, int x)
{
   int start = width * 2 / 5;
   int travel = MAX(1, width * 3 / 5 - start);
   int dx = x - core_grid.thumb_offset - start;
   core_grid_set_zoom(list, 2.0f - 3.0f * MAX(0, MIN(dx, travel)) / travel);
}

static int core_grid_thumb(int width)
{
   int start = width * 2 / 5;
   int travel = width * 3 / 5 - start;
   return start + (int)roundf((2.0f - core_grid.zoom_target) * travel / 3.0f);
}

/* Match Show All's time-based easing. Only advance once per input frame,
 * so drawing and hit testing use the same cell size. */
static void core_grid_update_zoom(void)
{
   retro_time_t now = menu_driver_get_current_time();
   float delta = core_grid.zoom_target - core_grid.zoom;
   if (!core_grid.zoom_time || now < core_grid.zoom_time || fabsf(delta) < 0.001f
         || (config_get_ptr()->bools.ozone_reduce_motion
            && string_is_equal(menu_driver_ident(), "ozone")))
      core_grid.zoom = core_grid.zoom_target;
   else
      core_grid.zoom += delta * (1.0f - expf(-(now - core_grid.zoom_time) / 55000.0f));
   core_grid.zoom_time = now;
}

/* Keep short GLUI grids balanced at both the default and scaled pitch. */
static bool core_grid_balance(struct core_grid_layout *g, size_t count)
{
   if (count >= (size_t)(g->columns * g->rows)
         || !string_is_equal(menu_driver_ident(), "glui"))
      return false;
   g->rows = ((int)count + g->columns - 1) / g->columns;
   g->columns = ((int)count + g->rows - 1) / g->rows;
   return true;
}

static void core_grid_scrollbar(struct core_grid_layout *g, size_t count)
{
   int total = (int)((count + g->columns - 1) / g->columns);
   int height;
   g->rail = 0;
   if (total <= g->rows || (!g->split && !string_is_equal(menu_driver_ident(), "glui")))
      return;
   g->rail = MAX(2, MIN(g->bar / 6, g->width / 64));
   if (g->columns * g->pitch > g->width - 3 * g->rail)
      g->pitch = MAX(1, (g->width - 3 * g->rail) / g->columns);
   height = g->rows * g->pitch;
   g->limit = total - g->rows;
   g->grip = menu_browser_scrollbar_height(height, g->rail, (float)g->rows / total);
   g->travel = height - g->grip;
}

static void core_grid_layout_init(struct core_grid_layout *g, unsigned dims,
      size_t selection, const menu_rows_t *rows, size_t count)
{
   int area, target;
   size_t cols, last, row;
   bool list = rows->list[0].type == FILE_TYPE_CORE_BACK;
   size_t *first = &core_grid.first[list ? 2 : (core_grid_category() ? 1 : 0)];
   float zoom = core_grid.zoom;
#ifdef HAVE_HOME_PLACEMENT
   if (menu_grid_placement_active())
      zoom = core_grid_level(list);
#endif
   g->width   = VIDEO_SCALE_W(dims);
   g->height  = VIDEO_SCALE_H(dims);
   g->bar     = MAX(12, g->height / 16);
   g->split = list && !core_grid_category() && string_is_equal(menu_driver_ident(), "ozone");
   g->portrait = g->split && g->height > g->width;

   area       = MAX(1, g->height - 3 * g->bar);
   g->sidebar = !g->split ? 0 : g->portrait ? g->width
         : MIN(g->width / 3, MAX(g->width / 5, g->height * 2 / 5));
   g->step = MAX(1, area / (g->portrait ? 10 : 9));
   g->slots = area / g->step;
   if (g->split)
   {
      if (core_sidebar.focus < core_sidebar.top)
         core_sidebar.top = core_sidebar.focus;
      if (core_sidebar.focus >= core_sidebar.top + g->slots)
         core_sidebar.top = core_sidebar.focus + 1 - g->slots;
   }
   if (list)
   {
      /* Row zero is the Back button in the header. */
      g->columns = 1;
      g->pitch   = MIN(MAX(48, (int)(area / (6.0f + zoom))),
            MIN(area, MAX(40, g->width / 4)));
      g->rows    = MIN(8, area / g->pitch);
      if (g->split)
      {
         g->pitch = MAX(1, (int)(area / ((g->portrait ? 8.0f : 6.0f) + zoom)));
         g->rows = MAX(1, (area + 1) / g->pitch);
      }
      core_grid_scrollbar(g, count - 1);
      g->left    = g->split ? g->width / 64 : g->width / 32;
      g->top     = 2 * g->bar;
      *first     = MAX((size_t)1, MIN(*first, selection));
      if (selection >= *first + g->rows)
         *first = selection + 1 - g->rows;
      if (*first + g->rows > count)
         *first = count > (size_t)g->rows ? count - g->rows : 1;
      g->first = *first;
      return;
   }
   /* Scale the original default pitch, not an integer row count. */
   target     = MAX(48, area / 3);
   if (g->width <= 400)
      target = MAX(target, 100);
   g->columns = MAX(1, MIN(8, (g->width + target / 2) / target));
   g->rows    = MAX(1, MIN(6, (area + target / 2) / target));
   g->pitch   = MAX(1, MIN(area / g->rows, g->width / g->columns));
   if (core_grid_balance(g, rows->size))
   {
      /* Keep a single result close to the chosen zoom level. */
      g->pitch = MIN(g->pitch * 6 / 5,
            MIN(area / g->rows, g->width / g->columns));
   }
   /* RGUI's fixed bitmap font needs room for a caption and icon.
    * Spread the full slider travel over the legible range. */
   if (zoom > 0 && g->pitch < 128 && string_is_equal(menu_driver_ident(), "rgui"))
      g->pitch -= (int)roundf(MAX(0, g->pitch - 64) * zoom / 2.0f);
   else
      g->pitch = MIN(MIN(area, g->width),
            MAX(1, (int)roundf(g->pitch * (1.0f - zoom / 4.0f))));
   g->columns = MIN(8, g->width / g->pitch);
   g->rows = MIN(6, area / g->pitch);
   core_grid_balance(g, rows->size);
   core_grid_scrollbar(g, rows->size);
   g->left    = (g->width - 3 * g->rail - g->columns * g->pitch) / 2;
   g->top     = 2 * g->bar + (area - g->rows * g->pitch) / 2;
   cols       = g->columns;
   row        = selection / cols;
   last       = (rows->size - 1) / cols;
   *first = MIN(*first, row);
   if (row >= *first + g->rows)
      *first = row + 1 - g->rows;
   *first = MIN(*first, last + 1 > (size_t)g->rows
         ? last + 1 - g->rows : 0);
   g->first = *first * cols;
}

static unsigned core_grid_category_icon(const char *name)
{
   static const struct { const char *name; unsigned id; } icons[] = {
      { "Emulator", MENU_PLATFORM_F_CART },
      { "Game", MENU_PLATFORM_F_PAD },
      { "Game engine", MENU_PLATFORM_F_ENGINE },
      { "Computer", MENU_PLATFORM_F_KEYS },
      { "Media player", MENU_PLATFORM_VIDEO },
      { "Images", MENU_PLATFORM_IMAGE },
      { "Music player", MENU_PLATFORM_AUDIO },
      { "Music", MENU_PLATFORM_F_AUDIO },
      { "Karaoke player", MENU_PLATFORM_F_BARS },
      { "Streaming", MENU_PLATFORM_F_NET },
      { "Streaming client", MENU_PLATFORM_F_NET },
      { "Tech demo", MENU_PLATFORM_F_GPU },
      { "Test", MENU_PLATFORM_F_TARGET },
      { "Utility", MENU_PLATFORM_F_CPU },
      { "Virtual machine", MENU_PLATFORM_F_ROM },
      { "Launcher", MENU_PLATFORM_F_SHIP }
   };
   size_t i;
   for (i = 0; i < ARRAY_SIZE(icons); i++)
      if (string_is_equal_noncase(name, icons[i].name))
         return icons[i].id;
   if (string_is_equal(name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DOWNLOAD_CORE)))
      return MENU_PLATFORM_F_NET;
   if (string_is_equal(name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SIDELOAD_CORE_LIST)))
      return MENU_PLATFORM_F_ROM;
   if (string_is_equal(name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_START_VIDEO_PROCESSOR)))
      return MENU_PLATFORM_F_GPU;
   return MENU_PLATFORM_F_MULTI;
}

/* Scroll the viewport independently of focus. Keep the same screen slot
 * selected until hit testing below resolves the item under the mouse. */
static size_t core_grid_scroll_to(struct core_grid_layout *g, size_t count,
      size_t index, bool list, size_t first)
{
   size_t slot = index >= g->first ? index - g->first : 0;
   g->first = first;
   if (list)
      core_grid.first[2] = g->first;
   else
      core_grid.first[core_grid_category() ? 1 : 0] = g->first / g->columns;
   return MIN(g->first + slot, count - 1);
}

/* The logical first row is the wheel destination. Keep the fractional
 * displacement separate so another notch can retarget a moving grid. */
static float core_grid_position(const struct core_grid_layout *g, bool list)
{
   float row = (float)((g->first - (list ? 1 : 0)) / g->columns);
   return MAX(0.0f, MIN(row + core_grid.scroll_offset, (float)g->limit));
}

static int core_grid_grip_y(const struct core_grid_layout *g, bool list)
{
   return g->top + (int)roundf(core_grid_position(g, list) * g->travel / g->limit);
}

static bool core_grid_can_clip(void)
{
   gfx_display_t *disp = disp_get_ptr();
   return disp->dispctx && disp->dispctx->scissor_begin && disp->dispctx->scissor_end;
}

/* Use the same pixel offset for the hover highlight and a mid-scroll
 * click. The logical selection tracks the destination for navigation. */
static size_t core_grid_hit(const struct core_grid_layout *g, bool list,
      int x, int y, bool visible)
{
   int dy = y - g->top;
   size_t first = g->first;
   if (x < g->left + (g->portrait ? 0 : g->sidebar) || x >= g->width - 3 * g->rail
         || x >= (list ? g->width - g->left : g->left + g->columns * g->pitch)
         || dy < 0 || dy >= g->rows * g->pitch)
      return SIZE_MAX;
   if (visible && g->rail && core_grid.scroll_offset != 0)
   {
      dy += (int)roundf(core_grid_position(g, list) * g->pitch);
      first = list ? 1 : 0;
   }
   return first + dy / g->pitch * g->columns + (list ? 0 : (x - g->left) / g->pitch);
}

static void core_grid_scroll_tick(const struct core_grid_layout *g, bool pressed)
{
   retro_time_t now = menu_driver_get_current_time();
   if (!g->rail || now < core_grid.scroll_time)
   {
      core_grid.scroll_offset = 0;
      core_grid.scrolling = false;
   }
   else if (!pressed && !core_grid.pressed && core_grid.scroll_offset != 0)
   {
      core_grid.scroll_offset *= expf(-(now - core_grid.scroll_time) / 55000.0f);
      if (fabsf(core_grid.scroll_offset) * g->pitch < 0.5f)
         core_grid.scroll_offset = 0;
   }
   core_grid.scroll_time = now;
}

/* Use the entire tap target for feedback, including the space around
 * the glyph. The centre strip belongs to the slider. */
static int core_grid_zoom_button(const struct core_grid_layout *g, int x, int y)
{
   if (y < g->bar || y >= 2 * g->bar
         || x <= g->width / 4 || x >= 3 * g->width / 4)
      return 0;
   if (x < g->width * 2 / 5)
      return -1;
   return x > g->width * 3 / 5 ? 1 : 0;
}

static int core_grid_zoom_hover(const struct core_grid_layout *g)
{
   if (core_grid.sliding || core_grid.dragged || (!core_grid.pressed
         && menu_driver_state.input_state.pointer.type != MENU_POINTER_MOUSE))
      return 0;
   return core_grid_zoom_button(g, VIDEO_POS_X(core_grid.pointer),
         VIDEO_POS_Y(core_grid.pointer));
}

static const struct core_group *core_active_group(bool list, size_t count)
{
   if (list && core_sidebar.active && !core_grid_category())
   {
      const struct core_group *group = &core_sidebar.groups[core_sidebar.active - 1];
      if (group->count && group->indices[group->count - 1] < count)
         return group;
   }
   return NULL;
}

static void core_sidebar_select(struct menu_state *st)
{
   const menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   core_sidebar.active = core_sidebar.focus;
   core_sidebar.focused = false;
   core_grid.first[2] = 1;
   core_grid.scroll_offset = 0;
   st->selection_ptr = rows->size > 1
         ? core_native_index(core_active_group(true, rows->size), 1) : 0;
}

static enum menu_action core_grid_input(struct menu_state *st,
      enum menu_action action, unsigned dims)
{
   const menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   menu_input_pointer_hw_state_t *hw = &st->input_pointer_hw_state;
   bool enabled = st->input_state.pointer.type != MENU_POINTER_DISABLED;
   bool pressed = enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT);
   bool grid = core_grid_rows() != NULL;
   bool list = grid && rows->list[0].type == FILE_TYPE_CORE_BACK;
   bool scroll = action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN;
   bool toggle = false;
   size_t index, cols;
   struct core_grid_layout g;
   if (!grid || list || core_grid_category())
      core_grid.all_focused = false;
   if (!grid && (!rows || !rows->size || rows->list[0].type != FILE_TYPE_CORE_VIEW))
      return action;
   /* Both shoulder pairs generate scroll actions. L2/R2 select the
    * other view even when the page and letter shortcuts are swapped. */
   if (scroll && (!grid || !core_grid_category()))
   {
      bool swap = config_get_ptr()->bools.input_menu_swap_scroll_buttons;
      toggle = st->scroll.mode == (swap ? MENU_SCROLL_PAGE : MENU_SCROLL_START_LETTER);
      if (toggle)
      {
         if (core_grid.switch_held)
            return MENU_ACTION_NOOP;
         core_grid.switch_held = true;
      }
   }
   if (grid)
   {
      /* Android can clear the contact slot on lift. Hit-test a touch
       * release at the last down sample, before updating pointer. */
      uint32_t pos = core_grid.pressed && !pressed
            && st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
            ? core_grid.pointer : hw->pos;
      int x = VIDEO_POS_X(pos);
      int y = VIDEO_POS_Y(pos);
      const struct core_group *group = core_active_group(list, rows->size);
      size_t count = group ? group->count + 1 : rows->size;
      bool hover = st->input_state.pointer.type == MENU_POINTER_MOUSE
            && hw->pos != core_grid.pointer && action == MENU_ACTION_NOOP;
      bool wheel_up = enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_UP);
      bool wheel_down = enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_DOWN);
      /* The generic input path can derive OK from the previous pointer
       * poll. Only a completed grid tap may activate a pointer selection. */
      if ((core_grid.pressed || (pressed && list && !core_grid_category())) && action == MENU_ACTION_OK)
         action = MENU_ACTION_NOOP;
      index = core_visible_index(group, MIN(st->selection_ptr, rows->size - 1));
#ifdef HAVE_HOME_PLACEMENT
      if (core_grid_has_layout())
         core_grid.zoom_target = core_grid_level(list);
#endif
      core_grid_update_zoom();
      core_grid_layout_init(&g, dims, index, rows, count);
      core_grid_scroll_tick(&g, pressed);
      cols = g.columns;
      core_grid.pointer = hw->pos;
      if (pressed && !core_grid.pressed)
      {
         int offset = x - core_grid_thumb(g.width);
         bool on_thumb = abs(offset) <= MIN(g.bar / 6, g.width / 40);
         core_grid.press_device = st->input_state.pointer.type;
         core_grid.press_x = x;
         core_grid.press_y = y;
         core_grid.dragged = false;
         core_grid.scrolling = g.rail && !(g.portrait && core_sidebar.focused)
               && x >= g.width - 3 * g.rail
               && x < g.width && y >= g.top && y < g.top + g.rows * g.pitch;
         if (core_grid.scrolling)
         {
            int grab = y - core_grid_grip_y(&g, list);
            core_grid.grip_offset = grab >= 0 && grab < g.grip ? grab : g.grip / 2;
         }
         core_grid.sliding = y >= g.bar && y < 2 * g.bar
               && (on_thumb || (x >= g.width * 2 / 5 && x <= g.width * 3 / 5))
               && rows->list[0].type != FILE_TYPE_CORE_EMPTY;
         core_grid.thumb_offset = on_thumb ? offset : 0;
#ifdef HAVE_HOME_PLACEMENT
         core_grid.slider_contact = core_grid.sliding && core_grid_has_layout()
               && core_grid.press_device == MENU_POINTER_TOUCHSCREEN
               && !config_get_ptr()->bools.kiosk_mode_enable ? menu_driver_get_current_time() : 0;
#endif
      }
      /* The grid bypasses menu_input_post_iterate(). Discard interrupted
       * contacts through lift and release the generic inhibit here. */
      if (st->input_state.select_inhibit || !enabled
            || (core_grid.pressed && core_grid.press_device != st->input_state.pointer.type)
            || action == MENU_ACTION_CANCEL || (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL))
      {
         core_grid.dragged = true;
         core_grid.sliding = core_grid.scrolling = false;
         if (!(hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT))
            st->input_state.select_inhibit = false;
      }
#ifdef HAVE_HOME_PLACEMENT
      if (rows->list[0].type != FILE_TYPE_CORE_EMPTY && core_grid_has_layout()
            && !config_get_ptr()->bools.kiosk_mode_enable)
      {
         bool right = enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL)
               && !menu_pointer_cancel_held && !st->input_state.cancel_inhibit
               && y >= g.bar && y < 2 * g.bar && x >= g.width * 2 / 5 && x <= g.width * 3 / 5;
         bool hold = false;
         if (core_grid.sliding && core_grid.slider_contact)
         {
            if (abs(x - core_grid.press_x) > MAX(3, g.bar / 8) ||
                abs(y - core_grid.press_y) > MAX(3, g.bar / 8))
               core_grid.slider_contact = 0;
            else if (pressed)
            {
               if (menu_driver_get_current_time() - core_grid.slider_contact < MENU_INPUT_PRESS_TIME_LONG)
               {
                  core_grid.pressed = true;
                  return MENU_ACTION_NOOP;
               }
               hold = true;
            }
            else
               core_grid_slide(list, g.width, x);
         }
         if (right || hold || action == MENU_ACTION_SCROLL_HOME)
         {
            core_grid.pressed = core_grid.sliding = core_grid.scrolling = false;
            menu_pointer_cancel_held = right;
            menu_grid_placement_open(core_grid_screen(), list ? 2 : 0);
            grid_right_held = right;
            grid_slider_open_shape(pressed);
            return MENU_ACTION_NOOP;
         }
      }
#endif
      /* A sidebar drag owns the contact through release. */
      if (g.split && !core_grid.sliding && !core_grid.scrolling)
      {
         bool open = !g.portrait || core_sidebar.focused;
         bool inside = open && x < g.sidebar && y >= g.top && y < g.top + g.step * g.slots;
         bool capture = open && (pressed || core_grid.pressed)
               && core_grid.press_x < g.sidebar && core_grid.press_y >= g.top
               && core_grid.press_y < g.top + g.step * g.slots;
         bool release = !pressed && core_grid.pressed && !core_grid.dragged;
         size_t hit = inside ? core_sidebar.top + (y - g.top) / g.step : SIZE_MAX;
         if (release && g.portrait && y < g.bar && core_grid.press_y < g.bar
               && core_grid.press_x >= g.width / 8 && core_grid.press_x < g.width / 2
               && x >= g.width / 8 && x < g.width / 2)
         {
            core_sidebar.focused = !core_sidebar.focused;
            core_sidebar.focus = core_sidebar.active;
            core_grid.pressed = false;
            return MENU_ACTION_NOOP;
         }
         if ((inside && (wheel_up || wheel_down)) || capture)
         {
            int delta = wheel_down ? 1 : wheel_up ? -1 : 0;
            if (capture && abs(y - core_grid.press_y) >= g.step)
            {
               delta = (core_grid.press_y - y) / g.step;
               core_grid.press_y -= delta * g.step;
            }
            if (delta)
            {
               int limit = MAX(0, (int)core_sidebar.count + 1 - g.slots);
               core_sidebar.top = MAX(0, MIN(limit, (int)core_sidebar.top + delta));
               core_sidebar.focus = MAX(core_sidebar.top,
                     MIN(core_sidebar.focus, core_sidebar.top + g.slots - 1));
               core_grid.dragged = true;
            }
            else if (release && hit <= core_sidebar.count
                  && abs(y - core_grid.press_y) < g.step / 2)
            {
               core_sidebar.focus = hit;
               core_sidebar_select(st);
            }
            core_grid.pressed = pressed;
            if (!pressed)
               core_grid.dragged = false;
            return MENU_ACTION_NOOP;
         }
         if (hover && hit <= core_sidebar.count)
         {
            core_sidebar.focus = hit;
            core_sidebar.focused = true;
         }
         if (!g.portrait && (hover || pressed) && x >= g.sidebar && y >= g.top)
            core_sidebar.focused = false;
         if (!core_sidebar.focused && action == MENU_ACTION_LEFT)
         {
            core_sidebar.focused = true;
            core_sidebar.focus = core_sidebar.active;
            return MENU_ACTION_NOOP;
         }
         if (core_sidebar.focused && (action == MENU_ACTION_OK
               || action == MENU_ACTION_RIGHT || action == MENU_ACTION_LEFT
               || action == MENU_ACTION_CANCEL || action == MENU_ACTION_UP
               || action == MENU_ACTION_DOWN || scroll))
         {
            if (action == MENU_ACTION_OK)
               core_sidebar_select(st);
            else if (action == MENU_ACTION_RIGHT || action == MENU_ACTION_CANCEL)
               core_sidebar.focused = false;
            else if (action == MENU_ACTION_UP || action == MENU_ACTION_SCROLL_UP)
            {
               size_t step = scroll ? g.slots : 1;
               core_sidebar.focus = core_sidebar.focus > step ? core_sidebar.focus - step : 0;
            }
            else if (action == MENU_ACTION_DOWN || action == MENU_ACTION_SCROLL_DOWN)
               core_sidebar.focus = MIN(core_sidebar.count, core_sidebar.focus + (scroll ? g.slots : 1));

            return MENU_ACTION_NOOP;
         }
      }
      /* Keep the scroll or zoom track captured through release. */
      if (core_grid.scrolling)
      {
         if (pressed)
         {
            int dy = y - g.top - core_grid.grip_offset;
            float row = (float)MAX(0, MIN(dy, g.travel)) * g.limit / g.travel;
            int target = (int)roundf(row);
            index = core_grid_scroll_to(&g, count, index, list,
                  (list ? 1 : 0) + target * cols);
            core_grid.scroll_offset = core_grid_can_clip() ? row - target : 0;
         }
         core_grid.dragged = true;
         core_grid.scrolling = pressed;
         action = MENU_ACTION_NOOP;
         toggle = scroll = false;
      }
      else if (core_grid.sliding)
      {
         core_grid.scroll_offset = 0;
         if (pressed)
            core_grid_slide(list, g.width, x);
         core_grid.dragged = true;
         core_grid.sliding = pressed;
         action = MENU_ACTION_NOOP;
         toggle = false;
      }
      else if (wheel_up || wheel_down)
      {
         /* A notch during a click, including on release or at a scroll
          * limit, must never activate the item that moves under it. */
         if (pressed || core_grid.pressed)
            core_grid.dragged = true;
         if (wheel_up != wheel_down && action == MENU_ACTION_NOOP)
         {
            if (wheel_down ? g.first + cols * g.rows < count
                           : g.first > (list ? 1u : 0u))
            {
               size_t first = wheel_down ? g.first + cols : g.first - cols;
               if (g.rail && core_grid_can_clip())
                  core_grid.scroll_offset += wheel_down ? -1.0f : 1.0f;
               index = core_grid_scroll_to(&g, count, index, list, first);
            }
            hover = true;
         }
      }
      else if (pressed && abs(y - core_grid.press_y) >= g.pitch / 2 + 1)
      {
         if (g.split && core_grid.press_y >= g.top)
         {
            int delta = (core_grid.press_y - y) / g.pitch;
            int first = MAX(1, MIN((int)count - g.rows, (int)g.first + delta));
            index = core_grid_scroll_to(&g, count, index, list, first);
            core_grid.press_y -= delta * g.pitch;
         }
         else
         {
            action = y < core_grid.press_y ? MENU_ACTION_DOWN : MENU_ACTION_UP;
            core_grid.press_y = y;
         }
         core_grid.dragged = true;
      }
      if (scroll && !toggle)
      {
         size_t page = cols * g.rows;
         if (action == MENU_ACTION_SCROLL_UP)
            index = index > page ? index - page : 0;
         else
            index = MIN(index + page, count - 1);
         action = MENU_ACTION_NOOP;
      }
      if (!pressed && (hover || core_grid.pressed) && !core_grid.dragged)
      {
         bool tap = core_grid.pressed && abs(x - core_grid.press_x) < g.bar
               && abs(y - core_grid.press_y) < g.bar;
         int zoom_button = core_grid_zoom_button(&g, x, y);
         /* A short movement can still cross into another tile or row.
          * Never transfer a touch to the neighbouring target. */
         if (tap && st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
               && core_grid_hit(&g, list, x, y, true) != core_grid_hit(&g, list,
                     core_grid.press_x, core_grid.press_y, true))
            tap = false;
         if (tap && y < g.bar)
         {
            if (x < g.width / 8)
               action = MENU_ACTION_CANCEL;
            else if (x > g.width - g.bar)
               action = MENU_ACTION_SEARCH;
            else if (x >= g.width / 2)
               toggle = true;
         }
#ifdef HAVE_HOME_PLACEMENT
         else if (tap && y >= g.bar && y < 2 * g.bar && x >= g.width -
                  (string_is_equal(menu_driver_ident(), "xmb") ? MIN(4 * g.bar, g.width / 4) : 2 * g.bar)
               && core_grid_has_layout()
               && !config_get_ptr()->bools.kiosk_mode_enable)
            action = MENU_ACTION_INFO;
#endif
         else if (tap && zoom_button)
         {
            if (zoom_button < 0)
               core_grid_set_zoom(list, MIN(2.0f, core_grid.zoom_target + 0.15f));
            else
               core_grid_set_zoom(list, MAX(-1.0f, core_grid.zoom_target - 0.15f));
         }
         else
         {
            size_t hit = core_grid_hit(&g, list, x, y, tap);
            if ((tap || hover) && hit < count)
            {
               index = hit;
               if (tap)
                  action = MENU_ACTION_OK;
            }
         }
      }
      core_grid.pressed = pressed;
      if (!pressed)
         core_grid.dragged = false;
      if (enabled && (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL))
      {
         if (!menu_pointer_cancel_held && !st->input_state.cancel_inhibit)
            action = MENU_ACTION_CANCEL;
         menu_pointer_cancel_held = true;
      }
      else
      {
         menu_pointer_cancel_held = false;
         st->input_state.cancel_inhibit = false;
      }
      if (rows->list[0].type == FILE_TYPE_CORE_EMPTY
            && action != MENU_ACTION_CANCEL && action != MENU_ACTION_SEARCH)
         return MENU_ACTION_NOOP;
      /* RGUI keyboards may have neither trigger bound. Up from the
       * first row focuses All Cores. Leave the tile selection in place
       * while navigating the header. */
      if (pressed || hover || toggle || scroll)
         core_grid.all_focused = false;
      if (core_grid.all_focused)
      {
         if (action == MENU_ACTION_UP || action == MENU_ACTION_RIGHT ||
               action == MENU_ACTION_NOOP)
            return MENU_ACTION_NOOP;
         core_grid.all_focused = false;
         if (action == MENU_ACTION_OK)
         {
            toggle = true;
            action = MENU_ACTION_NOOP;
         }
         else if (action == MENU_ACTION_DOWN || action == MENU_ACTION_LEFT ||
               action == MENU_ACTION_CANCEL)
            return MENU_ACTION_NOOP;
      }
#ifdef HAVE_HOME_PLACEMENT
      if (action == MENU_ACTION_INFO && core_grid_has_layout()
            && !config_get_ptr()->bools.kiosk_mode_enable)
      {
         menu_grid_placement_open(core_grid_screen(), list ? 2 : 0);
         return MENU_ACTION_NOOP;
      }
#endif
      if (action != MENU_ACTION_NOOP || toggle)
         core_grid.scroll_offset = 0;
      if (g.portrait && core_sidebar.focused && action == MENU_ACTION_CANCEL)
      {
         core_sidebar.focused = false;
         return MENU_ACTION_NOOP;
      }
      switch (action)
      {
         case MENU_ACTION_LEFT:
            if (index)
               index--;
            break;
         case MENU_ACTION_RIGHT:
            if (!g.split && index + 1 < count)
               index++;
            break;
         case MENU_ACTION_UP:
            if (index >= cols && (!g.split || index > 1))
               index -= cols;
            else if (!list && !core_grid_category() && string_is_equal(menu_driver_ident(), "rgui"))
               core_grid.all_focused = true;
            break;
         case MENU_ACTION_DOWN:
            index = MIN(index + cols, count - 1);
            break;
         /* Right stick left/down shrinks the tiles, right/up enlarges them.
          * Consume both actions here so they never cycle playlist artwork. */
         case MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY:
            core_grid_set_zoom(list, MIN(2.0f, core_grid.zoom_target + 0.15f));
            break;
         case MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY:
            core_grid_set_zoom(list, MAX(-1.0f, core_grid.zoom_target - 0.15f));
            break;
         case MENU_ACTION_START:
            core_grid_set_zoom(list, core_grid.zoom_target <= -1.0f
                  ? 2.0f : MAX(-1.0f, core_grid.zoom_target - 1.0f));
            break;
         default:
            st->selection_ptr = core_native_index(group, index);
            if (!toggle)
            {
               core_grid.closing = action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL;
               return action;
            }
            break;
      }
      st->selection_ptr = core_native_index(group, index);
      action = MENU_ACTION_NOOP;
   }
   if (toggle && (!grid || !core_grid_category()))
   {
      settings_t *settings = config_get_ptr();
      if (core_grid_is_load())
      {
         configuration_set_bool(settings, settings->bools.load_core_categories, !grid);
      }
      else
      {
         configuration_set_bool(settings, settings->bools.core_updater_categories, !grid);
      }
      st->selection_ptr = 0;
      st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      core_grid.closing = true;
      return MENU_ACTION_NOOP;
   }
   return action;
}

/* Generate one missing icon per frame. Software drivers retain only
 * a 32 x 32 mask. GPU surfaces live until menu context destruction. */
static void core_grid_icon_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      struct core_grid_icon *icon, unsigned platform, int x, int y, int side,
      uint32_t ink, bool software, bool *generated)
{
   unsigned i, j;
   if (icon->platform != platform)
   {
      struct texture_image image = {0};
      if (*generated)
         return;
      image.width = image.height = MENU_ART_SIZE;
      image.pixels = (uint32_t*)malloc(MENU_ART_SIZE * MENU_ART_SIZE * sizeof(uint32_t));
      if (!image.pixels)
         return;
      *generated = true;
      menu_system_icon_render(image.pixels, platform, MENU_ART_MONO);
      if (software)
      {
         for (j = 0; j < 32; j++)
         {
            icon->mask[j] = 0;
            for (i = 0; i < 32; i++)
               if (image.pixels[((j * 2 + 1) * MENU_ART_SIZE / 64) * MENU_ART_SIZE
                        + (i * 2 + 1) * MENU_ART_SIZE / 64] >> 31)
                  icon->mask[j] |= 1u << i;
         }
      }
      else
      {
         gfx_surface_free(icon->surface);
         icon->surface = NULL;
         image.supports_rgba = gfx_surface_wants_rgba();
         if (gfx_surface_still(&icon->surface, gfx_display_texture_filter()))
            menu_icon_submit(icon->surface, &image, ARRAY_SIZE(core_grid.icons));
      }
      free(image.pixels);
      icon->platform = platform;
   }
   if (software)
   {
      for (j = 0; j < 32; j++)
         for (i = 0; i < 32; i++)
            if (icon->mask[j] & (1u << i))
            {
               unsigned start = i;
               while (i + 1 < 32 && (icon->mask[j] & (1u << (i + 1))))
                  i++;
               rect(ctx, dims, x + start * side / 32, y + j * side / 32,
                     (i + 1) * side / 32 - start * side / 32,
                     (j + 1) * side / 32 - j * side / 32, ink);
            }
   }
   else if (GFX_SURFACE_HANDLE(icon->surface))
   {
      struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
      float color[16];
      menu_grid_rgba(color, ink);
      gfx_display_draw_quad(gpu->disp, gpu->userdata, dims, x, y,
            VIDEO_SCALE_PACK(side, side), dims, color, &icon->surface->handle);
   }
}

enum core_grid_label_kind
{
   CORE_GRID_CENTER,
   CORE_GRID_TITLE,
   CORE_GRID_NAME,
   CORE_GRID_DETAIL
};

static void core_grid_fit_label(void *ctx, unsigned dims,
      menu_grid_label_t label, int x, int y, int width, int height,
      const char *str, uint32_t color, bool software, enum core_grid_label_kind kind)
{
   if (software)
   {
      char text[256];
      utf8cpy(text, sizeof(text), str, width / 8);
      label(ctx, dims, x, y, height, text, color);
   }
   else
   {
      font_data_t *font = ((struct grid_gpu_ctx*)ctx)->font;
      bool centered = kind == CORE_GRID_CENTER || kind == CORE_GRID_TITLE;
      char clipped[MENU_LABEL_MAX_LENGTH];
      float scale;
      size_t len;
      int measured;
      if (!font || font->metrics.height <= 0)
         return;
      scale = MIN(VIDEO_SCALE_H(dims) > VIDEO_SCALE_W(dims)
            && string_is_equal(menu_driver_ident(), "ozone") ? 2.6f : 1.0f,
            height * 0.88f / font->metrics.height);
      len = strlen(str);
      measured = font_driver_get_message_width(font, str, len, scale);
#ifdef HAVE_MATERIALUI
      if (kind == CORE_GRID_TITLE && measured > width)
      {
         gfx_animation_ctx_ticker_smooth_t ticker = {0};
         unsigned offset = 0;
         ticker.idx = anim_get_ptr()->ticker_pixel_idx;
         ticker.font = font;
         ticker.font_scale = scale;
         ticker.field_width = width;
         ticker.type_enum = (enum gfx_animation_ticker_type)config_get_ptr()->uints.menu_ticker_type;
         ticker.selected = true;
         ticker.spacer = TICKER_SPACER_DEFAULT;
         ticker.x_offset = &offset;
         ticker.src_str = str;
         ticker.dst_str = clipped;
         ticker.dst_str_len = sizeof(clipped);
         gfx_animation_ticker_smooth_view(&ticker, &str);
         gfx_display_draw_text_len(font, str, strlen(str), x - width / 2 + (int)offset,
               y + (font->metrics.ascender - font->metrics.descender) * scale * 0.5f,
               dims, (color << 8) | 255, TEXT_ALIGN_LEFT, scale, false, 0, false);
         return;
      }
#endif
      /* Only core list rows are left aligned. Keep their type legible
       * and retain the trailing core identifier on multi-system names. */
      if (measured > width && !centered && (string_is_equal(menu_driver_ident(), "glui")
               || string_is_equal(menu_driver_ident(), "ozone")))
      {
         const char *suffix = kind == CORE_GRID_NAME && len && str[len - 1] == ')' ? strrchr(str, '(') : NULL;
         size_t tail = 0;
         int space = width - font_driver_get_message_width(font, "...", 3, scale);
         if (suffix && suffix > str && suffix[-1] == ' ')
         {
            size_t bytes = len - (size_t)(suffix - str) + 1;
            int pixels = font_driver_get_message_width(font, suffix - 1, bytes, scale);
            if (pixels < space && bytes < sizeof(clipped) - 4)
            {
               tail = bytes;
               space -= pixels;
            }
         }
         len = menu_tile_fit(font, str, MIN(len - tail, sizeof(clipped) - tail - 4),
               MAX(0, space), scale);
         /* On narrow screens prefer the core name to a fragment of
          * the vendor name. The footer still has the full title. */
         if (tail > 3 && space < width / 2)
         {
            len = tail - 3;
            memcpy(clipped, suffix + 1, len);
         }
         else
         {
            while (len && str[len - 1] == ' ')
               len--;
            memcpy(clipped, str, len);
            memcpy(clipped + len, "...", 3);
            if (tail)
               memcpy(clipped + len + 3, suffix - 1, tail);
            len += 3 + tail;
         }
         clipped[len] = '\0';
         str = clipped;
         measured = font_driver_get_message_width(font, str, len, scale);
      }
      if (measured > width)
         scale *= (float)width / measured;
      gfx_display_draw_text_len(font, str, len, centered ? x : x - width / 2,
            y + (font->metrics.ascender - font->metrics.descender) * scale * 0.5f,
            dims, (color << 8) | 255, centered ? TEXT_ALIGN_CENTER : TEXT_ALIGN_LEFT,
            scale, false, 0, false);
   }
}

/* Measure first so only long captions take space from the icon. */
static int core_grid_wrap_label(const char *name, int side, size_t columns, char lines[3][96])
{
   int count = 0;
   int limit = side >= 60 ? 3 : 2;
   while (count + 1 < limit && utf8len(name) > columns)
   {
      const char *split = utf8skip(name, columns);
      const char *word = split;
      while (word > name && *word != ' ')
         word--;
      if (word > name && utf8len(word + 1) <= columns * (limit - count - 1))
         split = word;
      strlcpy(lines[count++], name, MIN(sizeof(lines[0]), (size_t)(split - name) + 1));
      name = split + (*split == ' ');
   }
   utf8cpy(lines[count++], sizeof(lines[0]), name, columns);
   return count;
}

static int core_grid_luma(uint32_t color)
{
   return (77 * ((color >> 16) & 255) + 150 * ((color >> 8) & 255)
         + 29 * (color & 255)) >> 8;
}

static void core_grid_round(void *ctx, unsigned dims,
      const menu_grid_palette_t *p, int x, int y, int w, int h,
      int radius, uint32_t color)
{
   struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
   float rgba[16];
   menu_grid_rgba(rgba, color);
   p->rounded(p->data, gpu->disp, gpu->userdata, dims, x, y, w, h,
         MIN(radius, MIN(w, h) * 16 / 34), rgba);
}

/* Use the same row callbacks as All Cores for installation state,
 * system name and licence. Never probe the filesystem while drawing. */
static void core_grid_list_row(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, size_t index,
      const char *name, int x, int y, int width, int side, uint32_t color,
      uint32_t ink, bool software, uintptr_t check, const menu_grid_palette_t *material)
{
   struct menu_row_view entry;
   char value[NAME_MAX_LENGTH];
   char details[MENU_LABEL_MAX_LENGTH];
   char text[MENU_LABEL_MAX_LENGTH];
   char *line = NULL;
   uint32_t hint = color;
   int h = MAX(12, material ? side * 2 / 5 : side / 3);
   int detail_height = MAX(12, material ? side * 3 / 10 : side / 4);
   int center = y + side / 2;
   int available = MAX(1, width - 2 * side);

   MENU_ENTRY_INITIALIZE(entry);
   entry.value_buffer = value;
   entry.flags |= MENU_ENTRY_FLAG_VALUE_ENABLED;
   if (config_get_ptr()->bools.menu_show_sublabels)
      entry.sublabel_buffer = details;
   menu_entry_get(&entry, 0, index, NULL, true);
   if (*entry.sublabel)
   {
      strlcpy(text, entry.sublabel, sizeof(text));
      line = strchr(text, '\n');
      if (line)
         *line++ = '\0';
      if (material)
      {
         font_data_t *font = ((struct grid_gpu_ctx*)ctx)->font;
         if (abs(core_grid_luma(material->hint) - core_grid_luma(material->background)) >= 100)
            hint = material->hint;
         /* Keep the two fields together only when neither needs shrinking. */
         if (line && font && font->metrics.height > 0)
         {
            char joined[sizeof(text)];
            float scale = MIN(1.0f, detail_height * 0.88f / font->metrics.height);
            int len = snprintf(joined, sizeof(joined), "%s    %s", text, line);
            if (len > 0 && (size_t)len < sizeof(joined)
                  && font_driver_get_message_width(font, joined, len, scale) <= available)
            {
               memcpy(text, joined, len + 1);
               line = NULL;
            }
         }
      }
   }
   core_grid_fit_label(ctx, dims, label, x, !*entry.sublabel ? center
         : y + (material && !line ? side / 3 : side / 5),
         available, h, name, color, software, CORE_GRID_NAME);
   if (*entry.sublabel)
   {
      core_grid_fit_label(ctx, dims, label, x, material && !line ? y + side * 2 / 3 : center,
            available, detail_height, text, hint, software, CORE_GRID_DETAIL);
      if (line)
         core_grid_fit_label(ctx, dims, label, x, y + side * 4 / 5,
               available, detail_height, line, hint, software, CORE_GRID_DETAIL);
   }
   if (*entry.value)
   {
      int right = x + (width - side) / 2;
      if (string_is_equal(entry.value, "[#]"))
      {
         int i, step = MAX(1, side / 24);
         if (check)
         {
            struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
            int size = side / 2;
            float rgba[16];
            if (material)
               core_grid_round(ctx, dims, material, right - size / 2,
                     center - size / 2, size, size, size / 2, ink);
            menu_grid_rgba(rgba, material ? material->background | 0xff000000u : ink);
            gfx_display_draw_quad(gpu->disp, gpu->userdata, dims,
                  right - size / 2, center - size / 2,
                  VIDEO_SCALE_PACK(size, size), dims, rgba, &check);
            return;
         }
         /* Trace each diagonal at output resolution on software menus
          * and when the driver has no checkmark texture. */
         for (i = -3 * step; i <= 6 * step; i++)
            rect(ctx, dims, right + i - step,
                  center + step - abs(i), 1, 2 * step, ink);
      }
      else
         label(ctx, dims, right, center, detail_height, entry.value, ink);
   }
}

static void core_grid_material_header(void *ctx, unsigned dims,
      const menu_grid_palette_t *p, const struct core_grid_layout *g,
      menu_grid_label_t label, uint32_t tile, uint32_t text, uint32_t ink,
      bool back, bool tabs, bool empty)
{
   struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
   int w = g->width;
   int bar = g->bar;
   int button = MIN(w / 8, bar);
   int size = button;
   int y = bar + bar / 2;
   int thumb = MAX(4, MIN(bar / 3, w / 20));
   int track = MAX(2, thumb / 4);
   int start = w * 2 / 5;
   int end = w * 3 / 5;
   int pos = core_grid_thumb(w);
   int i;

   for (i = 0; i < 2; i++)
   {
      int x = i ? w - button / 2 : w / 16;
      uintptr_t icon = i ? p->search : p->back;
      uint32_t color = !i && back ? p->background | 0xff000000u : text;
      if (!i && back)
         core_grid_round(ctx, dims, p, x - button / 2, (bar - button) / 2,
               button, button, button / 2, ink);
      if (icon)
      {
         float rgba[16];
         menu_grid_rgba(rgba, color);
         gfx_display_draw_quad(gpu->disp, gpu->userdata, dims,
               x - size / 2, (bar - size) / 2,
               VIDEO_SCALE_PACK(size, size), dims, rgba, &icon);
      }
      else
         core_grid_fit_label(ctx, dims, label, x, bar / 2, button, button,
               i ? "/" : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK),
               color, false, CORE_GRID_CENTER);
   }
   if (empty)
      return;
   if (tabs)
      p->core_tabs(p->data, gpu->userdata, dims, 0, 0, w, bar, false);
   core_grid_round(ctx, dims, p, start, y - track / 2, end - start,
         track, track, tile);
   if (pos > start)
      core_grid_round(ctx, dims, p, start, y - track / 2, pos - start,
            track, track, ink);
   core_grid_round(ctx, dims, p, pos - thumb / 2, y - thumb / 2,
         thumb, thumb, thumb / 2, ink);
   for (i = 0; i < 2; i++)
   {
      int x = (i + 1) * w / 3;
      bool hot = core_grid_zoom_hover(g) == (i ? 1 : -1);
      int diameter = hot && !core_grid.pressed ? button * 9 / 10 : button * 4 / 5;
      int arm = diameter / 4;
      int stroke = MAX(1, diameter / 12);
      uint32_t color = core_grid.zoom_target == (i ? -1 : 2) ? text : ink;
      if (hot)
         color = core_grid_luma(ink) < 128 ? 0xffffffffu : 0xff000000u;
      core_grid_round(ctx, dims, p, x - diameter / 2, y - diameter / 2,
            diameter, diameter, diameter / 2, hot ? ink : tile);
      core_grid_round(ctx, dims, p, x - arm, y - stroke / 2,
            2 * arm, stroke, stroke, color);
      if (i)
         core_grid_round(ctx, dims, p, x - stroke / 2, y - arm,
               stroke, 2 * arm, stroke, color);
   }
}

#ifdef HAVE_HOME_PLACEMENT
/* The XMB font has room for larger labels in the two toolbar rows.
 * Fit translated captions inside their hit areas, including Reset. */
static void core_grid_xmb_edit_label(void *ctx, unsigned dims, int x, int y,
      int height, const char *text, uint32_t color)
{
   int w = VIDEO_SCALE_W(dims);
   int bar = MAX(12, VIDEO_SCALE_H(dims) / 16);
   int width = y < bar ? w * 7 / 32 : y < 2 * bar && x >= w * 3 / 4 ? w / 9 : w / 3;
   core_grid_fit_label(ctx, dims, NULL, x, y, MAX(1, width), MAX(height, bar * 4 / 5),
         text, color, false, CORE_GRID_CENTER);
}
#endif

static bool core_grid_draw(void *ctx, unsigned dims, enum menu_grid_style style,
      menu_grid_rect_t rect, menu_grid_label_t label, const menu_grid_palette_t *palette)
{
   const menu_rows_t *rows = core_grid_rows();
   const char *category = rows ? core_grid_category() : NULL;
   uint32_t background, text_color, ink, tile;
   uint32_t surface = 0xff000000u;
   int luma;
   unsigned shift;
   struct core_grid_layout g;
   const struct core_group *group;
   size_t selection, i, count;
   int bar, gap, side;
   bool generated = false;
   struct grid_gpu_ctx *clip = NULL;
   bool list = rows && rows->list[0].type == FILE_TYPE_CORE_BACK;
   bool material = style == MENU_GRID_MATERIAL;
   bool software = style >= MENU_GRID_PIX16;
#ifdef HAVE_HOME_PLACEMENT
   float icon_scale = 100.0f;
#endif
   if (!rows || VIDEO_SCALE_W(dims) < 160 || VIDEO_SCALE_H(dims) < 100)
      return false;
   background = palette->background | 0xff000000u;
   text_color = palette->text | 0xff000000u;
   ink        = palette->accent | 0xff000000u;
   luma       = core_grid_luma(background);
   /* Custom themes and XMB gradients can put similar colours together. */
   if (abs(core_grid_luma(text_color) - luma) < 100)
      text_color = luma < 128 ? 0xffffffffu : 0xff000000u;
   if (abs(core_grid_luma(ink) - luma) < 80)
      ink = text_color;
   tile = 0xff000000u;
   for (shift = 0; shift < 24; shift += 8)
   {
      unsigned bg = (background >> shift) & 255;
      unsigned accent = (ink >> shift) & 255;
      tile    |= ((7 * bg + accent) / 8) << shift;
      surface |= ((15 * bg + accent) / 16) << shift;
   }
   if (style == MENU_GRID_RGUI && abs(core_grid_luma(text_color) - core_grid_luma(tile)) < 110)
      text_color = core_grid_luma(tile) < 128 ? 0xffffffffu : 0xff000000u;

#ifdef HAVE_HOME_PLACEMENT
   if (style == MENU_GRID_OZONE || style == MENU_GRID_XMB)
      icon_scale = menu_grid_placement_value(core_grid_screen(), 1);
#endif
   group = core_active_group(list, rows->size);
   count = group ? group->count + 1 : rows->size;
   selection = core_visible_index(group, MIN(menu_driver_state.selection_ptr, rows->size - 1));
   core_grid_layout_init(&g, dims, selection, rows, count);
   bar = g.bar;
   gap = MAX(1, g.pitch / (material && !list ? 24 : 40));
   side = g.pitch - 2 * gap;
   rect(ctx, dims, 0, 0, g.width, g.height, background);
   if (g.portrait)
   {
      rect(ctx, dims, 0, 0, g.width / 8, bar, tile);
      core_grid_fit_label(ctx, dims, label, g.width / 16, bar / 2, g.width / 9,
            bar / 2, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK),
            text_color, false, CORE_GRID_CENTER);
      core_grid_fit_label(ctx, dims, label, g.width - bar / 2, bar / 2, bar,
            bar / 2, "/", text_color, false, CORE_GRID_CENTER);
   }
   else if (material)
      core_grid_material_header(ctx, dims, palette, &g, label, tile,
            text_color, ink, list && !selection, !category,
            rows->list[0].type == FILE_TYPE_CORE_EMPTY);
   else
   {
      rect(ctx, dims, 0, 0, g.width / 8, bar, tile);
      label(ctx, dims, g.width / 16, bar / 2, bar,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK), text_color);
      label(ctx, dims, g.width - bar / 2, bar / 2, bar, "/", text_color);
   }
   if (rows->list[0].type == FILE_TYPE_CORE_EMPTY)
   {
      char title[MENU_LABEL_MAX_LENGTH];
      strlcpy(title, category ? category :
            msg_hash_to_str(core_grid_is_load() ? MENU_ENUM_LABEL_VALUE_CORE_LIST
               : MENU_ENUM_LABEL_VALUE_CORE_UPDATER_LIST), sizeof(title));
      menu_entries_search_append_terms_string(title, sizeof(title));
      core_grid_fit_label(ctx, dims, label, g.width / 2, bar / 2,
            g.width * 2 / 3, bar, title, ink, software, CORE_GRID_CENTER);
      core_grid_fit_label(ctx, dims, label, g.width / 2, g.height / 2,
            g.width - 8, bar, rows->list[0].path, text_color, software, CORE_GRID_CENTER);
      return true;
   }
   if (!material && list && !selection)
      rect(ctx, dims, 0, bar - 2, g.width / 8, 2, ink);
   if (category)
   {
      core_grid_fit_label(ctx, dims, label, g.width / 2, bar / 2,
            g.width * 2 / 3, bar, category, ink, software, CORE_GRID_CENTER);
   }
   else if (g.split)
   {
      int w = g.width;
      const char *title = g.portrait ? (core_sidebar.active ? core_sidebar_label(core_sidebar.active)
               : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_CATEGORIES))
            : msg_hash_to_str(core_grid_is_load() ? MENU_ENUM_LABEL_VALUE_CORE_LIST
               : MENU_ENUM_LABEL_VALUE_CORE_UPDATER_LIST);
      core_grid_fit_label(ctx, dims, label, w * 5 / 16, bar / 2,
            w / 3, bar * 2 / 3, title, ink, false, CORE_GRID_CENTER);
      if (g.portrait)
         core_grid_fit_label(ctx, dims, label, w / 2, bar / 2, w / 16,
               bar / 2, core_sidebar.focused ? "^" : "v", ink, false, CORE_GRID_CENTER);
      core_grid_fit_label(ctx, dims, label, w * 11 / 16, bar / 2,
            w / 4, bar * 2 / 3, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_DOWNLOAD_ALL),
            text_color, false, CORE_GRID_CENTER);
      rect(ctx, dims, w / 8, bar - 2, w * 3 / 8, 2, ink);
   }
   else if (!material)
   {
      if (g.width >= 360)
      {
         label(ctx, dims, g.width / 7, bar / 2, bar, "L2", text_color);
         label(ctx, dims, 9 * g.width / 10, bar / 2, bar, "R2", text_color);
      }
      label(ctx, dims, g.width / 4, bar / 2, bar,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_CATEGORIES),
            core_grid.all_focused ? text_color : ink);
      if (core_grid.all_focused)
         rect(ctx, dims, g.width * 5 / 8, 0, g.width / 4, bar, tile);
      label(ctx, dims, 3 * g.width / 4, bar / 2, bar,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_DOWNLOAD_ALL),
            core_grid.all_focused ? ink : text_color);
      rect(ctx, dims, core_grid.all_focused ? g.width * 5 / 8 : g.width / 8,
            bar - 2, g.width / 4, 2, ink);
   }
   if (!material)
   {
      int hover = core_grid_zoom_hover(&g);
      for (i = 0; i < 2; i++)
      {
         int x = (int)(i + 1) * g.width / 3;
         int y = bar + bar / 2;
         uint32_t color = text_color;
         if (hover == (i ? 1 : -1))
         {
            int size = MIN(g.width / 9, bar * (core_grid.pressed ? 7 : 8) / 10);
            rect(ctx, dims, x - size / 2, y - size / 2, size, size, ink);
            color = background;
         }
         if (g.portrait)
            core_grid_fit_label(ctx, dims, label, x, y, g.width / 10, bar,
                  i ? "+" : "-", color, false, CORE_GRID_CENTER);
         else
            label(ctx, dims, x, y, bar, i ? "+" : "-", color);
      }
#ifdef HAVE_HOME_PLACEMENT
      if (style == MENU_GRID_XMB || style == MENU_GRID_OZONE)
         grid_core_slider(ctx, dims, rect, g.width * 2 / 5, bar + bar / 2,
               g.width / 5, core_grid_thumb(g.width), MAX(6, bar / 4),
               g.split ? MAX(2, bar / 14) : 1, text_color, ink, false);
      else
#endif
      {
         rect(ctx, dims, g.width * 2 / 5, bar + bar / 2, g.width / 5,
               g.split ? MAX(2, bar / 14) : 1, text_color);
         rect(ctx, dims, core_grid_thumb(g.width) - bar / 8,
               bar + bar / 2 - bar / 8, bar / 4, bar / 4, ink);
      }
   }

#ifdef HAVE_HOME_PLACEMENT
   if (style == MENU_GRID_XMB && rows->list[0].type != FILE_TYPE_CORE_EMPTY
         && !config_get_ptr()->bools.kiosk_mode_enable && !menu_grid_placement_active())
   {
      int width = MIN(4 * bar, g.width / 4);
      core_grid_fit_label(ctx, dims, label, g.width - width / 2, bar + bar / 2,
            width, bar, msg_hash_to_str(MSG_MEDIA_LAYOUT_EDIT), ink, false, CORE_GRID_CENTER);
   }
#endif
   if (g.split && (!g.portrait || core_sidebar.focused))
   {
      int pad = MAX(2, g.step / 6);
      int size = MIN(g.step * 3 / 5, g.sidebar / 6);
      int w = g.sidebar - 4 * pad - size;
      int height = g.step * g.slots;
      for (i = 0; i < (size_t)g.slots && core_sidebar.top + i <= core_sidebar.count; i++)
      {
         size_t id = core_sidebar.top + i;
         int y = g.top + (int)i * g.step;
         bool focus = core_sidebar.focused && core_sidebar.focus == id;
         const struct core_group *item = id ? &core_sidebar.groups[id - 1] : NULL;
         unsigned platform = !item ? MENU_PLATFORM_F_MULTI
               : item->system ? menu_system_platform(item->name) : core_grid_category_icon(item->name);
         if (focus || id == core_sidebar.active)
            rect(ctx, dims, 0, y, g.sidebar - pad, g.step, focus ? tile : surface);
         if (id == core_sidebar.active)
            rect(ctx, dims, 0, y, MAX(2, pad / 3), g.step, ink);
         core_grid_icon_draw(ctx, dims, rect, &core_grid.icons[32 + id % 16],
               platform ? platform : MENU_PLATFORM_F_PAD, pad, y + (g.step - size) / 2,
               size, id == core_sidebar.active ? ink : text_color, false, &generated);
         core_grid_fit_label(ctx, dims, label, 2 * pad + size + w / 2, y + g.step / 2, w,
               g.step / 2, core_sidebar_label(id), focus || id == core_sidebar.active
               ? ink : text_color, false, CORE_GRID_DETAIL);
      }
      rect(ctx, dims, g.sidebar - pad, g.top, 2, height, tile);
      if (core_sidebar.count + 1 > (size_t)g.slots)
      {
         int grip = MAX(pad, height * g.slots / (int)(core_sidebar.count + 1));
         int offset = (int)core_sidebar.top * (height - grip)
               / ((int)core_sidebar.count + 1 - g.slots);
         rect(ctx, dims, g.sidebar - pad, g.top + offset, 2, grip, ink);
      }
      if (g.portrait)
      {
         core_grid_fit_label(ctx, dims, label, g.width / 2, g.height - bar / 2,
               g.width - 8, bar, core_sidebar_label(core_sidebar.focus), ink, false, CORE_GRID_CENTER);
         return true;
      }
   }
   if ((material || g.split) && g.rail)
   {
      int x = g.width - 2 * g.rail;
      int height = g.rows * g.pitch;
      if (g.split)
      {
         rect(ctx, dims, x, g.top, g.rail, height, tile);
         rect(ctx, dims, x, core_grid_grip_y(&g, list), g.rail, g.grip, ink);
      }
      else
      {
         core_grid_round(ctx, dims, palette, x, g.top, g.rail, height, g.rail, tile);
         core_grid_round(ctx, dims, palette, x, core_grid_grip_y(&g, list),
               g.rail, g.grip, g.rail, ink);
      }
      if (core_grid.scroll_offset != 0 && core_grid_can_clip())
      {
         int pixels = (int)roundf(core_grid_position(&g, list) * g.pitch);
         if (!core_grid.scrolling && menu_driver_state.input_state.pointer.type == MENU_POINTER_MOUSE)
         {
            size_t hit = core_grid_hit(&g, list, VIDEO_POS_X(core_grid.pointer),
                  VIDEO_POS_Y(core_grid.pointer), true);
            if (hit < count)
               selection = hit;
         }
         clip = (struct grid_gpu_ctx*)ctx;
         gfx_display_scissor_begin(clip->disp, clip->userdata, dims, 0, g.top,
               VIDEO_SCALE_PACK(g.width, height));
         g.first = (list ? 1 : 0) + (pixels / g.pitch) * g.columns;
         g.top -= pixels % g.pitch;
         if (pixels % g.pitch)
            g.rows++;
      }
   }
   for (i = 0; i < (size_t)(g.columns * g.rows) && g.first + i < count; i++)
   {
      size_t index = core_native_index(group, g.first + i);
      const char *name = rows->list[index].path;
      const char *short_name = rows->list[index].alt ? rows->list[index].alt : name;
      unsigned id = list ? menu_core_art_platform(short_name)
            : (category ? menu_system_platform(name) : core_grid_category_icon(name));
      int x = g.left + (i % g.columns) * g.pitch + gap;
      int y = g.top + (int)(i / g.columns) * g.pitch + gap;
      int h = MAX(12, side / (material ? 5 : style == MENU_GRID_XMB ? 6 : 10));
      int icon = material && !list ? side / 2 : side * 3 / 5;
      char lines[3][96];
      size_t columns = style == MENU_GRID_RGUI && palette->font_stride
            ? MAX(1, (side - 2) / (int)palette->font_stride) : MAX(1, (side - 4) / 8);
      int line_count = software && !list && utf8len(short_name) > columns
            ? core_grid_wrap_label(short_name, side, columns, lines) : 0;
      int width = list ? g.width - 2 * x : side;
      if (g.split)
      {
         int inset = g.portrait ? 0 : g.sidebar;
         x += inset;
         width -= inset + 3 * g.rail;
      }
#ifdef HAVE_HOME_PLACEMENT
      if (icon_scale != 100.0f && icon_scale >= 60.0f && icon_scale <= 120.0f)
         icon = MAX(1, MIN(side * 7 / 10, (int)(icon * icon_scale / 100.0f)));
#endif
      if (material)
      {
         int radius = MAX(2, side / (list ? 4 : 8));
         if (index == selection)
         {
            int stroke = MAX(1, gap / 2);
            core_grid_round(ctx, dims, palette, x - stroke, y - stroke,
                  width + 2 * stroke, side + 2 * stroke, radius + stroke, ink);
         }
         core_grid_round(ctx, dims, palette, x, y, width, side, radius,
               index == selection ? tile : surface);
      }
      else
      {
         if (g.first + i == selection && !core_grid.all_focused && !(g.split && core_sidebar.focused))
            rect(ctx, dims, x - gap, y - gap, width + gap * 2, g.pitch, ink);
         rect(ctx, dims, x, y, width, side, tile);
      }
      if (list)
      {
         core_grid_icon_draw(ctx, dims, rect, &core_grid.icons[g.split
               ? (g.first + i) % 32 : index % ARRAY_SIZE(core_grid.icons)],
               id ? id : MENU_PLATFORM_F_PAD, x + (side - icon) / 2,
               y + (side - icon) / 2, icon, ink, software, &generated);
         core_grid_list_row(ctx, dims, rect, label, index, short_name,
               x + width / 2, y, width, side, text_color, ink, software,
               software ? 0 : palette->check, material ? palette : NULL);
         continue;
      }
      if (line_count)
         icon = MIN(icon, MAX(1, side - 12 * line_count - 4 - side / 12));
      if (!id)
         id = menu_core_art_platform(name);
      if (!id)
         id = MENU_PLATFORM_F_PAD;
      core_grid_icon_draw(ctx, dims, rect, &core_grid.icons[index % ARRAY_SIZE(core_grid.icons)],
            id, x + (side - icon) / 2, y + (style == MENU_GRID_OZONE || style == MENU_GRID_XMB
                  ? MAX(0, side / 12 + (side * 3 / 5 - icon) / 2)
                  : side / (material ? 7 : 12)), icon, ink, software, &generated);
      if (line_count)
      {
         int line;
         for (line = 0; line < line_count; line++)
            label(ctx, dims, x + side / 2, y + side - 8 - 12 * (line_count - line - 1),
                  12, lines[line], text_color);
      }
      else if (style == MENU_GRID_RGUI)
         label(ctx, dims, x + side / 2, y + side * 4 / 5, h, short_name, text_color);
      else
         core_grid_fit_label(ctx, dims, label, x + side / 2, y + side * 4 / 5,
               material ? side * 7 / 8 : side - 4, h, short_name, text_color, software, CORE_GRID_CENTER);
   }
   selection = core_native_index(group, selection);
   if (clip)
      clip->disp->dispctx->scissor_end(clip->userdata, dims);
   core_grid_fit_label(ctx, dims, label, g.width / 2, g.height - bar / 2, g.width - 8, bar,
         core_grid.all_focused ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_DOWNLOAD_ALL) :
         g.split && core_sidebar.focused ? core_sidebar_label(core_sidebar.focus) :
         list && rows->list[selection].alt ? rows->list[selection].alt
               : rows->list[selection].path, text_color, software,
         material && list ? CORE_GRID_TITLE : CORE_GRID_CENTER);
   return true;
}
