#include <queues/retro_triple_buffer.h>

/* Home uses the widget canvas toolbar, history and pointer capture.
 * Only the menu thread edits the keys. Publish whole previews so a
 * threaded renderer cannot see a half-completed move. */
static struct home_placement_view home_view, home_frames[3];
static retro_triple_buffer_t home_exchange;
static bool home_initialized;
static int home_press;
static int64_t home_contact_start;
static bool home_right;
static int home_shape_press;

static unsigned home_shape_preview(void)
{
   if (home_view.shape_choice >= 0 && home_view.focus < home_view.count)
   {
      unsigned shift = 2 * menu_home_slot(home_view.keys[home_view.focus]);
      return (home_shapes & ~(3u << shift)) | ((unsigned)home_view.shape_choice << shift);
   }
   return home_shapes;
}

static retro_atomic_int_t home_preview_scale;
static retro_atomic_int_t home_preview_detailed;

bool menu_home_preview_detailed(void)
{
   return retro_atomic_load_acquire_int(&home_preview_detailed) != 0;
}

int menu_home_preview_scale(void)
{
   return retro_atomic_load_acquire_int(&home_preview_scale);
}

const struct home_placement_view *menu_home_preview(void)
{
   if (retro_atomic_load_acquire_int(&widget_anchor) != WIDGET_HOME_TARGET)
      return NULL;
   return (const struct home_placement_view*)retro_triple_buffer_front(&home_exchange);
}

static void home_publish(void)
{
   int i;
   home_view.count = 0;
   for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
      if (home_view.cards[menu_home_slot(home_order[i])].label != MSG_UNKNOWN)
         home_view.keys[home_view.count++] = home_order[i];
   for (i = 0; i < home_view.count; i++)
   {
      char key = home_view.keys[i];
      home_view.enabled[i] = key < 'A' ? home_view.cards[menu_home_slot(key)].visible : key < 'a';
   }
   home_view.shapes = home_shape_preview();
   home_view.scale = home_scale;
   home_view.detailed = home_detailed;
   retro_atomic_store_release_int(&home_preview_detailed, home_detailed);
   retro_atomic_store_release_int(&home_preview_scale, home_scale);
   memcpy(retro_triple_buffer_back(&home_exchange), &home_view, sizeof(home_view));
   retro_triple_buffer_publish(&home_exchange);
}

void menu_home_placement_open(const menu_home_card_t *cards, const char *order,
      int header, int footer)
{
   if (!home_initialized)
   {
      retro_triple_buffer_init(&home_exchange, home_frames, home_frames + 1, home_frames + 2);
      home_initialized = true;
   }
   memcpy(home_view.cards, cards, sizeof(home_view.cards));
   memcpy(home_order, order, MENU_HOME_SHORTCUTS);
   home_view.header = header;
   home_view.footer = footer;
   home_scale = menu_home_scale(config_get_ptr()->uints.ozone_home_thumbnail_size);
   home_view.focus = 0;
   home_shapes = config_get_ptr()->uints.ozone_home_button_shapes;
   home_detailed = config_get_ptr()->bools.ozone_home_detailed_landscapes;
   home_view.shape_choice = home_shape_press = -1;
   home_right = false;
   home_view.dragging = false;
   home_view.held = home_press = -1;
   home_publish();
   widget_history_begin(WIDGET_HOME_TARGET);
}

/* Preserve the positions of features omitted from this build. */
static void home_commit_cards(void)
{
   int i, n = 0;
   for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
      if (home_view.cards[menu_home_slot(home_order[i])].label != MSG_UNKNOWN)
         home_order[i] = home_view.keys[n++];
   widget_history_record(WIDGET_HOME_TARGET);
}

static void home_move_card(int from, int to)
{
   char key = home_view.keys[from];
   int step = from < to ? 1 : -1;
   for (; from != to; from += step)
      home_view.keys[from] = home_view.keys[from + step];
   home_view.keys[to] = key;
   home_commit_cards();
}

