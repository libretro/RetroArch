/* One byte per control, plus the screen and keyboard focus. Publish a
 * single snapshot for the render thread. History excludes focus. */
static unsigned grid_screen, grid_focus;
static bool grid_list, grid_resizing;
static int grid_grab_offset, grid_grab_x;
static retro_atomic_int_t grid_sidebar_edge;

/* Auto width depends on Ozone's header height and available sources. */
void menu_grid_placement_sidebar(int width)
{
   retro_atomic_store_release_int(&grid_sidebar_edge, width);
}

static unsigned grid_field(unsigned column, bool list)
{
   return list && !column ? 2 : column;
}

static int grid_field_limit(unsigned screen, unsigned field)
{
   if (!field)
      return 240;
   if (screen >= MENU_LAYOUT_DOWNLOADER)
      return field == 1 ? 120 : 240;
   return field == 1 ? 10 : 6;
}

static int grid_field_default(unsigned screen, unsigned field)
{
   if (!field)
      return 160;
   if (screen >= MENU_LAYOUT_DOWNLOADER)
      return field == 1 ? 100 : 160;
   return field == 1 ? 4 : 1;
}

static int grid_field_read(unsigned screen, unsigned field)
{
   float value = config_get_ptr()->floats.ozone_grid_layout[screen][field];
   int limit = grid_field_limit(screen, field);
   if (limit == 240)
      value *= 80.0f;
   return value >= (limit == 120 ? 60 : 0) && value <= limit
         ? (int)(value + 0.5f) : grid_field_default(screen, field);
}

static void grid_placement_publish(void)
{
   retro_atomic_store_release_int(&grid_preview,
         grid_values | (grid_screen << 24) | (grid_focus << 26) | ((unsigned)grid_list << 28));
}

bool menu_grid_placement_active(void)
{
   return retro_atomic_load_acquire_int(&widget_anchor) == WIDGET_GRID_TARGET;
}

float menu_grid_placement_value(unsigned screen, unsigned field)
{
   bool active = menu_grid_placement_active();
   int snapshot = retro_atomic_load_acquire_int(&grid_preview);
   if (active
         && ((unsigned)(snapshot >> 24) & 3) == screen)
   {
      int value = (snapshot >> (field * 8)) & 255;
      return grid_field_limit(screen, field) == 240 ? value / 80.0f : (float)value;
   }
   return config_get_ptr()->floats.ozone_grid_layout[screen][field];
}

void menu_grid_placement_open(unsigned screen, unsigned focus)
{
   unsigned i;
   if (config_get_ptr()->bools.kiosk_mode_enable || screen > MENU_LAYOUT_LOAD)
      return;
   grid_resizing = false;
   menu_grid_placement_sidebar(0);
   grid_screen = screen;
   grid_list = screen >= MENU_LAYOUT_DOWNLOADER && focus == 2;
   grid_focus = 0;
   grid_values = 0;
   for (i = 0; i < (screen == MENU_LAYOUT_LISTS ? 2u : 3u); i++)
      grid_values |= grid_field_read(screen, i) << (8 * i);
   grid_placement_publish();
   widget_history_begin(WIDGET_GRID_TARGET);
}

static void grid_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos)
{
   settings_t *settings = config_get_ptr();
   unsigned count = grid_screen == MENU_LAYOUT_GAMES ? 3 : 2;
   unsigned i;
   int bar = MAX(12, h / 16);
   if (settings->bools.kiosk_mode_enable)
      action = MENU_ACTION_CANCEL;
   else if (widget_latched)
   {
      widget_latched = down;
      if (down)
         return;
   }
   if (grid_resizing)
   {
      if (action == MENU_ACTION_CANCEL)
         grid_resizing = false;
      else
      {
         if (!down)
         {
            grid_resizing = false;
            widget_history_record(WIDGET_GRID_TARGET);
         }
         else if (w >= 8 && VIDEO_POS_X(pos) != grid_grab_x)
         {
            int edge = VIDEO_POS_X(pos) - grid_grab_offset;
            int value = (edge * 20 + w / 2) / w - 1;
            grid_grab_x = VIDEO_POS_X(pos);
            value = MAX(2, MIN(grid_field_limit(grid_screen, 2), value));
            grid_values = (grid_values & 0xffff) | (value << 16);
            grid_placement_publish();
         }
         return;
      }
   }
   if (action != MENU_ACTION_CANCEL && down)
   {
      int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
      if (widget_dragging || w < 8)
         return;
      if (grid_screen == MENU_LAYOUT_GAMES && grid_focus == 2 &&
            y >= 2 * bar && y < h - bar)
      {
         int edge = retro_atomic_load_acquire_int(&grid_sidebar_edge);
         if (edge > 0 && abs(x - edge) <= MAX(8, bar / 4))
         {
            grid_grab_x = x;
            grid_grab_offset = x - edge;
            grid_resizing = true;
            return;
         }
      }
      widget_dragging = true;
      if (y < bar)
         action = x < w/4 ? MENU_ACTION_CANCEL : x < w/2 ? MENU_ACTION_SCROLL_UP
               : x < 3*w/4 ? MENU_ACTION_SCROLL_DOWN : MENU_ACTION_OK;
      else if (y < 2 * bar && x >= 0 && x < w)
      {
         int area = w * 7 / 8;
         if (x >= area)
            action = MENU_ACTION_START;
         else
         {
            unsigned local = x * count % area;
            grid_focus = x * count / area;
            if (grid_focus == 2 && local >= (unsigned)area / 6 &&
                  local < (unsigned)area * 5 / 6)
            {
               grid_placement_publish();
               return;
            }
            action = local < (unsigned)area / 2
                  ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT;
         }
      }
      else
         return;
   }
   else if (widget_dragging && action != MENU_ACTION_CANCEL)
   {
      widget_dragging = false;
      return;
   }
   if (action == MENU_ACTION_NOOP)
      return;
   if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK)
   {
      if (action == MENU_ACTION_OK)
         for (i = 0; i < count; i++)
         {
            unsigned field = grid_field(i, grid_list);
            int value = (grid_values >> (8 * field)) & 255;
            if (value != grid_field_read(grid_screen, field))
            {
               settings->floats.ozone_grid_layout[grid_screen][field] =
                     grid_field_limit(grid_screen, field) == 240 ? value / 80.0f : (float)value;
               settings->flags |= SETTINGS_FLG_MODIFIED;
            }
         }
      retro_atomic_store_release_int(&widget_anchor, 0);
      widget_dragging = false;
      color_grid.closing = true;
      settings_redraw = true;
      return;
   }
   if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
      widget_history_step(WIDGET_GRID_TARGET, action == MENU_ACTION_SCROLL_DOWN);
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      grid_focus = (grid_focus + (action == MENU_ACTION_UP ? count - 1 : 1)) % count;
   else if (action == MENU_ACTION_START)
   {
      for (i = 0; i < count; i++)
      {
         unsigned field = grid_field(i, grid_list);
         int shift = 8 * field;
         grid_values = (grid_values & ~(255 << shift))
               | (grid_field_default(grid_screen, field) << shift);
      }
      widget_history_record(WIDGET_GRID_TARGET);
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      unsigned field = grid_field(grid_focus, grid_list);
      int shift = 8 * field;
      int limit = grid_field_limit(grid_screen, field);
      int step = limit == 240 ? 20 : limit == 120 ? 10 : 1;
      int value = ((grid_values >> shift) & 255) + (action == MENU_ACTION_LEFT ? -step : step);
      value = MAX(limit == 120 ? 60 : 0, MIN(limit, value));
      grid_values = (grid_values & ~(255 << shift)) | (value << shift);
      widget_history_record(WIDGET_GRID_TARGET);
   }
   grid_placement_publish();
}

