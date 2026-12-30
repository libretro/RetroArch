#include <queues/retro_triple_buffer.h>

/* Home uses the widget canvas toolbar, history and pointer capture.
 * Only the menu thread edits the keys. Publish whole previews so a
 * threaded renderer cannot see a half-completed move. */
struct home_placement_view
{
   menu_home_card_t cards[MENU_HOME_SHORTCUTS];
   char keys[MENU_HOME_SHORTCUTS];
   int count, focus, held;
   int x, y;
   bool dragging;
};

static struct home_placement_view home_view, home_frames[3];
static retro_triple_buffer_t home_exchange;
static bool home_initialized;
static int home_press;

static void home_publish(void)
{
   int i;
   home_view.count = 0;
   for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
      if (home_view.cards[menu_home_slot(home_order[i])].label != MSG_UNKNOWN)
         home_view.keys[home_view.count++] = home_order[i];
   memcpy(retro_triple_buffer_back(&home_exchange), &home_view, sizeof(home_view));
   retro_triple_buffer_publish(&home_exchange);
}

void menu_home_placement_open(const menu_home_card_t *cards, const char *order)
{
   if (!home_initialized)
   {
      retro_triple_buffer_init(&home_exchange, home_frames, home_frames + 1, home_frames + 2);
      home_initialized = true;
   }
   memcpy(home_view.cards, cards, sizeof(home_view.cards));
   memcpy(home_order, order, MENU_HOME_SHORTCUTS);
   home_view.focus = 0;
   home_view.dragging = false;
   home_view.held = home_press = -1;
   home_publish();
   widget_history_begin(WIDGET_HOME_TARGET);
}

static bool home_card_visible(const struct home_placement_view *view, char key)
{
   return key < 'A' ? view->cards[menu_home_slot(key)].visible : key < 'a';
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

static int home_placement_hit(int w, int h, int x, int y)
{
   int bar = overlay_canvas_bar(h);
   int top = 2 * bar, bottom = h - bar;
   int slot;
   if (x < 0 || x >= w || y < 0 || y >= h || top >= bottom)
      return -1;
   if (y < bar)
      return x < w/4 ? -2 : x >= 3*w/4 ? home_view.count + 1 :
            (x < w/2 ? -3 : -4);
   if (y < top)
      return -1;
   if (y >= bottom)
      return home_view.count + (x >= w/2);
   slot = 3 * ((y - top) * 3 / (bottom - top)) + x * 3 / w;
   return slot < home_view.count ? slot : -1;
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
      for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
         home_order[i] = (char)('0' + i);
      widget_history_record(WIDGET_HOME_TARGET);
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
      home_view.keys[focus] = (char)((home_card_visible(&home_view, key) ? 'a' : 'A')
            + menu_home_slot(key));
      home_commit_cards();
   }
   else
   {
      if (action == MENU_ACTION_LEFT)
         focus--;
      else if (action == MENU_ACTION_RIGHT)
         focus++;
      else if (action == MENU_ACTION_DOWN && focus < count)
         focus += 3;
      else if (action == MENU_ACTION_UP)
         focus -= 3;
      home_view.focus = MAX(0, MIN(focus, home_view.held >= 0 ? count - 1 : count + 1));
   }
   home_publish();
}

static void home_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   const struct home_placement_view *view = (const struct home_placement_view*)
         retro_triple_buffer_front(&home_exchange);
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h), gap = MAX(2, bar / 10);
   int cw = w / 3, ch = (h - 3 * bar) / 3;
   int size = MAX(1, MIN(bar / 2, cw / 11));
   int i;
   if (cw <= 4 * gap || ch <= 4 * gap)
      return;
   label(ctx, dims, w/2, bar + bar/2, MIN(size, MAX(1, w/29)),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_MOVE_HINT), 0xffd0e0e9);
   for (i = 0; i < view->count; i++)
   {
      char key = view->keys[i];
      const menu_home_card_t *card = &view->cards[menu_home_slot(key)];
      bool visible = home_card_visible(view, key);
      int x = i % 3 * cw, y = 2 * bar + i / 3 * ch;
      uint32_t color = visible ? 0xff000000u | card->color : 0xff526471;
      rect(ctx, dims, x + gap, y + gap, cw - 2*gap, ch - 2*gap,
            i == view->focus ? 0xff48d8cc : i == view->held ? 0xffffffff : 0xff354f61);
      rect(ctx, dims, x + 2*gap, y + 2*gap, cw - 4*gap, ch - 4*gap,
            i == view->held ? 0xff216859 : visible ? 0xff203a4c : 0xff142732);
      rect(ctx, dims, x + 2*gap, y + 2*gap, gap, ch - 4*gap, color);
      label(ctx, dims, x + cw/2, y + ch/3, size,
            msg_hash_to_str(card->label), visible ? 0xffffffff : 0xff92a5af);
      label(ctx, dims, x + cw/2, y + ch*2/3, size,
            msg_hash_to_str(visible ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF),
            visible ? 0xff48d8cc : 0xff92a5af);
   }
   if (view->dragging && view->held >= 0)
   {
      int x = MAX(cw/2, MIN(view->x, w - cw/2));
      int y = MAX(2*bar + ch/4, MIN(view->y, h - bar - ch/4));
      unsigned slot = menu_home_slot(view->keys[view->held]);
      rect(ctx, dims, x-cw/2, y-ch/4, cw, ch/2, 0xff48d8cc);
      rect(ctx, dims, x-cw/2+gap, y-ch/4+gap, cw-2*gap, ch/2-2*gap, 0xff216859);
      label(ctx, dims, x, y, size, msg_hash_to_str(view->cards[slot].label), 0xffffffff);
   }
   for (i = 0; i < 2; i++)
   {
      bool selected = view->focus == view->count + i;
      rect(ctx, dims, i*w/2, h-bar, w/2, bar, selected ? 0xff216859 : 0xff354f61);
      label(ctx, dims, (1+2*i)*w/4, h-bar/2, size, msg_hash_to_str(i ? MSG_WIDGET_APPLY : MSG_RESET),
            selected ? 0xff48d8cc : 0xffffffff);
   }
}
