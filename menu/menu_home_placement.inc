#include <queues/retro_triple_buffer.h>

/* Home uses the widget canvas toolbar, history and pointer capture.
 * Only the menu thread edits the keys. Publish whole previews so a
 * threaded renderer cannot see a half-completed move. */
static struct home_placement_view home_view, home_frames[3];
static retro_triple_buffer_t home_exchange;
static bool home_initialized;
static int home_press;
static retro_atomic_int_t home_preview_scale;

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
   home_view.scale = home_scale;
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
   if (y < 2 * bar && x >= w/4 && x < 3*w/4 && (x < 3*w/8 || x >= 5*w/8))
      return x < w/2 ? -5 : -6;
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

static void home_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos)
{
   settings_t *settings = config_get_ptr();
   int count = home_view.count;
   int focus = home_view.focus;
   int hit = home_placement_hit(w, h, VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
   int i;
   if (settings->bools.kiosk_mode_enable)
      action = MENU_ACTION_CANCEL;
   else if (widget_latched)
   {
      widget_latched = down;
      if (down)
         return;
   }
   if (action == MENU_ACTION_CANCEL)
      home_press = home_view.held = -1;
   else if (down)
   {
      if (!widget_dragging)
      {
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
      home_scale = 100;
      for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
         home_order[i] = (char)('0' + i);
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
      else if (action == MENU_ACTION_DOWN || action == MENU_ACTION_OK)
         home_view.focus = 0;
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
   rect(ctx, dims, w/4, bar, w/2, bar, 0xff203a4c);
   label(ctx, dims, w/2, bar+bar/2, size, value, color);
   label(ctx, dims, 5*w/16, bar+bar/2, size, "-", color);
   label(ctx, dims, 11*w/16, bar+bar/2, size, "+", color);
   for (i = 0; i < 2; i++)
   {
      bool selected = view->focus == view->count + i;
      rect(ctx, dims, i*5*w/6, h-bar, w/6, bar, selected ? 0xff216859 : 0xff354f61);
      label(ctx, dims, (1+10*i)*w/12, h-bar/2, size, msg_hash_to_str(i ? MSG_WIDGET_APPLY : MSG_RESET),
            selected ? 0xff48d8cc : 0xffffffff);
   }
}