/* Enabled shortcuts occupy their final slots, including the fixed pencil.
 * Park hidden shortcuts between Reset and Apply for easy restoration. */
void menu_home_position(const struct home_placement_view *view, int w, int h,
      int index, int *x, int *y, int *diameter)
{
   int i, step, left, top, row;
   unsigned columns, column, n = 0, count = 0;
   bool visible = index == view->count || view->enabled[index];
   for (i = 0; i < view->count; i++)
      if (view->enabled[i] == visible)
      {
         count++;
         if (i < index)
            n++;
      }
   if (!visible)
   {
      int bar = overlay_canvas_bar(h);
      step = MIN(bar, w * 2 / (3 * (int)count));
      *x = (w - (int)count * step) / 2 + (int)n * step + step / 2;
      *y = h - bar / 2;
      *diameter = step * 3 / 4;
      return;
   }
   count++;
   menu_home_dock_layout(w, h, view->header, view->footer, count,
         &columns, &step, diameter, &left, &top, &row);
   column = n % columns;
   *x = left + (int)(columns - MIN(columns, count - n + column)) * step / 2
         + (int)column * step + step / 2;
   *y = top + (int)(n / columns) * row + *diameter / 2;
}

static int home_placement_hit(int w, int h, int x, int y)
{
   int bar = overlay_canvas_bar(h);
   int i;
   if (x < 0 || x >= w || y < 0 || y >= h)
      return -1;
   if (y < bar)
      return x < w/4 ? -2 : x >= 3*w/4 ? home_view.count + 1 :
            (x < w/2 ? -3 : -4);
   if (y < 2 * bar)
   {
      if (x >= w/2)
         return home_view.count + 3;
      return x < w/8 ? -5 : x >= 3*w/8 ? -6 : -1;
   }
   if (y >= h-bar && (x < w/6 || x >= 5*w/6))
      return home_view.count + (x >= w/2);
   for (i = 0; i < home_view.count; i++)
   {
      int cx, cy, d;
      menu_home_position(&home_view, w, h, i, &cx, &cy, &d);
      if (abs(cx-x) <= d*3/5 && abs(cy-y) <= d*3/5)
         return i;
   }
   return -1;
}

/* Centre the picker above the dock so the preview stays visible. */
static void home_shape_layout(int w, int h, int *width, int *top, int *row)
{
   *row = MAX(1, MIN(h / 10, w / 7));
   *width = MIN(w * 9 / 10, *row * 7);
   *top = MAX(2 * overlay_canvas_bar(h) + MAX(2, h / 72),
         h / 3 - *row * (MENU_HOME_SHAPES + 1) / 2);
}

static bool placement_shape_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int *choice, int *press, bool slider)
{
   int width, top, row;
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   home_shape_layout(w, h, &width, &top, &row);
   if (down && action != MENU_ACTION_CANCEL)
   {
      /* Release may clear the coordinates. Use the last contact. */
      *press = -1;
      if (x >= (w-width)/2 && x < (w-width)/2 + width
            && y >= top + row && y < top + (MENU_HOME_SHAPES+1)*row)
         *choice = *press = (y-top)/row - 1
            + (slider && x >= w/2 ? MENU_HOME_SHAPES : 0);
      widget_dragging = true;
   }
   else if (widget_dragging || action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL)
   {
      if (action != MENU_ACTION_CANCEL && (!widget_dragging || *press >= 0))
      {
         if (slider)
         {
            if (*choice >= MENU_HOME_SHAPES)
               grid_track = *choice - MENU_HOME_SHAPES;
            else
               grid_slider = (grid_slider & 0x3fffffff) | ((unsigned)*choice << 30);
            widget_history_record(WIDGET_GRID_TARGET);
         }
         else
         {
            home_shapes = home_shape_preview();
            widget_history_record(WIDGET_HOME_TARGET);
         }
      }
      widget_dragging = false;
      widget_latched = down;
      *choice = *press = -1;
   }
   else if (slider && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT))
      *choice = *choice < MENU_HOME_SHAPES ? MENU_HOME_SHAPES + grid_track
         : (int)((unsigned)grid_slider >> 30) % MENU_HOME_SHAPES;
   else if (slider && *choice >= MENU_HOME_SHAPES &&
         (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN))
      *choice = MENU_HOME_SHAPES + (*choice + (action == MENU_ACTION_UP ? -1 : 1)) % MENU_HOME_SHAPES;
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_LEFT)
      *choice = (*choice + MENU_HOME_SHAPES - 1) % MENU_HOME_SHAPES;
   else if (action == MENU_ACTION_DOWN || action == MENU_ACTION_RIGHT)
      *choice = (*choice + 1) % MENU_HOME_SHAPES;
   else
      return false;
   return true;
}

