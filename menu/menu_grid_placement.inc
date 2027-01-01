#include <math.h>
/* Pack controls into 24 bits, plus the screen and keyboard focus. Publish a
 * single snapshot for the render thread. History excludes focus. */
static unsigned grid_screen, grid_focus;
static bool grid_list, grid_resizing, grid_right_held;
static int64_t grid_label_time;
static unsigned grid_label_pos, grid_shift;
static retro_atomic_int_t grid_number;
static int grid_number_action;
static enum menu_action grid_close_action;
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

/* The preview and the ordinary zoom controls must use the same
 * backing values, including when switching between menu drivers. */
static float *grid_layout_fields(settings_t *settings, unsigned screen)
{
   const char *driver = menu_driver_ident();
   if (screen >= MENU_LAYOUT_DOWNLOADER && driver && !strcmp(driver, "xmb"))
      return settings->floats.xmb_core_layout[screen - MENU_LAYOUT_DOWNLOADER];
   return settings->floats.ozone_grid_layout[screen];
}

static int grid_field_read(unsigned screen, unsigned field)
{
   float value = grid_layout_fields(config_get_ptr(), screen)[field];
   int limit = grid_field_limit(screen, field);
   if (screen == MENU_LAYOUT_GAMES && field == 2 && value >= 2.0f)
      value = value <= 6.0f ? (value + 1.0f) * 500.0f : 1.0f;
   if (limit == 240)
      value *= 80.0f;
   return value >= (limit == 120 ? 60 : 0) && value <= limit
         ? (int)(value + 0.5f) : grid_field_default(screen, field);
}

/* Store the slider origin in thousandths of available travel, and the
 * track length as a percentage of its normal width. Zero keeps defaults. */
#define GRID_SLIDER_HIDDEN (1 << 29)
static retro_atomic_int_t grid_track_preview, grid_slider_preview, grid_slider_bounds, grid_slider_pad;
/* Bits 30-31 hold the same three shapes used by the home buttons. */
static int grid_shape_choice, grid_shape_press;
static int64_t grid_slider_contact;
static unsigned grid_slider_origin;
static bool grid_slider_mode;
static int grid_slider_drag, grid_slider_dx, grid_slider_dy;

static unsigned grid_slider_shape(unsigned value)
{
   unsigned shape = value >> 30;
   return shape < MENU_HOME_SHAPES ? shape : MENU_HOME_CIRCLE;
}

/* Core browsers share a style within a driver, independently of
 * the placement and visibility options on the All Games screen. */
static unsigned *grid_core_style(settings_t *settings, bool track)
{
   const char *driver = menu_driver_ident();
   if (driver && !strcmp(driver, "xmb"))
      return track ? &settings->uints.xmb_core_slider_track
                   : &settings->uints.xmb_core_slider_thumb;
   return track ? &settings->uints.ozone_core_slider_track
                : &settings->uints.ozone_core_slider_thumb;
}

static unsigned grid_core_shape(bool track)
{
   unsigned value = *grid_core_style(config_get_ptr(), track);
   return value < MENU_HOME_SHAPES ? value : track ? MENU_HOME_CIRCLE : MENU_HOME_SQUARE;
}

static int grid_slider_scale(int value)
{
   int scale = (value >> 20) & 511;
   return scale ? MAX(40, MIN(400, scale)) : 100;
}

static int grid_slider_width(int w, int pad, int scale)
{
   return MAX(1, MIN(w - 4 * pad, MIN(w / 5, pad * 6) * scale / 100));
}

static gfx_media_rect_t grid_slider_rect(int value, int w, int top, int bottom, int pad)
{
   gfx_media_rect_t r;
   int x = (value >> 20) & 511 ? value & 1023 : 500;
   r.w = grid_slider_width(w, pad, grid_slider_scale(value)) + 4 * pad;
   r.h = 2 * pad;
   r.x = (MAX(0, w - r.w) * MIN(1000, x) + 500) / 1000;
   r.y = top + (MAX(0, bottom - top - r.h) * MIN(1000, (value >> 10) & 1023) + 500) / 1000;
   return r;
}

