/* The input thread owns geometry. The viewer publishes the positioned
 * buttons with its normal frame, and the toolbar reads a compact summary. */
static gfx_media_rect_t image_base[8];
static unsigned image_slots[8], image_count, image_focus;
static int image_width, image_height, image_dx, image_dy;
static bool image_moving, image_nudge;
static retro_atomic_int_t image_summary;

bool menu_image_placement_active(void)
{
   return retro_atomic_load_acquire_int(&widget_anchor) == WIDGET_IMAGE_TARGET;
}

static unsigned image_scale(unsigned value)
{
   unsigned scale = (value >> 18) & 63;
   return scale ? scale : 20;
}

static void image_publish(void)
{
   unsigned value = image_values[image_slots[image_focus]];
   retro_atomic_store_release_int(&image_summary, image_focus | (image_nudge << 13) | (image_scale(value) << 4)
         | ((image_values[8] & 3) << 10) | ((!!(value & MEDIA_SLOT_HIDDEN)) << 12));
}

/* Two bits per logical slot, independent of optional viewer actions.
 * Keep the original rectangle for position and scale calculations. */
enum image_button_shape
{
   IMAGE_WIDE, IMAGE_ROUNDED, IMAGE_SQUARE, IMAGE_CIRCLE
};

static unsigned image_shape(unsigned shapes, unsigned slot)
{
   return (shapes >> (2 * slot)) & 3;
}

static void image_shape_rect(gfx_media_rect_t *r, unsigned shape)
{
   if (shape && r->w > r->h)
   {
      r->x += (r->w - r->h) / 2;
      r->w = r->h;
   }
}

void menu_image_placement_layout(gfx_media_controls_t *c, int w, int h)
{
   gfx_media_layout_t *layout = &c->layout;
   bool editing = menu_image_placement_active();
   const unsigned *values = editing ? image_values : config_get_ptr()->uints.ozone_image_layout;
   unsigned i, end = layout->button_count - !!c->target.shaders;
   image_width = w;
   image_height = h;
   image_count = MIN(8u, layout->button_count);
   layout->image_hidden_bars = values[8] & 3;
   layout->image_hidden_buttons = 0;
   if (image_focus >= image_count)
      image_focus = 0;
   for (i = 0; i < image_count; i++)
   {
      /* Optional spread and shader actions follow the page controls. */
      unsigned slot = i == end ? 7 : c->target.spread && i + 1 == end ? 6 : i;
      unsigned value = values[slot];
      unsigned shape = image_shape(values[9], slot);
      image_slots[i] = slot;
      image_base[i] = layout->buttons[i];
      if (value)
      {
         layout->custom = true;
         if (editing && (value & MEDIA_SLOT_HIDDEN))
            layout->image_hidden_buttons |= 1u << i;
         gfx_media_place(&layout->buttons[i], editing ? value & ~MEDIA_SLOT_HIDDEN : value, w, h);
      }
      image_shape_rect(&layout->buttons[i], shape);
      layout->button_style[i] = shape == IMAGE_CIRCLE ? 10 << 8
            : shape == IMAGE_ROUNDED ? 5 << 8 : 0;
   }
   if (editing && image_count)
   {
      layout->image_selected = image_focus + 1;
      image_publish();
   }
}

void menu_image_placement_open(void)
{
   settings_t *settings = config_get_ptr();
   if (!image_count || settings->bools.kiosk_mode_enable)
      return;
   memcpy(image_values, settings->uints.ozone_image_layout, sizeof(image_values));
   image_focus = 0;
   image_moving = image_nudge = false;
   image_publish();
   widget_history_begin(WIDGET_IMAGE_TARGET);
}

/* Store the origin relative to the available travel, using the same
 * normalized position and 5% size units as the playback editor. */
static void image_position(int x, int y, int scale, int top)
{
   unsigned *value = &image_values[image_slots[image_focus]];
   gfx_media_rect_t r = image_base[image_focus];
   unsigned packed = (scale << 18) | (scale << 24);
   int dx, dy;
   gfx_media_place(&r, packed, image_width, image_height);
   dx = MAX(1, image_width - r.w);
   dy = MAX(1, image_height - r.h);
   x = MIN(dx, MAX(0, x - r.w/2));
   y = MIN(dy, MAX(top, y - r.h/2));
   *value = (*value & MEDIA_SLOT_HIDDEN) | packed
         | ((x * 511 + dx/2) / dx) | (((y * 511 + dy/2) / dy) << 9);
}