static void home_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int64_t now, bool touch, bool right)
{
   settings_t *settings = config_get_ptr();
   int count = home_view.count;
   int focus = home_view.focus;
   int hit = home_placement_hit(w, h, VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
   int i;
   bool right_click = right && !home_right;
   home_right = right;
   if (settings->bools.kiosk_mode_enable)
   {
      home_view.shape_choice = -1;
      action = MENU_ACTION_CANCEL;
   }
   else if (widget_latched)
   {
      widget_latched = down;
      if (down)
         return;
   }
   if (home_view.shape_choice >= 0)
   {
      if (placement_shape_input(right_click ? MENU_ACTION_CANCEL : action, w, h,
               down, pos, &home_view.shape_choice, &home_shape_press, false))
         home_publish();
      return;
   }
   if (!settings->bools.kiosk_mode_enable)
   {
      bool hold = touch && down && widget_dragging && home_press >= 0
            && hit == home_press && hit < count && !home_view.dragging
            && now - home_contact_start >= MENU_INPUT_PRESS_TIME_LONG;
      int target = right_click || hold ? hit : focus;
      if ((right_click || hold || action == MENU_ACTION_INFO)
            && target >= 0 && target < count)
      {
         home_view.focus = target;
         home_view.shape_choice = (int)menu_home_button_shape(home_shapes,
               menu_home_slot(home_view.keys[target]));
         home_press = home_view.held = -1;
         home_view.dragging = widget_dragging = false;
         widget_latched = down;
         home_publish();
         return;
      }
   }
   if (action == MENU_ACTION_CANCEL)
      home_press = home_view.held = -1;
   else if (down)
   {
      if (!widget_dragging)
      {
         home_contact_start = now;
         home_press = hit;
         widget_dragging = true;
         home_view.held = hit >= 0 && hit < count ? hit : -1;
      }
      if (home_view.held >= 0)
      {
         if (hit >= 0 && hit < count)
            home_view.focus = hit;
         home_view.x = VIDEO_POS_X(pos);
         home_view.y = VIDEO_POS_Y(pos);
         home_view.dragging = home_view.focus != home_press;
      }
      else if (home_press >= count)
         home_view.focus = home_press;
      home_publish();
      return;
   }
   else if (widget_dragging)
   {
      widget_dragging = false;
      home_view.dragging = false;
      home_view.held = -1;
      if (home_press >= 0 && home_press < count && focus != home_press)
      {
         if (focus < count)
            home_move_card(home_press, focus);
         action = MENU_ACTION_NOOP;
      }
      else if (home_press == -5 || home_press == -6)
      {
         home_view.focus = focus = count + 2;
         action = home_press == -5 ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT;
      }
      else if (home_press == -2)
         action = MENU_ACTION_CANCEL;
      else if (home_press == -3 || home_press == -4)
         action = home_press == -3 ? MENU_ACTION_SCROLL_UP : MENU_ACTION_SCROLL_DOWN;
      else
         action = home_press >= 0 ? MENU_ACTION_OK : MENU_ACTION_NOOP;
      home_press = -1;
   }
   else if (action == MENU_ACTION_NOOP)
      return;

   if (action == MENU_ACTION_CANCEL ||
         (action == MENU_ACTION_OK && focus == count + 1))
   {
      if (action == MENU_ACTION_OK && settings->uints.ozone_home_thumbnail_size != (unsigned)home_scale)
      {
         settings->uints.ozone_home_thumbnail_size = (unsigned)home_scale;
         settings->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (action == MENU_ACTION_OK && settings->bools.ozone_home_detailed_landscapes != home_detailed)
      {
         settings->bools.ozone_home_detailed_landscapes = home_detailed;
         settings->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (action == MENU_ACTION_OK && settings->uints.ozone_home_button_shapes != home_shapes)
      {
         settings->uints.ozone_home_button_shapes = home_shapes;
         settings->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (action == MENU_ACTION_OK && strcmp(settings->arrays.ozone_home_shortcuts, home_order))
      {
         strlcpy(settings->arrays.ozone_home_shortcuts, home_order,
               sizeof(settings->arrays.ozone_home_shortcuts));
         settings->flags |= SETTINGS_FLG_MODIFIED;
      }
      retro_atomic_store_release_int(&widget_anchor, 0);
      widget_dragging = false;
      color_grid.closing = true;
      settings_redraw = true;
      return;
   }
   if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
   {
      home_view.held = -1;
      widget_history_step(WIDGET_HOME_TARGET, action == MENU_ACTION_SCROLL_DOWN);
   }
   else if (action == MENU_ACTION_START || (action == MENU_ACTION_OK && focus == count))
   {
      home_view.held = -1;
      home_shapes = 0;
      home_scale = 100;
      home_detailed = false;
      for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
         home_order[i] = MENU_HOME_DEFAULT_ORDER[i];
      widget_history_record(WIDGET_HOME_TARGET);
   }
   else if (focus == count + 2)
   {
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         home_scale += action == MENU_ACTION_LEFT ? -10 : 10;
         home_scale = MAX(MENU_HOME_SCALE_MIN, MIN(home_scale, MENU_HOME_SCALE_MAX));
         widget_history_record(WIDGET_HOME_TARGET);
      }
      else if (action == MENU_ACTION_UP)
         home_view.focus = count + 3;
      else if (action == MENU_ACTION_DOWN || action == MENU_ACTION_OK)
         home_view.focus = 0;
   }
   else if (focus == count + 3)
   {
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT || action == MENU_ACTION_OK)
      {
         home_detailed = !home_detailed;
         widget_history_record(WIDGET_HOME_TARGET);
      }
      else if (action == MENU_ACTION_DOWN)
         home_view.focus = count + 2;
   }
   else if (action == MENU_ACTION_SCAN && focus < count)
   {
      if (home_view.held >= 0)
      {
         home_move_card(home_view.held, focus);
         home_view.held = -1;
      }
      else
         home_view.held = focus;
   }
   else if (action == MENU_ACTION_OK && focus < count)
   {
      char key = home_view.keys[focus];
      home_view.held = -1;
      home_view.keys[focus] = (char)((home_view.enabled[focus] ? 'a' : 'A')
            + menu_home_slot(key));
      home_commit_cards();
   }
   else
   {
      if (action == MENU_ACTION_LEFT)
         focus--;
      else if (action == MENU_ACTION_RIGHT)
         focus++;
      else if (action == MENU_ACTION_DOWN && focus < count && home_view.held < 0)
         focus = count + 1;
      else if (action == MENU_ACTION_UP && home_view.held < 0)
         focus = focus < count ? count + 2 : 0;
      home_view.focus = focus == count + 2 && action == MENU_ACTION_UP
            ? focus : MAX(0, MIN(focus, home_view.held >= 0 ? count - 1 : count + 1));
   }
   home_publish();
}

static void placement_shape_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, int size, int choice,
      enum msg_hash_enums title, int track)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims), i;
   static const enum msg_hash_enums names[MENU_HOME_SHAPES] = {
      MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_CIRCLE,
      MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_ROUNDED,
      MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_SQUARE
   };
   static const enum msg_hash_enums tracks[MENU_HOME_SHAPES] = {
      MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER_THIN,
      MENU_ENUM_LABEL_VALUE_GRID_TRACK_ROUNDED,
      MENU_ENUM_LABEL_VALUE_GRID_TRACK_SQUARE
   };
   int width, top, row, left, edge;
   home_shape_layout(w, h, &width, &top, &row);
   left = (w - width) / 2;
   edge = MAX(1, row / 24);
   rect(ctx, dims, left-edge, top-edge, width+2*edge,
         row*(MENU_HOME_SHAPES+1)+2*edge, 0xff48d8cc);
   rect(ctx, dims, left, top, width, row*(MENU_HOME_SHAPES+1), 0xff20303e);
   /* The slider picker has independent thumb and track columns. */
   for (i = 0; i < (track < 0 ? 1 : 2); i++)
   {
      int j, x = i ? w/2 : left;
      int span = track < 0 ? width : (i ? left + width - x : w/2 - left);
      int selected = i ? track & 3 : choice;
      bool focused = track < 0 || !!(track & 4) == i;
      enum msg_hash_enums heading = track < 0 ? title : (i
            ? MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER_TRACK
            : MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER_THUMB);
      label(ctx, dims, x+span/2, top+row/2, size,
            msg_hash_to_str(heading), focused ? 0xff48d8cc : 0xffffffff);
      for (j = 0; j < MENU_HOME_SHAPES; j++)
      {
         int y = top + row * (j+1);
         if (j == selected)
            rect(ctx, dims, x, y, span, row, focused ? 0xff216859 : 0xff354956);
         label(ctx, dims, x+span/2, y+row/2, size, msg_hash_to_str(i ? tracks[j] : names[j]), 0xffffffff);
      }
   }
}