static void grid_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   int snapshot = retro_atomic_load_acquire_int(&grid_preview);
   int screen = (snapshot >> 24) & 3;
   int count = screen == MENU_LAYOUT_GAMES ? 3 : 2;
   int w = VIDEO_SCALE_W(dims), bar = MAX(12, VIDEO_SCALE_H(dims) / 16);
   int area = w * 7 / 8, i;
   bool core = screen >= MENU_LAYOUT_DOWNLOADER;
   int size = MAX(1, MIN(bar / 2, area / (count * 16)));
   if (screen == MENU_LAYOUT_GAMES && ((snapshot >> 26) & 3) == 2)
   {
      int edge = retro_atomic_load_acquire_int(&grid_sidebar_edge);
      int grip = MAX(2, bar / 12);
      int y = VIDEO_SCALE_H(dims) / 2;
      if (edge > grip && edge + grip < w && y > 3 * bar)
      {
         rect(ctx, dims, edge - grip, y - bar / 2, 2 * grip, bar, 0xff48d8cc);
         rect(ctx, dims, edge - grip / 2, y - bar / 4, grip, bar / 2, 0xff203a4c);
      }
   }
   rect(ctx, dims, 0, bar, w, bar, 0xff203a4c);
   for (i = 0; i < count; i++)
   {
      int x = area * i / count, width = area / count;
      unsigned field = grid_field(i, (snapshot >> 28) != 0);
      int value = (snapshot >> (8 * field)) & 255;
      int y = bar + bar/2;
      enum msg_hash_enums name = core
            ? (field == 0 ? MENU_ENUM_LABEL_VALUE_OZONE_GRID_TILE_SIZE :
               i == 1 ? MENU_ENUM_LABEL_VALUE_OZONE_GRID_ICON_SIZE : MENU_ENUM_LABEL_VALUE_OZONE_GRID_ROW_HEIGHT)
            : (i == 0 ? MENU_ENUM_LABEL_VALUE_OZONE_HOME_THUMBNAIL_SIZE :
               i == 1 ? MENU_ENUM_LABEL_VALUE_OZONE_GRID_SPACING : MENU_ENUM_LABEL_VALUE_OZONE_GRID_SIDEBAR_WIDTH);
      uint32_t color = i == ((snapshot >> 26) & 3) ? 0xff48d8cc : 0xffffffff;
      char text[128], number[48];
      if (!core && i == 2 && value <= 1)
         strlcpy(number, msg_hash_to_str(value ? MENU_ENUM_LABEL_VALUE_AUTO : MENU_ENUM_LABEL_VALUE_OFF), sizeof(number));
      else if (!core && i == 2)
         snprintf(number, sizeof(number), "%d%%", 5 * value + 5);
      else if (i == 1)
         snprintf(number, sizeof(number), core ? "%d%%" : "%d", value);
      else
         snprintf(number, sizeof(number), "%d/13", 1 + (value + 10) / 20);
      snprintf(text, sizeof(text), "%s  %s", msg_hash_to_str(name), number);
      label(ctx, dims, x + width/14, y, size, "-", color);
      label(ctx, dims, x + width/2, y, size, text, color);
      label(ctx, dims, x + width - width/14, y, size, "+", color);
   }
   label(ctx, dims, (area+w)/2, bar+bar/2, size, msg_hash_to_str(MSG_RESET), 0xffffffff);
}