static void image_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos)
{
   settings_t *settings = config_get_ptr();
   int bar = MAX(12, h/16), top = h/10, bottom = top + bar*2;
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   unsigned *value = &image_values[image_slots[image_focus]];
   int scale = image_scale(*value);
   gfx_media_rect_t r = image_base[image_focus];
   gfx_media_place(&r, *value & ~MEDIA_SLOT_HIDDEN, image_width, image_height);
   if (settings->bools.kiosk_mode_enable || !image_count || w < 8)
      action = MENU_ACTION_CANCEL;
   else if (widget_latched)
   {
      widget_latched = down;
      if (down)
         return;
   }
   if (action != MENU_ACTION_CANCEL && down)
   {
      if (widget_dragging)
      {
         if (image_moving)
         {
            image_position(x + image_dx, y + image_dy, scale, bottom);
            image_publish();
         }
         return;
      }
      widget_dragging = true;
      image_nudge = false;
      if (x < 0 || x >= w || y < top)
         return;
      if (y < top + bar)
         action = x < w/4 ? MENU_ACTION_CANCEL : x < w/2 ? MENU_ACTION_SCROLL_UP
               : x < 3*w/4 ? MENU_ACTION_SCROLL_DOWN : MENU_ACTION_OK;
      else if (y < bottom)
      {
         static const enum menu_action buttons[] = {
            MENU_ACTION_LEFT, MENU_ACTION_RIGHT, MENU_ACTION_SCAN,
            MENU_ACTION_INFO, MENU_ACTION_SEARCH, MENU_ACTION_SCROLL_END, MENU_ACTION_START
         };
         action = buttons[x * 7 / w];
      }
      else
      {
         int i;
         for (i = (int)image_count - 1; i >= 0; i--)
         {
            r = image_base[i];
            gfx_media_place(&r, image_values[image_slots[i]] & ~MEDIA_SLOT_HIDDEN,
                  image_width, image_height);
            image_shape_rect(&r, image_shape(image_values[9], image_slots[i]));
            if (x >= r.x && x < r.x+r.w && y >= r.y && y < r.y+r.h)
            {
               image_focus = i;
               image_dx = r.x + r.w/2 - x;
               image_dy = r.y + r.h/2 - y;
               image_moving = true;
               image_publish();
               break;
            }
         }
         return;
      }
   }
   else if (widget_dragging && action != MENU_ACTION_CANCEL)
   {
      if (image_moving)
         widget_history_record(WIDGET_IMAGE_TARGET);
      widget_dragging = image_moving = false;
      return;
   }
   if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK)
   {
      if (action == MENU_ACTION_OK && memcmp(settings->uints.ozone_image_layout,
               image_values, sizeof(image_values)))
      {
         memcpy(settings->uints.ozone_image_layout, image_values, sizeof(image_values));
         settings->flags |= SETTINGS_FLG_MODIFIED;
      }
      retro_atomic_store_release_int(&widget_anchor, 0);
      widget_dragging = image_moving = false;
      color_grid.closing = settings_redraw = true;
      return;
   }
   if (action == MENU_ACTION_SCROLL_HOME)
      image_nudge = !image_nudge;
   else if (image_nudge && (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN
         || action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT))
   {
      int step = MAX(1, h/80);
      int dx = action == MENU_ACTION_LEFT ? -step : action == MENU_ACTION_RIGHT ? step : 0;
      int dy = action == MENU_ACTION_UP ? -step : action == MENU_ACTION_DOWN ? step : 0;
      image_position(r.x+r.w/2+dx, r.y+r.h/2+dy, scale, bottom);
      widget_history_record(WIDGET_IMAGE_TARGET);
   }
   else if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN)
      widget_history_step(WIDGET_IMAGE_TARGET, action == MENU_ACTION_SCROLL_DOWN);
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      image_focus = (image_focus + (action == MENU_ACTION_UP ? image_count-1 : 1)) % image_count;
   else
   {
      if (action == MENU_ACTION_START)
         memset(image_values, 0, sizeof(image_values));
      else if (action == MENU_ACTION_SCROLL_END)
      {
         unsigned slot = image_slots[image_focus];
         unsigned shape = image_shape(image_values[9], slot);
         image_values[9] ^= (shape ^ ((shape + 1) & 3)) << (2 * slot);
      }
      else if (action == MENU_ACTION_SCAN)
         *value ^= MEDIA_SLOT_HIDDEN;
      else if (action == MENU_ACTION_INFO || action == MENU_ACTION_SEARCH)
         image_values[8] ^= action == MENU_ACTION_INFO ? 1 : 2;
      else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         scale += action == MENU_ACTION_LEFT ? -2 : 2;
         image_position(r.x+r.w/2, r.y+r.h/2, MAX(10, MIN(40, scale)), bottom);
      }
      else
         return;
      widget_history_record(WIDGET_IMAGE_TARGET);
   }
   image_publish();
}

static void image_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   int snapshot = retro_atomic_load_acquire_int(&image_summary);
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = MAX(12, h/16), y = h/10 + bar, i;
   int size = MAX(1, MIN(bar*4/9, w/78));
   char text[96];
   rect(ctx, dims, 0, y, w, bar, 0xff203a4c);
   for (i = 0; i < 7; i++)
   {
      bool off = (snapshot & (1 << (i == 2 ? 12 : i == 3 ? 10 : 11))) != 0;
      const char *state = msg_hash_to_str(off ? MENU_ENUM_LABEL_VALUE_OFF : MENU_ENUM_LABEL_VALUE_ON);
      if (i < 2 && (snapshot & (1 << 13)))
         strlcpy(text, i ? "^  v" : "<  >", sizeof(text));
      else if (i < 2)
         snprintf(text, sizeof(text), "%s %d%%", i ? "+" : "-", ((snapshot >> 4) & 63)*5);
      else if (i == 2)
         snprintf(text, sizeof(text), "%s %d  %s", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_IMAGE_BUTTON),
               (snapshot & 15)+1, state);
      else if (i < 5)
         snprintf(text, sizeof(text), "%s  %s", msg_hash_to_str(i == 3
               ? MENU_ENUM_LABEL_VALUE_OZONE_IMAGE_HEADER : MENU_ENUM_LABEL_VALUE_OZONE_IMAGE_FOOTER), state);
      else if (i == 5)
         snprintf(text, sizeof(text), "%s (R3)", msg_hash_to_str(MSG_OVERLAY_EDIT_SHAPE));
      else
         strlcpy(text, msg_hash_to_str(MSG_RESET), sizeof(text));
      label(ctx, dims, w*(2*i+1)/14, y+bar/2, size, text,
            i == 2 ? 0xff48d8cc : i > 2 && i < 5 && off ? 0xff92a5af : 0xffffffff);
   }
}
