/* Pack controls into 24 bits, plus the screen and keyboard focus. Publish a
 * single snapshot for the render thread. History excludes focus. */
static unsigned grid_screen, grid_focus;
static bool grid_list, grid_resizing, grid_right_held;
static int64_t grid_label_time;
static unsigned grid_label_pos, grid_shift;
static retro_atomic_int_t grid_number;
static int grid_number_action;
static bool grid_fine;
#define GRID_NUMBER_EMPTY 99
#define GRID_NUMBER_BASE 100
#define GRID_NUMBER_ACCEPT 1
#define GRID_NUMBER_CANCEL 2
static int grid_grab_offset, grid_grab_x, grid_grab_y, grid_start, grid_step;
enum grid_axis { GRID_NONE, GRID_HORIZONTAL, GRID_VERTICAL, GRID_DIAGONAL };
static enum grid_axis grid_drag_axis;
static retro_atomic_int_t grid_sidebar_edge, grid_origin, grid_metrics, grid_extent;
static retro_atomic_int_t grid_pointer, grid_axis_hint;

/* Follow the animated tile pitch and the clipped first row. */
void menu_grid_placement_tiles(int left, int top, int pitch, int size,
      unsigned columns, unsigned count, int sidebar)
{
   retro_atomic_store_release_int(&grid_sidebar_edge, sidebar);
   retro_atomic_store_release_int(&grid_origin, VIDEO_POS_PACK(left, top));
   retro_atomic_store_release_int(&grid_metrics, VIDEO_SCALE_PACK(pitch, size));
   retro_atomic_store_release_int(&grid_extent, VIDEO_SCALE_PACK(columns, count));
}

/* Games need only four bits for spacing. Use the other twelve for
 * hundredths of a percent so the divider tracks pixel motion up to 8K.
 * Keep 0 and 1 for Off and Auto and the original 2..6 scale on disk. */
static int grid_get(int packed, unsigned screen, unsigned field)
{
   if (screen == MENU_LAYOUT_GAMES && field == 2)
      return (packed >> 12) & 4095;
   return (packed >> (field * 8)) & (field == 1 && screen == MENU_LAYOUT_GAMES ? 15 : 255);
}

static void grid_set(unsigned field, int value)
{
   int shift = grid_screen == MENU_LAYOUT_GAMES && field == 2 ? 12 : field * 8;
   int old = grid_get(grid_values, grid_screen, field);
   grid_values = (grid_values & ~(old << shift)) | (value << shift);
}