static void home_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   const struct home_placement_view *view = menu_home_preview();
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h);
   int size = MIN(bar/2, MAX(1, w/42));
   int i;
   char value[128];
   uint32_t color;
   if (!view)
      return;
   color = view->focus == view->count + 2 ? 0xff48d8cc : 0xffffffff;
   snprintf(value, sizeof(value), "%s  %d%%",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_HOME_THUMBNAIL_SIZE), view->scale);
   rect(ctx, dims, 0, bar, w/2, bar, 0xff203a4c);
   label(ctx, dims, w/4, bar+bar/2, size, value, color);
   label(ctx, dims, w/16, bar+bar/2, size, "-", color);
   label(ctx, dims, 7*w/16, bar+bar/2, size, "+", color);
   color = view->focus == view->count + 3 ? 0xff48d8cc : 0xffffffff;
   rect(ctx, dims, w/2, bar, w-w/2, bar, 0xff283f52);
   label(ctx, dims, 3*w/4, bar+bar/2, size, msg_hash_to_str(view->detailed
         ? MENU_ENUM_LABEL_VALUE_OZONE_LANDSCAPE_DETAILED
         : MENU_ENUM_LABEL_VALUE_OZONE_LANDSCAPE_RETRO), color);
   for (i = 0; i < 2; i++)
   {
      bool selected = view->focus == view->count + i;
      rect(ctx, dims, i*5*w/6, h-bar, w/6, bar, selected ? 0xff216859 : 0xff354f61);
      label(ctx, dims, (1+10*i)*w/12, h-bar/2, size, msg_hash_to_str(i ? MSG_WIDGET_APPLY : MSG_RESET),
            selected ? 0xff48d8cc : 0xffffffff);
   }
   if (view->shape_choice >= 0)
      placement_shape_draw(ctx, dims, rect, label, size, view->shape_choice,
            MENU_ENUM_LABEL_VALUE_OZONE_BUTTON_SHAPE, -1);
}