unsigned menu_grid_slider_layout(int w, int top, int bottom, int pad,
      int *x, int *y, int *length, unsigned *track)
{
   int value = config_get_ptr()->uints.ozone_grid_slider;
   unsigned style = config_get_ptr()->uints.ozone_grid_slider_track;
   if (menu_grid_placement_active())
   {
      retro_atomic_store_release_int(&grid_slider_bounds, VIDEO_POS_PACK(top, bottom));
      retro_atomic_store_release_int(&grid_slider_pad, pad);
      value = retro_atomic_load_acquire_int(&grid_slider_preview);
      style = retro_atomic_load_acquire_int(&grid_track_preview) & 3;
   }
   if (value & GRID_SLIDER_HIDDEN)
      *length = 0;
   else if (value & 0x3fffffff)
   {
      gfx_media_rect_t r = grid_slider_rect(value, w, top, bottom, pad);
      *x = r.x + 2 * pad;
      *y = r.y + pad;
      *length = r.w - 4 * pad;
   }
   *track = style < MENU_HOME_SHAPES ? style : 0;
   return grid_slider_shape(value);
}

static void grid_placement_publish(void)
{
   bool track = grid_shape_choice >= MENU_HOME_SHAPES;
   unsigned preview = grid_shape_choice < 0 || track ? (unsigned)grid_slider
         : (grid_slider & 0x3fffffff) | ((unsigned)grid_shape_choice << 30);
   retro_atomic_store_release_int(&grid_track_preview,
         track ? (grid_shape_choice - MENU_HOME_SHAPES) | 4 : grid_track);
   retro_atomic_store_release_int(&grid_slider_preview, preview);
   retro_atomic_store_release_int(&grid_preview,
         grid_values | (grid_screen << 24) | (grid_focus << 26) | ((unsigned)grid_list << 28)
         | ((unsigned)grid_slider_mode << 29) | ((unsigned)(grid_shape_choice >= 0) << 30));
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
   if (grid_shape_choice >= 0)
      return false;
   if (grid_slider_mode && code == RETROK_DELETE && !grid_slider_drag)
   {
      if (down && !(grid_slider & GRID_SLIDER_HIDDEN))
      {
         grid_slider |= GRID_SLIDER_HIDDEN;
         widget_history_record(WIDGET_GRID_TARGET);
         grid_placement_publish();
      }
      return true;
   }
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
   return grid_layout_fields(config_get_ptr(), screen)[field];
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
   grid_close_action = MENU_ACTION_NOOP;
   grid_slider_mode = false;
   grid_slider_drag = 0;
   grid_shape_choice = grid_shape_press = -1;
   grid_slider_contact = -1;
   grid_slider = config_get_ptr()->uints.ozone_grid_slider;
   grid_track = config_get_ptr()->uints.ozone_grid_slider_track < MENU_HOME_SHAPES
      ? config_get_ptr()->uints.ozone_grid_slider_track : 0;
   if (screen >= MENU_LAYOUT_DOWNLOADER)
   {
      grid_slider = grid_core_shape(false) << 30;
      grid_track = grid_core_shape(true);
   }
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

static void grid_slider_open_shape(bool down)
{
   grid_shape_choice = grid_slider_shape(grid_slider);
   grid_slider_mode = grid_screen == MENU_LAYOUT_GAMES;
   grid_slider_contact = -1;
   grid_slider_drag = 0;
   widget_dragging = false;
   widget_latched = down;
   grid_placement_publish();
}

static void grid_slider_input(enum menu_action action, int w, int h,
      int bar, bool down, unsigned pos)
{
   unsigned bounds = retro_atomic_load_acquire_int(&grid_slider_bounds);
   int top = VIDEO_POS_X(bounds), bottom = VIDEO_POS_Y(bounds);
   int pad = MAX(1, retro_atomic_load_acquire_int(&grid_slider_pad));
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   int scale = grid_slider_scale(grid_slider), step = MAX(1, bar / 6);
   int base = grid_slider_width(w, pad, 100);
   gfx_media_rect_t r = grid_slider_rect(grid_slider, w, top, bottom, pad);
   int left = r.x, py = r.y;
   if (grid_slider_drag)
   {
      if (!down)
      {
         grid_slider_drag = 0;
         widget_history_record(WIDGET_GRID_TARGET);
         return;
      }
      if (grid_slider_drag == 2)
         scale = ((x + grid_slider_dx - left - 4 * pad) * 100 + base / 2) / base;
      else
      {
         left = x + grid_slider_dx;
         py = y + grid_slider_dy;
      }
   }
   else if (down)
   {
      if (widget_dragging || w < 8)
         return;
      widget_dragging = true;
      if (y >= h - bar)
      {
         static const enum menu_action keys[] = {
            MENU_ACTION_SCROLL_END, MENU_ACTION_INFO, MENU_ACTION_SEARCH,
            MENU_ACTION_SCROLL_HOME, MENU_ACTION_SCAN, MENU_ACTION_START
         };
         action = keys[MAX(0, MIN(5, x * 6 / w))];
         if (action == MENU_ACTION_SCROLL_HOME)
         {
            if (!(grid_slider & GRID_SLIDER_HIDDEN))
               grid_slider_open_shape(down);
            return;
         }
      }
      else
      {
         if (!(grid_slider & GRID_SLIDER_HIDDEN) && x >= left && x < left + r.w
               && y >= py && y < py + r.h)
         {
            grid_slider_drag = x >= left + r.w - pad ? 2 : 1;
            grid_slider_dx = left - x + (grid_slider_drag == 2 ? r.w : 0);
            grid_slider_dy = py - y;
         }
         return;
      }
   }
   else if (action == MENU_ACTION_NOOP)
      return;

   if (action == MENU_ACTION_SCROLL_END)
      grid_slider_mode = false;
   else if (action == MENU_ACTION_SCAN)
      grid_slider ^= GRID_SLIDER_HIDDEN;
   else if (action == MENU_ACTION_START)
      grid_slider = grid_track = 0;
   else if (!(grid_slider & GRID_SLIDER_HIDDEN) && bottom > top)
   {
      int dx, dy;
      if (action == MENU_ACTION_LEFT) left -= step;
      else if (action == MENU_ACTION_RIGHT) left += step;
      else if (action == MENU_ACTION_UP) py -= step;
      else if (action == MENU_ACTION_DOWN) py += step;
      else if (action == MENU_ACTION_INFO) scale -= 10;
      else if (action == MENU_ACTION_SEARCH) scale += 10;
      else if (!grid_slider_drag) return;
      scale = MAX(40, MIN(MIN(400, (w - 4 * pad) * 100 / base), scale));
      dx = MAX(1, w - grid_slider_width(w, pad, scale) - 4 * pad);
      dy = MAX(1, bottom - top - 2 * pad);
      grid_slider = (grid_slider & 0xc0000000u) | (scale << 20) | ((MAX(0, MIN(dx, left)) * 1000 + dx/2) / dx)
            | (((MAX(0, MIN(dy, py-top)) * 1000 + dy/2) / dy) << 10);
   }
   if (!grid_slider_drag)
      widget_history_record(WIDGET_GRID_TARGET);
   grid_placement_publish();
}

static void grid_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int64_t now, bool right)
{
   settings_t *settings = config_get_ptr();
   unsigned count = grid_screen == MENU_LAYOUT_GAMES ? 3 : 2;
   unsigned i;
   int bar = MAX(12, h / 16);
   int number = retro_atomic_load_acquire_int(&grid_number);
   bool core = grid_screen >= MENU_LAYOUT_DOWNLOADER;
   int area = core ? w * 3 / 4 : grid_screen == MENU_LAYOUT_GAMES ? w * 13 / 16 : w * 7 / 8;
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
   /* Keep the editor modal through release so the underlying tabs
    * cannot receive the held Apply or Cancel press. */
   if (grid_close_action != MENU_ACTION_NOOP)
   {
      if (down)
         return;
      if (action != MENU_ACTION_CANCEL)
         action = grid_close_action;
      grid_close_action = MENU_ACTION_NOOP;
      widget_dragging = false;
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
   if (grid_shape_choice >= 0 && !settings->bools.kiosk_mode_enable)
   {
      if (right && !reset)
         return;
      if (placement_shape_input(reset ? MENU_ACTION_CANCEL : action, w, h,
               down, pos, &grid_shape_choice, &grid_shape_press, true))
         grid_placement_publish();
      return;
   }
   if (core && !settings->bools.kiosk_mode_enable && action != MENU_ACTION_CANCEL
         && (action == MENU_ACTION_SCROLL_HOME || ((down || reset) &&
               VIDEO_POS_Y(pos) >= bar && VIDEO_POS_Y(pos) < 2 * bar &&
               VIDEO_POS_X(pos) >= area && VIDEO_POS_X(pos) < (area + w) / 2)))
   {
      grid_slider_open_shape(down);
      return;
   }
   if (grid_screen == MENU_LAYOUT_GAMES && !grid_resizing && !settings->bools.kiosk_mode_enable)
   {
      unsigned bounds = retro_atomic_load_acquire_int(&grid_slider_bounds);
      int pad = MAX(1, retro_atomic_load_acquire_int(&grid_slider_pad));
      gfx_media_rect_t r = grid_slider_rect(grid_slider, w, VIDEO_POS_X(bounds),
            VIDEO_POS_Y(bounds), pad);
      int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
      bool hit = bounds && !(grid_slider & GRID_SLIDER_HIDDEN)
            && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
      bool hold = false;
      if (!down || action == MENU_ACTION_CANCEL)
         grid_slider_contact = -1;
      else if (grid_slider_contact >= 0)
      {
         if (!hit || abs(x - VIDEO_POS_X(grid_slider_origin)) > MAX(3, pad/4)
               || abs(y - VIDEO_POS_Y(grid_slider_origin)) > MAX(3, pad/4))
            grid_slider_contact = -1;
         else if (now - grid_slider_contact >= MENU_INPUT_PRESS_TIME_LONG)
            hold = true;
         else
            return;
      }
      else if (hit && !widget_dragging &&
            menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN)
      {
         grid_slider_contact = now;
         grid_slider_origin = pos;
         if (!grid_slider_mode)
            return;
      }
      if ((reset && hit) || hold || (grid_slider_mode && action == MENU_ACTION_SCROLL_HOME
               && !(grid_slider & GRID_SLIDER_HIDDEN)))
      {
         grid_slider_open_shape(down);
         return;
      }
   }
   if (grid_screen == MENU_LAYOUT_GAMES && !grid_resizing && action != MENU_ACTION_CANCEL)
   {
      int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
      if (!grid_slider_mode && (action == MENU_ACTION_SCROLL_END ||
            (down && !widget_dragging && y >= bar && y < 2 * bar &&
             x >= area && x < (area + w) / 2)))
      {
         grid_slider_mode = true;
         widget_latched = down;
         grid_label_time = 0;
         retro_atomic_store_release_int(&grid_axis_hint, GRID_NONE);
         grid_placement_publish();
         return;
      }
      if (grid_slider_mode)
      {
         if (!down)
            widget_dragging = false;
         else if (widget_dragging && !grid_slider_drag)
            return;
         if (grid_slider_drag || (down && y >= bar) ||
               (!down && action != MENU_ACTION_OK && action != MENU_ACTION_SCROLL_UP &&
                action != MENU_ACTION_SCROLL_DOWN))
         {
            grid_slider_input(action, w, h, bar, down, pos);
            return;
         }
      }
   }
   if (right && !grid_resizing && !settings->bools.kiosk_mode_enable &&
         VIDEO_POS_Y(pos) >= bar && VIDEO_POS_Y(pos) < 2 * bar &&
         VIDEO_POS_X(pos) >= 0 && VIDEO_POS_X(pos) < area)
   {
      if (reset)
      {
         unsigned field;
         grid_focus = VIDEO_POS_X(pos) * count / area;
         field = grid_field(grid_focus, grid_list);
         grid_set(field, grid_field_default(grid_screen, field));
         grid_label_time = 0;
         widget_history_record(WIDGET_GRID_TARGET);
         grid_placement_publish();
      }
      return;
   }
   if (!grid_slider_mode && grid_screen <= MENU_LAYOUT_LISTS)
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
      if (down && widget_dragging && !settings->bools.kiosk_mode_enable)
      {
         grid_close_action = action;
         return;
      }
      if (action == MENU_ACTION_OK && core)
      {
         unsigned *thumb = grid_core_style(settings, false);
         unsigned *track = grid_core_style(settings, true);
         if (*thumb != grid_slider_shape(grid_slider) || *track != (unsigned)grid_track)
         {
            *thumb = grid_slider_shape(grid_slider);
            *track = grid_track;
            settings->flags |= SETTINGS_FLG_MODIFIED;
         }
      }
      if (action == MENU_ACTION_OK && grid_screen == MENU_LAYOUT_GAMES &&
            (settings->uints.ozone_grid_slider != (unsigned)grid_slider ||
             settings->uints.ozone_grid_slider_track != (unsigned)grid_track))
      {
         settings->uints.ozone_grid_slider = grid_slider;
         settings->uints.ozone_grid_slider_track = grid_track;
         settings->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (action == MENU_ACTION_OK)
         for (i = 0; i < count; i++)
         {
            unsigned field = grid_field(i, grid_list);
            int value = grid_get(grid_values, grid_screen, field);
            if (value != grid_field_read(grid_screen, field))
            {
               grid_layout_fields(settings, grid_screen)[field] =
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
      if (grid_screen == MENU_LAYOUT_GAMES)
         grid_slider = grid_track = 0;
      else if (core)
      {
         grid_slider = (unsigned)MENU_HOME_SQUARE << 30;
         grid_track = 0;
      }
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

/* Draw the short curved ends in horizontal strips. XMB and Ozone
 * supply the same rectangle primitive, with no shape texture required. */
static void grid_core_face(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, int width, int height, int radius, uint32_t color)
{
   int i;
   radius = MIN(radius, width / 2);
   if (height > 2 * radius)
      rect(ctx, dims, x, y + radius, width, height - 2 * radius, color);
   for (i = 0; i < radius; i++)
   {
      float dy = radius - i - 0.5f;
      int inset = radius - (int)(sqrt(radius * radius - dy * dy) + 0.5f);
      rect(ctx, dims, x + inset, y + i, width - 2 * inset, 1, color);
      rect(ctx, dims, x + inset, y + height - 1 - i, width - 2 * inset, 1, color);
   }
}

static void grid_core_slider(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, int length, int knob, int size, int line,
      uint32_t ink, uint32_t fill, bool preview)
{
   unsigned thumb = preview ? grid_slider_shape(retro_atomic_load_acquire_int(&grid_slider_preview))
         : grid_core_shape(false);
   unsigned track = preview ? retro_atomic_load_acquire_int(&grid_track_preview) & 3
         : grid_core_shape(true);
   int thickness = track ? MAX(3, size / 2) : line;
   int radius = thumb == MENU_HOME_CIRCLE ? size / 2
         : thumb == MENU_HOME_ROUNDED ? size / 4 : 0;
   grid_core_face(ctx, dims, rect, x, y - thickness / 2, length, thickness,
         track == MENU_HOME_ROUNDED ? thickness / 2 : 0, ink);
   grid_core_face(ctx, dims, rect, knob - size / 2, y - size / 2, size, size, radius, fill);
}

static void grid_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   int snapshot = retro_atomic_load_acquire_int(&grid_preview);
   int screen = (snapshot >> 24) & 3;
   int count = screen == MENU_LAYOUT_GAMES ? 3 : 2;
   int w = VIDEO_SCALE_W(dims), bar = MAX(12, VIDEO_SCALE_H(dims) / 16);
   bool core = screen >= MENU_LAYOUT_DOWNLOADER;
   int area = core ? w * 3 / 4 : screen == MENU_LAYOUT_GAMES ? w * 13 / 16 : w * 7 / 8, i;
   int size = MAX(1, MIN(bar / 2, area / (count * 16)));
   unsigned pointer = retro_atomic_load_acquire_int(&grid_pointer);
   int axis = retro_atomic_load_acquire_int(&grid_axis_hint);
   if (snapshot & (1 << 29))
   {
      unsigned bounds = retro_atomic_load_acquire_int(&grid_slider_bounds);
      int pad = MAX(1, retro_atomic_load_acquire_int(&grid_slider_pad));
      int value = retro_atomic_load_acquire_int(&grid_slider_preview);
      int h = VIDEO_SCALE_H(dims), y = h - bar / 2;
      char scale[32], shape[96];
      gfx_media_rect_t r = grid_slider_rect(value, w, VIDEO_POS_X(bounds), VIDEO_POS_Y(bounds), pad);
      if (!(value & GRID_SLIDER_HIDDEN) && r.y >= 0 && r.y+r.h <= h && r.x+r.w <= w)
      {
         int line = MAX(1, pad / 10);
         rect(ctx, dims, r.x, r.y, r.w, line, 0xff48d8cc);
         rect(ctx, dims, r.x, r.y+r.h-line, r.w, line, 0xff48d8cc);
         rect(ctx, dims, r.x, r.y, line, r.h, 0xff48d8cc);
         rect(ctx, dims, r.x+r.w-line*2, r.y, line*2, r.h, 0xff48d8cc);
      }
      rect(ctx, dims, 0, h-bar, w, bar, 0xff203a4c);
      snprintf(scale, sizeof(scale), "%s %d%%", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER),
            grid_slider_scale(value));
      snprintf(shape, sizeof(shape), "L3  %s", msg_hash_to_str(MSG_OVERLAY_EDIT_SHAPE));
      label(ctx, dims, w/12, y, size, msg_hash_to_str(MSG_MEDIA_LAYOUT_BACK), 0xffffffff);
      label(ctx, dims, 3*w/12, y, size, "-", 0xffffffff);
      label(ctx, dims, 4*w/12, y, size, scale, 0xff48d8cc);
      label(ctx, dims, 5*w/12, y, size, "+", 0xffffffff);
      label(ctx, dims, 7*w/12, y, size, shape,
            value & GRID_SLIDER_HIDDEN ? 0xff81919d : 0xffffffff);
      label(ctx, dims, 9*w/12, y, size, msg_hash_to_str(value & GRID_SLIDER_HIDDEN ?
            MSG_MEDIA_LAYOUT_ADD : MSG_MEDIA_LAYOUT_REMOVE), 0xffffffff);
      label(ctx, dims, 11*w/12, y, size, msg_hash_to_str(MSG_RESET), 0xffffffff);
      if (snapshot & (1 << 30))
         placement_shape_draw(ctx, dims, rect, label, size,
               grid_slider_shape(value), MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER,
               retro_atomic_load_acquire_int(&grid_track_preview));
      return;
   }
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
      unsigned field = grid_field(i, (snapshot & (1 << 28)) != 0);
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
   if (screen == MENU_LAYOUT_GAMES || core)
   {
      char slider[96];
      snprintf(slider, sizeof(slider), "%s  %s", core ? "L3" : "R3", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER));
      if (core && (snapshot & (1 << 30)))
         grid_core_slider(ctx, dims, rect, area + w/64, bar+bar/2, MAX(1, 3*w/32),
               (3*area+w)/4, MAX(6, bar/2), 1, 0xffffffff, 0xff48d8cc, true);
      else
         label(ctx, dims, (3*area+w)/4, bar+bar/2, size, slider, 0xffffffff);
      area = (area+w)/2;
   }
   label(ctx, dims, (area+w)/2, bar+bar/2, size, msg_hash_to_str(MSG_RESET), 0xffffffff);
   if (core && (snapshot & (1 << 30)))
      placement_shape_draw(ctx, dims, rect, label, size,
            grid_slider_shape(retro_atomic_load_acquire_int(&grid_slider_preview)),
            MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER,
            retro_atomic_load_acquire_int(&grid_track_preview));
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