static float grid_setting(unsigned screen, unsigned field, int value)
{
   if (screen == MENU_LAYOUT_GAMES && field == 2 && value >= 2)
      return (value - 500) / 500.0f;
   return !field || (screen >= MENU_LAYOUT_DOWNLOADER && field == 2)
         ? value / 80.0f : (float)value;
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
   return field == 1 ? 10 : 3500;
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
   if (screen == MENU_LAYOUT_GAMES && field == 2 && value >= 2.0f)
      value = value <= 6.0f ? (value + 1.0f) * 500.0f : 1.0f;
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

/* Keep keyboard events between menu polls. Only the menu thread
 * changes the draft and pushes history. */
bool menu_grid_placement_key(bool down, unsigned code)
{
   int number, digit = -1;
   if (!menu_grid_placement_active())
      return false;
   if (code == RETROK_LSHIFT || code == RETROK_RSHIFT)
   {
      unsigned bit = code == RETROK_LSHIFT ? 1 : 2;
      if (down)
         grid_shift |= bit;
      else
         grid_shift &= ~bit;
      return false;
   }
   number = retro_atomic_load_acquire_int(&grid_number);
   if (!number)
      return false;
   if (!down)
      return false;
   if (code >= RETROK_0 && code <= RETROK_9)
      digit = code - RETROK_0;
   else if (code >= RETROK_KP0 && code <= RETROK_KP9)
      digit = code - RETROK_KP0;
   if (digit >= 0 && number < GRID_NUMBER_BASE + 10)
      number = GRID_NUMBER_BASE + MAX(0, number - GRID_NUMBER_BASE) * 10 + digit;
   else if (code == RETROK_BACKSPACE)
      number = number < GRID_NUMBER_BASE + 10 ? GRID_NUMBER_EMPTY :
            GRID_NUMBER_BASE + (number - GRID_NUMBER_BASE) / 10;
   else if (code == RETROK_RETURN || code == RETROK_KP_ENTER)
      grid_number_action = GRID_NUMBER_ACCEPT;
   else if (code == RETROK_ESCAPE)
      grid_number_action = GRID_NUMBER_CANCEL;
   retro_atomic_store_release_int(&grid_number, number);
   return true;
}

float menu_grid_placement_value(unsigned screen, unsigned field)
{
   bool active = menu_grid_placement_active();
   int snapshot = retro_atomic_load_acquire_int(&grid_preview);
   if (active
         && ((unsigned)(snapshot >> 24) & 3) == screen)
   {
      int value = grid_get(snapshot, screen, field);
      return grid_setting(screen, field, value);
   }
   return config_get_ptr()->floats.ozone_grid_layout[screen][field];
}

void menu_grid_placement_open(unsigned screen, unsigned focus)
{
   unsigned i;
   if (config_get_ptr()->bools.kiosk_mode_enable || screen > MENU_LAYOUT_LOAD)
      return;
   retro_atomic_store_release_int(&media_press_pos, -1);
   grid_resizing = grid_right_held = false;
   grid_label_time = grid_shift = grid_number_action = 0;
   retro_atomic_store_release_int(&grid_number, 0);
   menu_grid_placement_tiles(0, 0, 0, 0, 0, 0, 0);
   retro_atomic_store_release_int(&grid_axis_hint, GRID_NONE);
   grid_screen = screen;
   grid_list = screen >= MENU_LAYOUT_DOWNLOADER && focus == 2;
   grid_focus = 0;
   grid_values = 0;
   for (i = 0; i < (screen == MENU_LAYOUT_LISTS ? 2u : 3u); i++)
      grid_set(i, grid_field_read(screen, i));
   grid_placement_publish();
   widget_history_begin(WIDGET_GRID_TARGET);
}

/* Draw and hit-test the same handles. A NULL rectangle callback only
 * checks the pointer. The grab area extends beyond the visible strokes. */
static enum grid_axis grid_handles(unsigned focus, int x, int y, int bar,
      unsigned dims, void *ctx, menu_grid_rect_t rect)
{
   unsigned extent = retro_atomic_load_acquire_int(&grid_extent);
   unsigned metrics = retro_atomic_load_acquire_int(&grid_metrics);
   unsigned origin = retro_atomic_load_acquire_int(&grid_origin);
   int columns = VIDEO_SCALE_W(extent), count = VIDEO_SCALE_H(extent);
   int pitch = VIDEO_SCALE_W(metrics), size = VIDEO_SCALE_H(metrics);
   int h = VIDEO_SCALE_H(dims), pad = MAX(8, bar / 4);
   int stroke = MAX(2, bar / 18), i;
   int gap = pitch - size;
   enum grid_axis axis = GRID_NONE;
   if (!rect && (y < 2 * bar || y >= h - bar))
      return GRID_NONE;
   if (focus == 2)
   {
      int edge = retro_atomic_load_acquire_int(&grid_sidebar_edge);
      if (edge > 0 && abs(x - edge) <= pad)
         return GRID_HORIZONTAL;
      return GRID_NONE;
   }
   if (!columns || !size || gap < 0)
      return GRID_NONE;
   for (i = 0; i < count; i++)
   {
      int right = VIDEO_POS_X(origin) + (i % columns) * pitch + size;
      int bottom = VIDEO_POS_Y(origin) + (i / columns) * pitch + size;
      int length = MIN(size / 3, MAX(8, bar / 3));
      int cx = right + gap / 2, cy = bottom + gap / 2;
      if (bottom < 2 * bar + length || bottom > h - bar || length < stroke ||
            right < size || right > (int)VIDEO_SCALE_W(dims))
         continue;
      if (!focus)
      {
         bool hit = abs(x - right) <= pad && abs(y - bottom) <= pad;
         uint32_t color = hit ? 0xffffffff : 0xff48d8cc;
         if (hit)
            axis = GRID_DIAGONAL;
         if (rect)
         {
            rect(ctx, dims, right-length, bottom-stroke, length, stroke, color);
            rect(ctx, dims, right-stroke, bottom-length, stroke, length, color);
         }
      }
      else
      {
         int radius = MAX(pad, gap / 2);
         int mid = bottom - size / 2;
         if (i + 1 < count && (i + 1) % columns && mid >= 2 * bar + length &&
               cx + stroke <= (int)VIDEO_SCALE_W(dims))
         {
            bool hit = abs(x-cx) <= radius && abs(y-mid) <= size/2;
            if (hit)
               axis = GRID_HORIZONTAL;
            if (rect)
               rect(ctx, dims, cx-stroke/2, mid-length, stroke, length*2,
                     hit ? 0xffffffff : 0xff48d8cc);
         }
         if (i + columns < count && cy < h - bar)
         {
            bool hit = abs(y-cy) <= radius && abs(x-(right-size/2)) <= size/2;
            if (hit)
               axis = GRID_VERTICAL;
            if (rect)
               rect(ctx, dims, right-size/2-length, cy-stroke/2, length*2, stroke,
                     hit ? 0xffffffff : 0xff48d8cc);
         }
      }
   }
   return axis;
}

static void grid_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int64_t now, bool right)
{
   settings_t *settings = config_get_ptr();
   unsigned count = grid_screen == MENU_LAYOUT_GAMES ? 3 : 2;
   unsigned i;
   int bar = MAX(12, h / 16);
   int number = retro_atomic_load_acquire_int(&grid_number);
   bool reset = right && !grid_right_held;
   grid_right_held = right;
   if (settings->bools.kiosk_mode_enable)
      action = MENU_ACTION_CANCEL;
   else if (widget_latched)
   {
      widget_latched = down;
      if (down)
         return;
   }
   if (number && !settings->bools.kiosk_mode_enable)
   {
      if (grid_number_action == GRID_NUMBER_ACCEPT || action == MENU_ACTION_OK)
      {
         int value = number - GRID_NUMBER_BASE;
         if (!grid_focus)
            value = (value - 1) * 20;
         else if (grid_focus == 2)
            value = value < 15 ? -1 : value * 100;
         grid_number_action = 0;
         if (value < 0 || value > grid_field_limit(grid_screen, grid_focus))
            return;
         grid_set(grid_focus, value);
         widget_history_record(WIDGET_GRID_TARGET);
         grid_placement_publish();
      }
      else if (!down && !right && !grid_number_action && action != MENU_ACTION_CANCEL)
         return;
      grid_number_action = 0;
      retro_atomic_store_release_int(&grid_number, 0);
      widget_latched = down;
      return;
   }
   if (right && !grid_resizing && !settings->bools.kiosk_mode_enable &&
         VIDEO_POS_Y(pos) >= bar && VIDEO_POS_Y(pos) < 2 * bar &&
         VIDEO_POS_X(pos) >= 0 && VIDEO_POS_X(pos) < w * 7 / 8)
   {
      if (reset)
      {
         unsigned field;
         grid_focus = VIDEO_POS_X(pos) * count / (w * 7 / 8);
         field = grid_field(grid_focus, grid_list);
         grid_set(field, grid_field_default(grid_screen, field));
         grid_label_time = 0;
         widget_history_record(WIDGET_GRID_TARGET);
         grid_placement_publish();
      }
      return;
   }
   if (grid_screen <= MENU_LAYOUT_LISTS)
   {
      enum grid_axis axis = grid_resizing ? grid_drag_axis :
            grid_handles(grid_focus, VIDEO_POS_X(pos), VIDEO_POS_Y(pos),
                  bar, VIDEO_SCALE_PACK(w, h), NULL, NULL);
      retro_atomic_store_release_int(&grid_pointer, pos);
      retro_atomic_store_release_int(&grid_axis_hint, axis);
      if (action == MENU_ACTION_CANCEL)
         grid_resizing = false;
      else if (grid_resizing)
      {
         if (w >= 8)
         {
            int dx = VIDEO_POS_X(pos) - grid_grab_x;
            int dy = VIDEO_POS_Y(pos) - grid_grab_y;
            int value;
            if (down && grid_fine != (grid_shift != 0))
            {
               grid_fine = grid_shift != 0;
               grid_start = grid_get(grid_values, grid_screen, grid_focus);
               grid_grab_x = VIDEO_POS_X(pos);
               grid_grab_y = VIDEO_POS_Y(pos);
               grid_grab_offset = grid_grab_x - (grid_start >= 2 && grid_focus == 2 ?
                     (w * grid_start + 5000) / 10000 : retro_atomic_load_acquire_int(&grid_sidebar_edge));
               return;
            }
            if (grid_fine)
            {
               dx /= 4;
               dy /= 4;
            }
            if (grid_focus == 2)
               value = dx ? MAX(1500, ((grid_grab_x + dx - grid_grab_offset) * 10000
                     + w / 2) / w) : grid_start;
            else
            {
               int delta = axis == GRID_VERTICAL ? dy : axis == GRID_HORIZONTAL ?
                     dx : abs(dx) > abs(dy) ? dx : dy;
               int steps = (delta + (delta < 0 ? -1 : 1) * (grid_step / 2)) / grid_step;
               value = grid_start + steps * (grid_focus ? 1 : 20);
            }
            value = MAX(0, MIN(grid_field_limit(grid_screen, grid_focus), value));
            grid_set(grid_focus, value);
            grid_placement_publish();
         }
         if (!down)
         {
            grid_resizing = false;
            widget_history_record(WIDGET_GRID_TARGET);
         }
         return;
      }
      else if (down && !widget_dragging && axis != GRID_NONE)
      {
         grid_grab_x = VIDEO_POS_X(pos);
         grid_grab_y = VIDEO_POS_Y(pos);
         grid_grab_offset = grid_grab_x - retro_atomic_load_acquire_int(&grid_sidebar_edge);
         grid_start = grid_get(grid_values, grid_screen, grid_focus);
         grid_step = grid_focus ? MAX(3, bar / 10) : MAX(6, bar / 3);
         grid_fine = grid_shift != 0;
         grid_drag_axis = axis;
         grid_resizing = true;
         return;
      }
   }
   if (action != MENU_ACTION_CANCEL && down)
   {
      int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
      if (widget_dragging || w < 8)
         return;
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
            if (grid_screen <= MENU_LAYOUT_LISTS && local >= (unsigned)area / 6 &&
                  local < (unsigned)area * 5 / 6)
            {
               if (grid_label_time && now >= grid_label_time &&
                     now - grid_label_time <= 400000 &&
                     abs(x - VIDEO_POS_X(grid_label_pos)) <= MAX(6, bar/6) &&
                     abs(y - VIDEO_POS_Y(grid_label_pos)) <= MAX(6, bar/6))
               {
                  retro_atomic_store_release_int(&grid_number, GRID_NUMBER_EMPTY);
                  widget_latched = true;
                  widget_dragging = false;
                  grid_label_time = 0;
               }
               else
               {
                  grid_label_time = now;
                  grid_label_pos = pos;
               }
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
            int value = grid_get(grid_values, grid_screen, field);
            if (value != grid_field_read(grid_screen, field))
            {
               settings->floats.ozone_grid_layout[grid_screen][field] =
                     grid_setting(grid_screen, field, value);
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
         grid_set(field, grid_field_default(grid_screen, field));
      }
      widget_history_record(WIDGET_GRID_TARGET);
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      unsigned field = grid_field(grid_focus, grid_list);
      int limit = grid_field_limit(grid_screen, field);
      int step = limit == 240 ? 20 : limit == 120 ? 10 : 1;
      int value = grid_get(grid_values, grid_screen, field);
      if (grid_screen == MENU_LAYOUT_GAMES && field == 2)
      {
         if (action == MENU_ACTION_LEFT)
            value = value <= 1 ? 0 : value == 1500 ? 1 : (value - 1) / 100 * 100;
         else
            value = value == 0 ? 1 : value == 1 ? 1500 : (value / 100 + 1) * 100;
      }
      else
         value += action == MENU_ACTION_LEFT ? -step : step;
      value = MAX(limit == 120 ? 60 : 0, MIN(limit, value));
      grid_set(field, value);
      widget_history_record(WIDGET_GRID_TARGET);
   }
   grid_placement_publish();
}

bool menu_grid_placement_resize_cursor(void)
{
   return menu_grid_placement_active() && retro_atomic_load_acquire_int(&grid_axis_hint);
}

/* Draw a double-ended arrow over the active grip. Windowed platforms
 * may also display their native pointer. */
static void grid_resize_cursor(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, int bar, int axis)
{
   int radius = MAX(6, bar / 6), width = MAX(1, bar / 48);
   int pass, i;
   int dx = axis != GRID_VERTICAL, dy = axis != GRID_HORIZONTAL;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   if (w < 4 * radius || h < 4 * radius)
      return;
   x = MAX(2 * radius, MIN(w - 2 * radius, x));
   y = MAX(2 * radius, MIN(h - 2 * radius, y));
   for (pass = 0; pass < 2; pass++)
   {
      int r = pass ? width : width + 1;
      uint32_t color = pass ? 0xffffffff : 0xff102832;
      for (i = -radius; i <= radius; i++)
      {
         int wing = radius - abs(i);
         int span = wing <= radius / 2 ? wing : 0;
         if (axis == GRID_DIAGONAL)
         {
            int tip = i < 0 ? -radius : radius;
            rect(ctx, dims, x+i-r, y+i-r, 2*r+1, 2*r+1, color);
            if (wing <= radius / 2)
            {
               rect(ctx, dims, x+tip-r, y+i-r, 2*r+1, 2*r+1, color);
               rect(ctx, dims, x+i-r, y+tip-r, 2*r+1, 2*r+1, color);
            }
         }
         else
            rect(ctx, dims, x+dx*i-r-dy*span, y+dy*i-r-dx*span,
                  2*(r+dy*span)+1, 2*(r+dx*span)+1, color);
      }
   }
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
   unsigned pointer = retro_atomic_load_acquire_int(&grid_pointer);
   int axis = retro_atomic_load_acquire_int(&grid_axis_hint);
   if (!core)
      grid_handles((snapshot >> 26) & 3, VIDEO_POS_X(pointer), VIDEO_POS_Y(pointer),
            bar, dims, ctx, rect);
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
      int value = grid_get(snapshot, screen, field);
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
      {
         if (value % 100)
            snprintf(number, sizeof(number), "%d.%02d%%", value / 100, value % 100);
         else
            snprintf(number, sizeof(number), "%d%%", value / 100);
      }
      else if (i == 1)
         snprintf(number, sizeof(number), core ? "%d%%" : "%d", value);
      else
         snprintf(number, sizeof(number), "%d/13", 1 + (value + 10) / 20);
      if (i == ((snapshot >> 26) & 3))
      {
         int edit = retro_atomic_load_acquire_int(&grid_number);
         if (edit)
         {
            const char *range = !i ? "1-13" : i == 1 ? "0-10" : "15-35%";
            if (edit == GRID_NUMBER_EMPTY)
               snprintf(number, sizeof(number), "[_]  %s", range);
            else
               snprintf(number, sizeof(number), "[%d_]  %s", edit - GRID_NUMBER_BASE, range);
         }
      }
      snprintf(text, sizeof(text), "%s  %s", msg_hash_to_str(name), number);
      label(ctx, dims, x + width/14, y, size, "-", color);
      label(ctx, dims, x + width/2, y, size, text, color);
      label(ctx, dims, x + width - width/14, y, size, "+", color);
   }
   label(ctx, dims, (area+w)/2, bar+bar/2, size, msg_hash_to_str(MSG_RESET), 0xffffffff);
   if (axis)
   {
      int focus = (snapshot >> 26) & 3;
      unsigned metrics = retro_atomic_load_acquire_int(&grid_metrics);
      int pixels = VIDEO_SCALE_H(metrics);
      int x = VIDEO_POS_X(pointer), y = VIDEO_POS_Y(pointer);
      int height = VIDEO_SCALE_H(dims);
      if (focus == 1)
         pixels = (int)VIDEO_SCALE_W(metrics) - pixels;
      else if (focus == 2)
         pixels = retro_atomic_load_acquire_int(&grid_sidebar_edge);
      if (pixels > 0 && w >= 6 * bar && height >= 6 * bar)
      {
         char text[24];
         int cx = MAX(2 * bar, MIN(w - 2 * bar, x));
         int cy = MAX(3 * bar, MIN(height - bar, y > 4 * bar ? y - bar : y + bar));
         snprintf(text, sizeof(text), "%d px", pixels);
         rect(ctx, dims, cx - 2 * bar, cy - bar / 2, 4 * bar, bar, 0xff203a4c);
         label(ctx, dims, cx, cy, bar / 2, text, 0xffffffff);
      }
      grid_resize_cursor(ctx, dims, rect, x, y, bar, axis);
   }
}
