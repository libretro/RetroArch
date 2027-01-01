/* Only the menu thread owns the gesture. Publish each complete rectangle
 * as one word so a render frame never reads half of a drag. */
#define MEDIA_EDIT_CLEAR (1 << 27)
#define MEDIA_EDIT_ACTIVE (1 << 16)
#define MEDIA_EDIT_DRAG   (1 << 17)
#define MEDIA_EDIT_SNAP   (1 << 18)
#define MEDIA_EDIT_SLOT_MASK (MEDIA_SLOT_LIMIT - 1)
#define MEDIA_EDIT_PROPERTY(p) ((p) << 19)
#define MEDIA_EDIT_PROP_MASK MEDIA_EDIT_PROPERTY(31)
#define MEDIA_EDIT_SLOT(v) ((v) & MEDIA_EDIT_SLOT_MASK)
#define MEDIA_EDIT_PROP(v) (((v) >> 19) & 31)
#define MEDIA_HISTORY_SIZE 32
#define MEDIA_PAGE_SIZE 32
struct media_element
{
   retro_atomic_int_t placement, appearance, binding, group;
   gfx_media_rect_t rect;
   unsigned original;
   gfx_media_shortcut_t history[MEDIA_HISTORY_SIZE];
};

/* Pages stay at stable addresses until menu teardown. Publish the new
 * length only after installing the page so drawing can continue. */
static struct media_element media_inline[MEDIA_SLOT_COUNT];
static struct media_element *media_pages[MEDIA_SLOT_LIMIT / MEDIA_PAGE_SIZE];
static retro_atomic_int_t media_extra_count;
static gfx_media_extra_buffer_t media_preview_buffer;
static gfx_media_shortcut_t *media_preview;
static unsigned media_preview_capacity;
static retro_atomic_int_t media_edit_view, media_edit_style;
static bool media_right_held, media_delete_held;
static struct
{
   int x, y;
   bool resizing;
   int64_t hold_start;
} media_gesture;

static int media_slot_count(void)
{
   return MEDIA_SLOT_COUNT + retro_atomic_load_acquire_int(&media_extra_count);
}

static struct media_element *media_element(int slot)
{
   if (slot < MEDIA_SLOT_COUNT)
      return &media_inline[slot];
   slot -= MEDIA_SLOT_COUNT;
   return &media_pages[slot / MEDIA_PAGE_SIZE][slot % MEDIA_PAGE_SIZE];
}

static bool media_ensure_slot(int slot)
{
   int i;
   unsigned count;
   if (slot < 0)
      return false;
   if (slot < media_slot_count())
      return true;
   if (slot >= MEDIA_SLOT_LIMIT)
      return false;
   count = slot + 1 - MEDIA_SLOT_COUNT;
   if (count > media_preview_capacity)
   {
      gfx_media_shortcut_t *items = (gfx_media_shortcut_t*)
            realloc(media_preview, count * sizeof(*items));
      if (!items)
         return false;
      media_preview = items;
      media_preview_capacity = count;
   }
   for (i = media_slot_count(); i <= slot; i++)
   {
      struct media_element **page = &media_pages[(i-MEDIA_SLOT_COUNT) / MEDIA_PAGE_SIZE];
      if (!*page)
      {
         *page = (struct media_element*)calloc(MEDIA_PAGE_SIZE, sizeof(**page));
         if (!*page)
            return false;
      }
   }
   retro_atomic_store_release_int(&media_extra_count, count);
   return true;
}

static void media_edit_free(void)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(media_pages); i++)
   {
      free(media_pages[i]);
      media_pages[i] = NULL;
   }
   free(media_preview_buffer.data);
   memset(&media_preview_buffer, 0, sizeof(media_preview_buffer));
   free(media_preview);
   media_preview = NULL;
   media_preview_capacity = 0;
   retro_atomic_store_release_int(&media_extra_count, 0);
}

static bool media_grouped(int slot)
{
   return retro_atomic_load_acquire_int(&media_element(slot)->group) != 0;
}

static unsigned media_edit_binding(int slot)
{
   return retro_atomic_load_acquire_int(&media_element(slot)->binding);
}

static unsigned media_edit_get(int i)
{
   return retro_atomic_load_acquire_int(&media_element(i)->placement);
}

static gfx_media_shortcut_t media_read_element(int i)
{
   gfx_media_shortcut_t item;
   item.placement = media_edit_get(i);
   item.appearance = retro_atomic_load_acquire_int(&media_element(i)->appearance);
   item.binding = media_edit_binding(i);
   return item;
}

static void media_write_element(int i, const gfx_media_shortcut_t *item)
{
   struct media_element *element = media_element(i);
   retro_atomic_store_release_int(&element->placement, item ? item->placement : 0);
   retro_atomic_store_release_int(&element->appearance, item ? item->appearance : 0);
   retro_atomic_store_release_int(&element->binding, item ? item->binding : 0);
}

static bool media_edit_target(gfx_media_target_t *target)
{
   int i;
   bool changed;
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
   {
      target->placement[i] = media_edit_get(i);
      target->appearance[i] = retro_atomic_load_acquire_int(&media_element(i)->appearance);
   }
   target->extra_count = media_slot_count() - MEDIA_SLOT_COUNT;
   target->extra = media_preview;
   target->extra_buffer = &media_preview_buffer;
   changed = target->extra_count != media_demo.target.extra_count;
   for (i = 0; i < (int)target->extra_count; i++)
   {
      gfx_media_shortcut_t item = media_read_element(MEDIA_SLOT_COUNT+i);
      if (!changed && memcmp(&item, &media_preview[i], sizeof(item)))
         changed = true;
      media_preview[i] = item;
   }
   target->style = retro_atomic_load_acquire_int(&media_edit_style);
   for (i = 0; i < MEDIA_SHORTCUTS; i++)
      target->shortcut[i] = media_edit_binding(MEDIA_SLOT_SHORTCUT+i);
   return changed;
}

static bool media_edit_open(settings_t *s)
{
   int i;
   if (s && (s->media_extra_count > MEDIA_SLOT_LIMIT - MEDIA_SLOT_COUNT ||
         !media_ensure_slot(MEDIA_SLOT_COUNT - 1 + (int)s->media_extra_count)))
      return false;
   for (i = MEDIA_SLOT_COUNT; i < media_slot_count(); i++)
      media_write_element(i, s && (unsigned)(i-MEDIA_SLOT_COUNT) < s->media_extra_count ?
            &s->media_extra[i-MEDIA_SLOT_COUNT] : NULL);
   if (s)
      retro_atomic_store_release_int(&media_extra_count, s->media_extra_count);
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
   {
      retro_atomic_store_release_int(&media_element(i)->placement, s ? s->uints.media_control_layout[i] & 0x7fffffff : 0);
      retro_atomic_store_release_int(&media_element(i)->appearance, s ? s->uints.media_control_appearance[i] & MEDIA_APPEARANCE_MASK : 0);
   }
   for (i = 0; i < MEDIA_SHORTCUTS; i++)
   {
      unsigned binding = s ? s->uints.media_control_shortcut[i] : 0;
      if ((binding & 15) >= MEDIA_SLOT_TIMELINE || (binding >> 4) > 600)
         binding = 0;
      retro_atomic_store_release_int(&media_element(MEDIA_SLOT_SHORTCUT+i)->binding, binding);
   }
   for (i = 0; i < media_slot_count(); i++)
      retro_atomic_store_release_int(&media_element(i)->group, 0);
   media_right_held = media_delete_held = true;
   retro_atomic_store_release_int(&media_edit_style, s ? s->uints.media_control_style & 0xffff : 0);
   retro_atomic_store_release_int(&media_edit_view, MEDIA_EDIT_SNAP);
   return true;
}

static void media_edit_reset(void)
{
   media_edit_open(NULL);
}

static bool media_edit_apply(settings_t *s)
{
   unsigned style = retro_atomic_load_acquire_int(&media_edit_style);
   unsigned count = media_slot_count() - MEDIA_SLOT_COUNT;
   int i;
   while (count && !media_edit_get(MEDIA_SLOT_COUNT+count-1))
      count--;
   for (i = 0; i < (int)count; i++)
      media_preview[i] = media_read_element(MEDIA_SLOT_COUNT+i);
   if (count != s->media_extra_count || (count &&
         memcmp(s->media_extra, media_preview, count * sizeof(*media_preview))))
   {
      gfx_media_shortcut_t *items = NULL;
      if (count)
      {
         items = (gfx_media_shortcut_t*)malloc(count * sizeof(*items));
         if (!items)
            return false;
         memcpy(items, media_preview, count * sizeof(*items));
      }
      free(s->media_extra);
      s->media_extra = items;
      s->media_extra_count = count;
      s->flags |= SETTINGS_FLG_MODIFIED;
   }
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
   {
      unsigned value = media_edit_get(i);
      unsigned look = retro_atomic_load_acquire_int(&media_element(i)->appearance);
      if (s->uints.media_control_appearance[i] != look)
      {
         s->uints.media_control_appearance[i] = look;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (s->uints.media_control_layout[i] != value)
      {
         s->uints.media_control_layout[i] = value;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
   }
   for (i = 0; i < MEDIA_SHORTCUTS; i++)
   {
      unsigned binding = media_edit_binding(MEDIA_SLOT_SHORTCUT+i);
      if (s->uints.media_control_shortcut[i] != binding)
      {
         s->uints.media_control_shortcut[i] = binding;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
   }
   if (s->uints.media_control_style != style)
   {
      s->uints.media_control_style = style;
      s->flags |= SETTINGS_FLG_MODIFIED;
   }
   return true;
}

static gfx_media_rect_t media_edit_rect(const gfx_media_layout_t *l,
      int slot, unsigned value, int w, int h)
{
   gfx_media_rect_t r;
   if (slot == MEDIA_SLOT_CLOCK)
      r = l->clock;
   else if (slot == MEDIA_SLOT_TRACK)
   {
      r = l->track;
      if (!value)
         r.w = 0;
   }
   else if (slot == MEDIA_SLOT_TIMELINE)
      r = l->timeline;
   else if (slot >= MEDIA_SLOT_SHORTCUT)
   {
      r.w = value ? MIN(3*l->unit, (w-l->unit)/7) : 0;
      r.h = l->unit;
      r.x = (w-r.w)/2;
      r.y = (h-r.h)/2;
   }
   else if (slot >= MEDIA_SLOT_AUDIO)
   {
      /* Optional actions are only offered by some playback providers. */
      r = l->buttons[0];
      r.x = (slot - MEDIA_SLOT_AUDIO + 1) * w / 4 - r.w / 2;
      r.y = l->top ? l->panel.y + l->panel.h + l->unit/3 : l->panel.y - l->unit*4/3;
      if (!value)
         r.w = 0;
   }
   else
      r = l->buttons[slot];
   if (slot < MEDIA_SLOT_TIMELINE || slot >= MEDIA_SLOT_SHORTCUT)
      gfx_media_place_button(&r, value, w, h,
            retro_atomic_load_acquire_int(&media_element(slot)->appearance));
   else
      gfx_media_place(&r, value, w, h);
   return r;
}

static int media_edit_axis(int p, int range)
{
   return range <= 0 ? 256 : (MAX(0, MIN(range, p)) * 511 + range/2) / range;
}

static unsigned media_edit_pack(gfx_media_rect_t r, unsigned old, int w, int h)
{
   unsigned size = old & 0x3ffc0000;
   if (!size)
      size = (20 << 18) | (20 << 24);
   return size | media_edit_axis(r.x, w-r.w) | (media_edit_axis(r.y, h-r.h) << 9);
}

static void media_edit_move(int state, int x, int y, int w, int h)
{
   int i, slot = MEDIA_EDIT_SLOT(state);
   bool grouped = media_grouped(slot);
   int dx = x - media_gesture.x, dy = y - media_gesture.y;
   gfx_media_rect_t anchor = media_element(slot)->rect;
   if (media_gesture.resizing)
   {
      unsigned value = media_element(slot)->original;
      int sx = (value >> 18) & 63;
      int sy = (value >> 24) & 63;
      int width = MAX(6, MIN(w-anchor.x, anchor.w+dx));
      int height = MAX(6, MIN(h-anchor.y, anchor.h+dy));
      sx = ((sx ? sx : 20)*width + anchor.w/2) / anchor.w;
      sy = ((sy ? sy : 20)*height + anchor.h/2) / anchor.h;
      value = (MIN(63, MAX(2, sx)) << 18) | (MIN(63, MAX(2, sy)) << 24);
      anchor.w = width;
      anchor.h = height;
      retro_atomic_store_release_int(&media_element(slot)->placement, media_edit_pack(anchor, value, w, h));
      return;
   }
   if (state & MEDIA_EDIT_SNAP)
   {
      int grid = MAX(2, MIN(w,h)/96);
      dx = ((anchor.x + dx + grid/2) / grid) * grid - anchor.x;
      dy = ((anchor.y + dy + grid/2) / grid) * grid - anchor.y;
   }
   for (i = 0; i < media_slot_count(); i++)
   {
      gfx_media_rect_t r = media_element(i)->rect;
      if (!(grouped ? media_grouped(i) : slot == i) || !r.w)
         continue;
      dx = MAX(-r.x, MIN(dx, w-r.x-r.w));
      dy = MAX(-r.y, MIN(dy, h-r.y-r.h));
   }
   for (i = 0; i < media_slot_count(); i++)
   {
      gfx_media_rect_t r = media_element(i)->rect;
      if (!(grouped ? media_grouped(i) : slot == i) || !r.w)
         continue;
      r.x += dx;
      r.y += dy;
      retro_atomic_store_release_int(&media_element(i)->placement,
            media_edit_pack(r, media_element(i)->original, w, h));
   }
}

enum media_property
{
   MP_WIDTH, MP_HEIGHT, MP_X, MP_Y, MP_GROUP, MP_SNAP, MP_SHAPE, MP_ICON, MP_COLOR,
   MP_OPACITY, MP_RADIUS, MP_PANEL, MP_ALL_COLOR, MP_ALL_OPACITY, MP_ALL_RADIUS,
   MP_RESET, MP_ACTION, MP_INTERVAL, MP_COUNT
};

#define MEDIA_EDIT_SLIDER (1 << 24)
#define MEDIA_EDIT_TRACK (1 << 25)
#define MEDIA_EDIT_POPUP (1 << 28)
#define MEDIA_EDIT_CHOICE(v) (((v) >> 29) & 3)
#define MEDIA_EDIT_CLOSE(v) ((v) & ~((7 << 28) | MEDIA_EDIT_SLIDER | MEDIA_EDIT_TRACK))
static retro_atomic_int_t media_popup_pos;

static int media_edit_spare(void)
{
   int i;
   for (i = MEDIA_SLOT_SHORTCUT; i < media_slot_count(); i++)
      if (!media_edit_get(i))
         return i;
   for (i = MEDIA_SLOT_SHORTCUT; i < media_slot_count(); i++)
      if (media_edit_get(i) & MEDIA_SLOT_HIDDEN)
         return i;
   return i < MEDIA_SLOT_LIMIT ? i : -1;
}

static bool media_edit_can_duplicate(int slot)
{
   return (slot < MEDIA_SLOT_TIMELINE || (slot >= MEDIA_SLOT_SHORTCUT && media_edit_get(slot)))
         && !(media_edit_get(slot) & MEDIA_SLOT_HIDDEN) && media_edit_spare() >= 0;
}

static bool media_popup_add(int slot)
{
   return slot >= MEDIA_SLOT_SHORTCUT &&
         (!media_edit_get(slot) || (media_edit_get(slot) & MEDIA_SLOT_HIDDEN));
}

static gfx_media_rect_t media_popup_box(int w, int h, int row, int slot)
{
   unsigned pos = retro_atomic_load_acquire_int(&media_popup_pos);
   gfx_media_rect_t r;
   r.w = 6*media_column_width(w, row);
   r.h = (media_popup_add(slot) ? 1 : (slot == MEDIA_SLOT_TIMELINE || media_edit_can_duplicate(slot)) ? 4 : 3)*row;
   r.x = MAX(0, MIN(w-r.w, (int)VIDEO_POS_X(pos)));
   r.y = MAX(overlay_canvas_bar(h), MIN(h-r.h, (int)VIDEO_POS_Y(pos)));
   return r;
}

/* Slider choices live in the timeline appearance slot, so a change
 * participates in the same Apply, Reset and history as placement. */
static unsigned media_slider_style(int state)
{
   unsigned look = retro_atomic_load_acquire_int(&media_element(MEDIA_SLOT_TIMELINE)->appearance);
   if (state & MEDIA_EDIT_SLIDER)
   {
      unsigned shift = state & MEDIA_EDIT_TRACK ? 14 : 12;
      look = (look & ~(3u << shift)) | ((unsigned)MEDIA_EDIT_CHOICE(state) << shift);
   }
   return look;
}

static int media_slider_open(int state)
{
   unsigned look = media_slider_style(0);
   return (MEDIA_EDIT_CLOSE(state) & ~(MEDIA_EDIT_SLOT_MASK | MEDIA_EDIT_DRAG |
            MEDIA_EDIT_CLEAR | MEDIA_EDIT_PROP_MASK)) | MEDIA_SLOT_TIMELINE |
         MEDIA_EDIT_ACTIVE | MEDIA_EDIT_POPUP | MEDIA_EDIT_SLIDER | (MEDIA_SHAPE(look) << 29);
}

static gfx_media_rect_t media_slider_box(int w, int h, int row)
{
   gfx_media_rect_t r;
   row = MAX(1, MIN(row, (h - overlay_canvas_bar(h)) / 5));
   r.w = MAX(2, MIN(w, row * 12));
   r.h = row * 5;
   r.x = (w - r.w) / 2;
   r.y = MAX(overlay_canvas_bar(h), (h - r.h) / 2);
   return r;
}

static void media_slider_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_label_t label, int state, int row, menu_grid_span_t blend)
{
   static const enum msg_hash_enums names[2][5] = {
      { MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER_THUMB, MSG_MEDIA_LAYOUT_DEFAULT,
        MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_ROUNDED, MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_SQUARE,
        MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_CIRCLE },
      { MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER_TRACK, MSG_MEDIA_LAYOUT_DEFAULT,
        MENU_ENUM_LABEL_VALUE_OZONE_GRID_SLIDER_THIN, MENU_ENUM_LABEL_VALUE_GRID_TRACK_ROUNDED,
        MENU_ENUM_LABEL_VALUE_GRID_TRACK_SQUARE }
   };
   gfx_media_rect_t r = media_slider_box(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), row);
   int col, i, width = r.w / 2;
   unsigned style = media_slider_style(state);
   row = r.h / 5;
   for (col = 0; col < 2; col++)
   {
      int x = r.x + col * width;
      int choice = col ? MEDIA_ICON_STYLE(style) : MEDIA_SHAPE(style);
      bool focus = col == !!(state & MEDIA_EDIT_TRACK);
      for (i = 0; i < 5; i++)
      {
         int y = r.y + i * row;
         bool selected = i == choice + 1;
         rect(ctx, dims, x, y, width, row, selected ?
               (focus ? 0xff216859 : 0xff354956) : 0xff20303e);
         label(ctx, dims, x + width/2, y + row/2, media_label_height(MIN(3*row/4, width/9), blend),
               msg_hash_to_str(names[col][i]), !i && focus ? 0xff48d8cc : 0xffffffff);
      }
   }
}

static void media_slider_input(int state, enum menu_action action,
      int w, int h, int row, int x, int y, bool down, bool right)
{
   unsigned look = media_slider_style(0);
   int choice = MEDIA_EDIT_CHOICE(state);
   if (right)
      action = MENU_ACTION_CANCEL;
   else if (down && !widget_latched)
   {
      gfx_media_rect_t r = media_slider_box(w, h, row);
      row = r.h / 5;
      if (x < r.x || x >= r.x+r.w || y < r.y+row || y >= r.y+r.h)
         action = MENU_ACTION_CANCEL;
      else
      {
         state &= ~MEDIA_EDIT_TRACK;
         if (x >= r.x+r.w/2)
            state |= MEDIA_EDIT_TRACK;
         choice = (y-r.y)/row - 1;
         action = MENU_ACTION_OK;
      }
   }
   widget_latched = down;
   if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      state ^= MEDIA_EDIT_TRACK;
      choice = state & MEDIA_EDIT_TRACK ? MEDIA_ICON_STYLE(look) : MEDIA_SHAPE(look);
   }
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      choice = (choice + (action == MENU_ACTION_UP ? 3 : 1)) % 4;
   state = (state & ~(3 << 29)) | (choice << 29);
   if (action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL)
   {
      if (action == MENU_ACTION_OK)
         retro_atomic_store_release_int(&media_element(MEDIA_SLOT_TIMELINE)->appearance,
               media_slider_style(state));
      state = MEDIA_EDIT_CLOSE(state);
   }
   retro_atomic_store_release_int(&media_edit_view, state);
}

static void media_popup_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_label_t label, int state, int row, menu_grid_span_t blend)
{
   static const enum msg_hash_enums names[] = { MSG_MEDIA_LAYOUT_EDIT_ITEM,
      MSG_MEDIA_LAYOUT_DUPLICATE, MSG_RESET, MSG_OVERLAY_EDIT_REMOVE };
   gfx_media_rect_t r = media_popup_box(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims),
         row, MEDIA_EDIT_SLOT(state));
   int i;
   for (i = 0; i < r.h/row; i++)
   {
      int item = i && r.h == 3*row ? i+1 : i;
      bool selected = i == MEDIA_EDIT_CHOICE(state);
      rect(ctx, dims, r.x, r.y+i*row, r.w, row,
            selected ? 0xff48d8cc : 0xff1d384b);
      label(ctx, dims, r.x+r.w/2, r.y+i*row+row/2, media_label_height(row/3, blend),
            msg_hash_to_str(r.h == row ? MSG_MEDIA_LAYOUT_ADD :
                  item == 1 && MEDIA_EDIT_SLOT(state) == MEDIA_SLOT_TIMELINE
                  ? MSG_OVERLAY_EDIT_SHAPE : names[item]), selected ? 0xff10212b : 0xffffffff);
   }
}

/* Match the overlay canvas: the menu keyboard poll maps Delete to Y.
 * A right press also generates Cancel, which belongs to this popup. */
static bool media_edit_context(enum menu_action *action, int w, int h,
      unsigned pos, int row, bool down, bool right_down, bool delete_down,
      bool inside, int *focus, int state, gfx_media_layout_t *base)
{
   bool right = right_down && !media_right_held;
   bool remove = delete_down && !media_delete_held;
   int slot = MEDIA_EDIT_SLOT(state);
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   int choice = MEDIA_EDIT_CHOICE(state);
   int item = -1;
   media_right_held = right_down;
   media_delete_held = delete_down;
   if (right_down && *action == MENU_ACTION_CANCEL)
      *action = MENU_ACTION_NOOP;
   if (right && !(state & MEDIA_EDIT_DRAG))
   {
      int i, hit = -1;
      if (inside && (state & MEDIA_EDIT_ACTIVE) && !(state & MEDIA_EDIT_POPUP)
            && !(media_edit_get(slot) & MEDIA_SLOT_HIDDEN))
         hit = slot;
      else if (!inside && y >= overlay_canvas_bar(h) &&
            gfx_media_preview_layout(base, w, h, media_demo.scale_percent, media_demo.layout.top))
      {
         for (i = 0; i < media_slot_count(); i++)
         {
            gfx_media_rect_t r = media_edit_rect(base, i, media_edit_get(i), w, h);
            if (x >= r.x && x < r.x+r.w && y >= r.y && y < r.y+r.h &&
                  (hit < 0 || i < MEDIA_SLOT_TIMELINE || i >= MEDIA_SLOT_SHORTCUT))
               hit = i;
         }
         if (hit < 0 && x >= 0 && x < w && y < h)
            hit = media_edit_spare();
      }
      state = MEDIA_EDIT_CLOSE(state);
      if (hit >= 0 && media_ensure_slot(hit))
      {
         gfx_media_controls_cancel_pointer(&media_demo);
         media_demo.row_focus = false;
         state = (state & ~(MEDIA_EDIT_SLOT_MASK | MEDIA_EDIT_PROP_MASK)) | hit | MEDIA_EDIT_POPUP | MEDIA_EDIT_ACTIVE;
         retro_atomic_store_release_int(&media_popup_pos, pos);
         *focus = 0;
      }
      retro_atomic_store_release_int(&media_edit_view, state);
      return true;
   }
   if (remove && (state & MEDIA_EDIT_ACTIVE) && !media_popup_add(slot)
         && *action != MENU_ACTION_CANCEL)
      item = 3;
   else if (state & MEDIA_EDIT_POPUP)
   {
      gfx_media_rect_t r = media_popup_box(w, h, row, slot);
      int rows = r.h/row;
      bool tap = down && !widget_latched;
      widget_latched = down;
      if (tap)
      {
         if (x < r.x || x >= r.x+r.w || y < r.y || y >= r.y+r.h)
            *action = MENU_ACTION_CANCEL;
         else
         {
            choice = (y-r.y)/row;
            *action = MENU_ACTION_OK;
         }
      }
      if (*action == MENU_ACTION_UP || *action == MENU_ACTION_DOWN)
         choice = (choice + (*action == MENU_ACTION_UP ? rows-1 : 1)) % rows;
      if (*action == MENU_ACTION_OK)
         item = rows == 1 ? 4 : choice && rows == 3 ? choice+1 : choice;
      else
      {
         state = MEDIA_EDIT_CLOSE(state);
         if (*action != MENU_ACTION_CANCEL)
            state |= MEDIA_EDIT_POPUP | (choice << 29);
         retro_atomic_store_release_int(&media_edit_view, state);
         return true;
      }
   }
   else
      return false;
   state = MEDIA_EDIT_CLOSE(state) & ~(MEDIA_EDIT_DRAG | MEDIA_EDIT_PROP_MASK);
   if (item == 1 && slot == MEDIA_SLOT_TIMELINE)
   {
      retro_atomic_store_release_int(&media_edit_view, media_slider_open(state));
      return true;
   }
   if (item == 4)
   {
      unsigned origin = retro_atomic_load_acquire_int(&media_popup_pos);
      unsigned size = media_edit_get(slot) & 0x3ffc0000;
      gfx_media_rect_t r;
      gfx_media_preview_layout(base, w, h, media_demo.scale_percent, media_demo.layout.top);
      if (!size)
         size = (20 << 18) | (20 << 24);
      r = media_edit_rect(base, slot, size, w, h);
      r.x = VIDEO_POS_X(origin) - r.w/2;
      r.y = MAX(overlay_canvas_bar(h), VIDEO_POS_Y(origin) - r.h/2);
      retro_atomic_store_release_int(&media_element(slot)->placement, media_edit_pack(r, size, w, h));
   }
   else if (item == 3)
   {
      retro_atomic_store_release_int(&media_element(slot)->placement, media_edit_get(slot) | MEDIA_SLOT_HIDDEN);
      retro_atomic_store_release_int(&media_element(slot)->group, 0);
   }
   else if (item == 2)
   {
      retro_atomic_store_release_int(&media_element(slot)->placement, 0);
      retro_atomic_store_release_int(&media_element(slot)->appearance, 0);
      if (slot >= MEDIA_SLOT_SHORTCUT)
         retro_atomic_store_release_int(&media_element(slot)->binding, 0);
   }
   else if (item == 1 && media_edit_can_duplicate(slot))
   {
      int next = media_edit_spare();
      unsigned binding = slot >= MEDIA_SLOT_SHORTCUT ? media_edit_binding(slot) : (unsigned)slot;
      gfx_media_rect_t r;
      gfx_media_preview_layout(base, w, h, media_demo.scale_percent, media_demo.layout.top);
      if (!media_ensure_slot(next))
         return true;
      r = media_edit_rect(base, slot, media_edit_get(slot), w, h);
      if (r.y >= base->panel.y && r.y < base->panel.y+base->panel.h)
         r.y = base->top ? base->panel.y+base->panel.h+row/4 : base->panel.y-r.h-row/4;
      else
         r.y += r.y > h/2 ? -r.h-row/4 : r.h+row/4;
      retro_atomic_store_release_int(&media_element(next)->appearance,
            retro_atomic_load_acquire_int(&media_element(slot)->appearance));
      retro_atomic_store_release_int(&media_element(next)->binding, binding);
      retro_atomic_store_release_int(&media_element(next)->placement, media_edit_pack(r, media_edit_get(slot), w, h));
      slot = next;
      state = (state & ~MEDIA_EDIT_SLOT_MASK) | next;
   }
   if (slot >= MEDIA_SLOT_SHORTCUT)
      state |= MEDIA_EDIT_PROPERTY(MP_ACTION);
   if (item <= 1 || item == 4)
      state &= ~MEDIA_EDIT_CLEAR;
   *focus = item == 3 ? 3 : 1;
   retro_atomic_store_release_int(&media_edit_view, state);
   return true;
}

static bool media_edit_input(enum menu_action *action, int w, int h, bool down,
      unsigned pos, int first, int row, int *focus, bool ready, bool mouse, bool right, bool del, int64_t now)
{
   int state = retro_atomic_load_acquire_int(&media_edit_view);
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   int slot = MEDIA_EDIT_SLOT(state), prop = MEDIA_EDIT_PROP(state);
   int i, step;
   int col = media_column_width(w, row);
   bool inside = y >= first && y < first+5*row && x >= w/2-4*col && x < w/2+4*col;
   bool tap = down && !widget_latched;
   gfx_media_layout_t base;
   unsigned value = media_edit_get(slot);
   if (!ready)
   {
      retro_atomic_store_release_int(&media_edit_view, MEDIA_EDIT_CLOSE(state) & ~(MEDIA_EDIT_ACTIVE | MEDIA_EDIT_CLEAR | MEDIA_EDIT_DRAG));
      return false;
   }
   if (state & MEDIA_EDIT_SLIDER)
   {
      media_slider_input(state, *action, w, h, row, x, y, down, right && !media_right_held);
      media_right_held = right;
      return true;
   }
   if ((*action == MENU_ACTION_SCROLL_HOME || (slot == MEDIA_SLOT_TIMELINE &&
            *action == MENU_ACTION_SCROLL_END && (state & MEDIA_EDIT_ACTIVE)))
         && !(state & (MEDIA_EDIT_POPUP | MEDIA_EDIT_DRAG)))
   {
      gfx_media_controls_cancel_pointer(&media_demo);
      *focus = 0;
      retro_atomic_store_release_int(&media_edit_view, media_slider_open(state));
      return true;
   }
   if (state & (MEDIA_EDIT_CLEAR | MEDIA_EDIT_POPUP))
      inside = false;
   if (media_edit_context(action, w, h, pos, row, down, right, del,
            inside, focus, state, &base))
      return true;
   if (tap && y < overlay_canvas_bar(h) && x >= w/4 && x < 3*w/4 &&
         !(state & MEDIA_EDIT_DRAG))
   {
      widget_latched = true;
      retro_atomic_store_release_int(&media_edit_view, state ^ MEDIA_EDIT_CLEAR);
      return true;
   }
   if (!(state & MEDIA_EDIT_ACTIVE))
   {
      if (!(tap && inside && y >= first+4*row && x < w/2)
            && !(*focus == 4 && (*action == MENU_ACTION_OK || *action == MENU_ACTION_LEFT || *action == MENU_ACTION_RIGHT)))
         return false;
      widget_latched = down;
      *focus = 0;
      retro_atomic_store_release_int(&media_edit_view, state | MEDIA_EDIT_ACTIVE);
      return true;
   }
   if (state & MEDIA_EDIT_DRAG)
   {
      if (down && media_gesture.hold_start)
      {
         if (abs(x - media_gesture.x) > MAX(3, row/8) || abs(y - media_gesture.y) > MAX(3, row/8))
            media_gesture.hold_start = 0;
         else
         {
            if (now - media_gesture.hold_start >= MENU_INPUT_PRESS_TIME_LONG)
            {
               media_gesture.hold_start = 0;
               retro_atomic_store_release_int(&media_edit_view, media_slider_open(state));
            }
            return true;
         }
      }
      /* A mouse can move and release between two frame samples.
       * Touch release coordinates may instead reset to (0,0). */
      if ((down || (mouse && x >= 0 && x < w && y >= 0 && y < h)) &&
            (x != media_gesture.x || y != media_gesture.y))
         media_edit_move(state, x, y, w, h);
      if (!down)
      {
         widget_latched = false;
         retro_atomic_store_release_int(&media_edit_view, state & ~MEDIA_EDIT_DRAG);
      }
      return true;
   }
   if (down && !tap)
      return true;
   widget_latched = down;
   if (tap && y < overlay_canvas_bar(h) && (x < w/4 || x >= 3*w/4))
   {
      widget_latched = false;
      return false;
   }
   gfx_media_preview_layout(&base, w, h, media_demo.scale_percent, media_demo.layout.top);
   if (tap && !inside)
   {
      int hit = -1;
      for (i = 0; i < media_slot_count(); i++)
      {
         unsigned v = media_edit_get(i);
         gfx_media_rect_t r = media_edit_rect(&base, i, v, w, h);
         media_element(i)->rect = r;
         media_element(i)->original = v;
         if (x >= r.x && x < r.x+r.w && y >= r.y && y < r.y+r.h &&
               (hit < 0 || i < MEDIA_SLOT_TIMELINE || i >= MEDIA_SLOT_SHORTCUT || i == slot))
            hit = i;
      }
      if (hit >= 0)
      {
         gfx_media_rect_t r = media_element(hit)->rect;
         int handle = MIN(MIN(r.w, r.h)/2, base.unit/3);
         media_gesture.resizing = hit == slot && x >= r.x+r.w-handle && y >= r.y+r.h-handle;
         media_gesture.x = x;
         media_gesture.y = y;
         media_gesture.hold_start = !mouse && hit == MEDIA_SLOT_TIMELINE
               && !media_gesture.resizing ? now : 0;
         state = (state & ~MEDIA_EDIT_SLOT_MASK) | hit | MEDIA_EDIT_DRAG;
         if (hit >= MEDIA_SLOT_SHORTCUT && hit != slot)
            state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(MP_ACTION);
         else if (hit >= MEDIA_SLOT_TIMELINE && hit < MEDIA_SLOT_SHORTCUT &&
               prop >= MP_SHAPE && prop <= MP_RADIUS)
            state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(MP_PANEL);
         else if (hit < MEDIA_SLOT_SHORTCUT && prop >= MP_ACTION)
            state &= ~MEDIA_EDIT_PROP_MASK;
         retro_atomic_store_release_int(&media_edit_view, state);
      }
      return true;
   }
   if (tap)
   {
      *focus = (y-first)/row;
      *action = x < w/2 ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT;
   }
   if (*action == MENU_ACTION_SCROLL_END &&
         (slot < MEDIA_SLOT_TIMELINE || slot >= MEDIA_SLOT_SHORTCUT))
   {
      prop = MP_SHAPE;
      state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(prop);
      *focus = 2;
      *action = MENU_ACTION_RIGHT;
   }
   if (*action == MENU_ACTION_CANCEL || *action == MENU_ACTION_START)
      return false;
   if (*action == MENU_ACTION_UP || *action == MENU_ACTION_DOWN)
      *focus = (*focus + (*action == MENU_ACTION_UP ? 4 : 1)) % 5;
   else if (*action == MENU_ACTION_LEFT || *action == MENU_ACTION_RIGHT || *action == MENU_ACTION_OK)
   {
      step = *action == MENU_ACTION_LEFT ? -1 : 1;
      if (*focus == 0)
      {
         int count = media_slot_count();
         int next = (slot + count + step) % count;
         if (step > 0 && !next && media_edit_spare() == count && media_ensure_slot(count))
            next = count;
         state = (state & ~MEDIA_EDIT_SLOT_MASK) | next;
         if (next >= MEDIA_SLOT_SHORTCUT && (slot < MEDIA_SLOT_SHORTCUT || prop == MP_INTERVAL))
            state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(MP_ACTION);
         else if (next >= MEDIA_SLOT_TIMELINE && next < MEDIA_SLOT_SHORTCUT &&
               prop >= MP_SHAPE && prop <= MP_RADIUS)
            state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(MP_PANEL);
         else if (next < MEDIA_SLOT_SHORTCUT && prop >= MP_ACTION)
            state &= ~MEDIA_EDIT_PROP_MASK;
      }
      else if (*focus == 1)
      {
         int count = MP_ACTION;
         if (slot >= MEDIA_SLOT_SHORTCUT)
         {
            unsigned command = media_edit_binding(slot) & 15;
            count = command == MEDIA_SLOT_BACK || command == MEDIA_SLOT_FORWARD ?
                  MP_COUNT : MP_INTERVAL;
         }
         prop = (prop + count + step) % count;
         if (slot >= MEDIA_SLOT_TIMELINE && slot < MEDIA_SLOT_SHORTCUT &&
               prop >= MP_SHAPE && prop <= MP_RADIUS)
         {
            if (slot == MEDIA_SLOT_TIMELINE)
               prop = step < 0 || prop == MP_SHAPE ? MP_SHAPE : MP_PANEL;
            else
               prop = step < 0 ? MP_SNAP : MP_PANEL;
         }
         state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(prop);
      }
      else if (*focus == 4)
      {
         state &= ~MEDIA_EDIT_ACTIVE;
         *focus = 0;
      }
      else if (*focus == 3)
      {
         if (!value && slot >= MEDIA_SLOT_SHORTCUT)
         {
            int index = slot - MEDIA_SLOT_SHORTCUT;
            /* Offset later groups within the grid without overflowing
             * the nine-bit normalized coordinates. */
            int y = 90 + 48 * ((index / 4) % 8) + (index / 32) % 32;
            value = (20 << 18) | (20 << 24) | (64 + 128 * (index % 4)) |
                  ((base.top ? 512-y : y) << 9);
         }
         else if (!(value & 0x3ffc0000) && (slot == MEDIA_SLOT_TRACK || (slot >= MEDIA_SLOT_AUDIO && slot <= MEDIA_SLOT_SHADER)))
            value = (20 << 18) | (20 << 24) | (128 * (slot == MEDIA_SLOT_TRACK ? 1 : slot-6)) | (base.top ? 340 : 160) << 9;
         else
            value ^= MEDIA_SLOT_HIDDEN;
      }
      else if (slot == MEDIA_SLOT_TIMELINE && prop == MP_SHAPE)
         state = media_slider_open(state);
      else if (prop == MP_SHAPE || prop == MP_ICON)
      {
         retro_atomic_int_t *field = &media_element(slot)->appearance;
         unsigned look = retro_atomic_load_acquire_int(field);
         unsigned shift = prop == MP_ICON ? 14 : 12;
         unsigned next = ((look >> shift) + 4 + step) & 3;
         retro_atomic_store_release_int(field, (look & ~(3u << shift)) | (next << shift));
      }
      else if (prop == MP_GROUP)
         retro_atomic_store_release_int(&media_element(slot)->group, !media_grouped(slot));
      else if (prop == MP_SNAP)
         state ^= MEDIA_EDIT_SNAP;
      else if (prop == MP_RESET)
      {
         value = 0;
         retro_atomic_store_release_int(&media_element(slot)->appearance, 0);
         if (slot >= MEDIA_SLOT_SHORTCUT)
            retro_atomic_store_release_int(&media_element(slot)->binding, 0);
      }
      else if (prop == MP_ACTION || prop == MP_INTERVAL)
      {
         unsigned binding = media_edit_binding(slot);
         int seconds = binding >> 4;
         int command = binding & 15;
         if (prop == MP_ACTION)
            command = (command + step + MEDIA_SLOT_TIMELINE) % MEDIA_SLOT_TIMELINE;
         else
            seconds = MAX(0, MIN(600, seconds+step));
         retro_atomic_store_release_int(&media_element(slot)->binding, command | (seconds << 4));
      }
      else if (prop >= MP_COLOR)
      {
         bool local = prop <= MP_RADIUS;
         int shift = (prop - (prop >= MP_ALL_COLOR ? MP_ALL_COLOR : MP_COLOR))*4;
         retro_atomic_int_t *field = local ? &media_element(slot)->appearance : &media_edit_style;
         int style = retro_atomic_load_acquire_int(field);
         int count = (shift ? 11 : 8) + local;
         int next = (((style >> shift) & 15) + step + count) % count;
         retro_atomic_store_release_int(field, (style & ~(15 << shift)) | (next << shift));
      }
      else
      {
         int shift = prop == MP_WIDTH ? 18 : prop == MP_HEIGHT ? 24 : prop == MP_X ? 0 : 9;
         int limit = prop <= MP_HEIGHT ? 63 : 511;
         int next;
         if (!(value & 0x3ffc0000))
            value = media_edit_pack(media_edit_rect(&base, slot, 1, w, h), 0, w, h);
         next = ((value >> shift) & limit) + step * (limit == 511 ? 2 : 1);
         next = MAX(limit == 511 ? 0 : 2, MIN(limit, next));
         value = (value & ~(limit << shift)) | (next << shift);
      }
      retro_atomic_store_release_int(&media_element(slot)->placement, value);
      retro_atomic_store_release_int(&media_edit_view, state);
   }
   return true;
}

static void media_edit_label(char *text, size_t len, int row, int state)
{
   static const enum msg_hash_enums names[] = {
      MSG_MEDIA_LAYOUT_PLAY,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_BACK,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_FORWARD,
      MSG_MEDIA_LAYOUT_STOP,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PREVIOUS,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_NEXT,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SETTINGS,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_AUDIO,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SUBTITLES,
      MENU_ENUM_LABEL_VALUE_MEDIA_TIP_SHADERS,
      MSG_MEDIA_LAYOUT_SEEK,
      MSG_MEDIA_LAYOUT_TIME,
      MSG_MEDIA_LAYOUT_QUEUE
   };
   static const enum msg_hash_enums properties[] = {
      MSG_MEDIA_LAYOUT_WIDTH,
      MSG_MEDIA_LAYOUT_HEIGHT,
      MSG_MEDIA_LAYOUT_HORIZONTAL,
      MSG_MEDIA_LAYOUT_VERTICAL,
      MSG_MEDIA_LAYOUT_MOVE_AS_GROUP,
      MSG_MEDIA_LAYOUT_SNAP_TO_GRID,
      MSG_OVERLAY_EDIT_SHAPE,
      MSG_MEDIA_LAYOUT_ICON_STYLE,
      MSG_MEDIA_LAYOUT_BUTTON_COLOR,
      MSG_MEDIA_LAYOUT_BUTTON_OPACITY,
      MSG_MEDIA_LAYOUT_CORNER_RADIUS,
      MSG_MEDIA_LAYOUT_PANEL_OPACITY,
      MSG_MEDIA_LAYOUT_BUTTON_COLOR,
      MSG_MEDIA_LAYOUT_BUTTON_OPACITY,
      MSG_MEDIA_LAYOUT_CORNER_RADIUS,
      MSG_MEDIA_LAYOUT_RESET_ELEMENT,
      MSG_MEDIA_LAYOUT_ACTION,
      MSG_MEDIA_SEEK_STEP
   };
   static const enum msg_hash_enums colors[] = {
      MSG_MEDIA_LAYOUT_DEFAULT,
      MSG_MEDIA_LAYOUT_BLUE,
      MSG_MEDIA_LAYOUT_TEAL,
      MSG_MEDIA_LAYOUT_PURPLE,
      MSG_MEDIA_LAYOUT_RED,
      MSG_MEDIA_LAYOUT_ORANGE,
      MSG_MEDIA_LAYOUT_SLATE,
      MSG_MEDIA_LAYOUT_BLACK
   };
   int slot = MEDIA_EDIT_SLOT(state), prop = MEDIA_EDIT_PROP(state);
   unsigned value = media_edit_get(slot);
   int style = retro_atomic_load_acquire_int(&media_edit_style);
   bool optional = slot >= MEDIA_SLOT_TRACK || (slot >= MEDIA_SLOT_AUDIO && slot <= MEDIA_SLOT_SHADER);
   const char *name = NULL;
   if (!row && slot >= MEDIA_SLOT_SHORTCUT)
      snprintf(text, len, "%s %d", msg_hash_to_str(MSG_MEDIA_LAYOUT_SHORTCUT),
            slot-MEDIA_SLOT_SHORTCUT+1);
   else if (!row)
      name = msg_hash_to_str(names[slot]);
   else if (row == 1 && prop >= MP_ALL_COLOR && prop <= MP_ALL_RADIUS)
      snprintf(text, len, "%s - %s", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_ALL),
            msg_hash_to_str(properties[prop]));
   else if (row == 1 && prop == MP_SHAPE && slot == MEDIA_SLOT_TIMELINE)
      snprintf(text, len, "%s (L3)", msg_hash_to_str(MSG_OVERLAY_EDIT_SHAPE));
   else if (row == 1 && prop == MP_SHAPE)
      snprintf(text, len, "%s (R3)", msg_hash_to_str(MSG_OVERLAY_EDIT_SHAPE));
   else if (row == 1)
      name = msg_hash_to_str(properties[prop]);
   else if (row == 3)
      name = (value & MEDIA_SLOT_HIDDEN) || (!value && optional) ? msg_hash_to_str(MSG_MEDIA_LAYOUT_ADD) : msg_hash_to_str(MSG_MEDIA_LAYOUT_REMOVE);
   else if (row == 4)
      name = msg_hash_to_str(MSG_MEDIA_LAYOUT_BACK);
   else if (slot == MEDIA_SLOT_TIMELINE && prop == MP_SHAPE)
      name = msg_hash_to_str(MSG_MEDIA_LAYOUT_EDIT);
   else if (prop == MP_ICON)
   {
      static const enum msg_hash_enums icons[] = {
         MSG_MEDIA_LAYOUT_DEFAULT, MSG_MEDIA_LAYOUT_ICON_RING,
         MSG_MEDIA_LAYOUT_ICON_DISC, MSG_MEDIA_LAYOUT_ICON_TILE
      };
      unsigned look = retro_atomic_load_acquire_int(&media_element(slot)->appearance);
      name = msg_hash_to_str(icons[MEDIA_ICON_STYLE(look)]);
   }
   else if (prop == MP_SHAPE)
   {
      static const enum msg_hash_enums shapes[] = {
         MSG_MEDIA_LAYOUT_DEFAULT, MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_ROUNDED,
         MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_SQUARE, MENU_ENUM_LABEL_VALUE_OZONE_SHAPE_CIRCLE
      };
      unsigned look = retro_atomic_load_acquire_int(&media_element(slot)->appearance);
      name = msg_hash_to_str(shapes[MEDIA_SHAPE(look)]);
   }
   else if (prop == MP_ACTION)
      name = msg_hash_to_str(names[media_edit_binding(slot) & 15]);
   else if (prop == MP_INTERVAL)
   {
      unsigned seconds = media_edit_binding(slot) >> 4;
      if (seconds)
         snprintf(text, len, "%u s", seconds);
      else
         name = msg_hash_to_str(MSG_MEDIA_LAYOUT_DEFAULT);
   }
   else if (prop == MP_GROUP)
      name = media_grouped(slot) ? msg_hash_to_str(MSG_MEDIA_LAYOUT_GROUPED) : msg_hash_to_str(MSG_MEDIA_LAYOUT_SINGLE);
   else if (prop == MP_SNAP)
      name = state & MEDIA_EDIT_SNAP ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON) : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
   else if (prop == MP_RESET)
      name = msg_hash_to_str(MSG_MEDIA_LAYOUT_RESTORE);
   else if (prop >= MP_COLOR)
   {
      bool local = prop <= MP_RADIUS;
      int shift = (prop - (prop >= MP_ALL_COLOR ? MP_ALL_COLOR : MP_COLOR))*4;
      int n;
      if (local)
         style = retro_atomic_load_acquire_int(&media_element(slot)->appearance);
      n = ((style >> shift) & 15) - local;
      if (n < 0)
         name = msg_hash_to_str(MSG_MEDIA_LAYOUT_AUTO);
      else if (!shift)
         name = msg_hash_to_str(colors[n & 7]);
      else
         snprintf(text, len, "%d%%", shift == 8 ? MIN(n,10)*5 : 100-MIN(n,10)*10);
   }
   else if (!(value & 0x3ffc0000))
      name = msg_hash_to_str(MSG_MEDIA_LAYOUT_AUTO);
   else if (prop <= MP_HEIGHT)
      snprintf(text, len, "%u%%", 5*((value >> (prop == MP_WIDTH ? 18 : 24)) & 63));
   else
      snprintf(text, len, "%u%%", (((value >> (prop == MP_X ? 0 : 9)) & 511)*100+255)/511);
   if (name)
      strlcpy(text, name, len);
}

/* GPU rectangles blend natively. Software grids supply a row compositor
 * that expects clipped coordinates and an opaque destination. */
static void media_edit_fill(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_span_t blend, int x, int y, int w, int h, uint32_t color)
{
   int end;
   if (!(color >> 24) || w <= 0 || h <= 0)
      return;
   if (!blend || (color >> 24) == 255)
   {
      rect(ctx, dims, x, y, w, h, color);
      return;
   }
   end = MIN(y+h, (int)VIDEO_SCALE_H(dims));
   w = MIN(x+w, (int)VIDEO_SCALE_W(dims)) - MAX(0, x);
   if (w > 0)
      for (y = MAX(0, y); y < end; y++)
         blend(ctx, dims, MAX(0, x), y, w, color);
}

static void media_edit_face(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_span_t blend, gfx_media_rect_t r, int radius, uint32_t bg)
{
   int y;
   for (y = 0; y < radius; y++)
   {
      int dx = menu_media_inset(radius, y);
      media_edit_fill(ctx, dims, rect, blend, r.x+dx, r.y+y, r.w-2*dx, 1, bg);
      media_edit_fill(ctx, dims, rect, blend, r.x+dx, r.y+r.h-1-y, r.w-2*dx, 1, bg);
   }
   if (r.h > radius*2)
      media_edit_fill(ctx, dims, rect, blend, r.x, r.y+radius, r.w, r.h-2*radius, bg);
}

/* Rasterize the same signed distances as the playback textures.
 * Merge adjacent pixels with equal coverage into horizontal spans. */
static void media_edit_icon(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int left, int top, int side, unsigned icon, menu_grid_span_t blend)
{
   int y;
   double step = 96.0 / side;
   for (y = 0; y < side; y++)
   {
      int x, start = 0;
      unsigned prev = 0;
      for (x = 0; x <= side; x++)
      {
         double d = x == side ? 1.0 : menu_media_icon_distance(icon,
               (x+0.5)*step-48, (y+0.5)*step-48) / step;
         unsigned a = d >= 0.5 ? 0 : d <= -0.5 ? 255 : (unsigned)((0.5-d)*255);
         if (a == prev)
            continue;
         if (prev)
            media_edit_fill(ctx, dims, rect, blend, left+start, top+y,
                  x-start, 1, (prev << 24) | 0xffffffu);
         start = x;
         prev = a;
      }
   }
}

static void media_edit_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_label_t label, int draft, int view, const gfx_media_layout_t *l, int state, menu_grid_span_t blend)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int i, seconds = (view & 65535) / MEDIA_DEMO_TICKS_PER_SECOND;
   unsigned style = retro_atomic_load_acquire_int(&media_edit_style);
   char text[48];
   gfx_media_rect_t r = l->panel;
   if ((view & MEDIA_DEMO_HIDDEN) && !(state & MEDIA_EDIT_ACTIVE))
   {
      label(ctx, dims, w/2, r.y+r.h/2, media_label_height(l->unit/2, blend),
            msg_hash_to_str(MSG_MEDIA_SHOW_CONTROLS), 0xff48d8cc);
      return;
   }
   media_edit_fill(ctx, dims, rect, blend, r.x, r.y, r.w, r.h, menu_media_fill(style, true));
   /* Paint shortcuts last, matching playback hit priority. */
   for (i = 0; i < media_slot_count(); i++)
   {
      int item = i < 3 ? MEDIA_SLOT_TRACK-i : i < MEDIA_SLOT_SHORTCUT ?
            i-3 : i;
      unsigned value = media_edit_get(item);
      int cx, cy;
      r = media_edit_rect(l, item, value, w, h);
      if (!r.w || !r.h)
         continue;
      cx = r.x+r.w/2;
      cy = r.y+r.h/2;
      if (item == MEDIA_SLOT_CLOCK || item == MEDIA_SLOT_TRACK)
      {
         if (item == MEDIA_SLOT_CLOCK)
            snprintf(text, sizeof(text), "%02d:%02d / 30:00", seconds/60, seconds%60);
         else
            snprintf(text, sizeof(text), "%d/3", 1+((view >> 16)&3));
         label(ctx, dims, cx, cy, media_label_height(MIN(r.h/2, (int)(r.w/strlen(text))), blend), text, 0xffffffff);
      }
      else if (item == MEDIA_SLOT_TIMELINE)
      {
         unsigned look = media_slider_style(state);
         gfx_media_rect_t track = r, thumb;
         int radius = menu_media_track_rect(&track, look);
         int progress = (unsigned)r.w * (view & 65535) / MEDIA_DEMO_TICKS;
         media_edit_face(ctx, dims, rect, blend, track, radius, 0xff354f61);
         track.w = MAX(1, progress);
         media_edit_face(ctx, dims, rect, blend, track, MIN(radius, track.w/2), 0xff48d8cc);
         thumb.w = MIN(r.w, MAX(2, r.h / 2));
         thumb.h = r.h;
         thumb.x = r.x + MAX(0, MIN(progress - thumb.w/2, r.w - thumb.w));
         thumb.y = r.y;
         radius = menu_media_thumb_rect(&thumb, &r, progress, look);
         media_edit_face(ctx, dims, rect, blend, thumb, radius, 0xffffffff);
      }
      else
      {
         int side = MAX(1, MIN(r.w, r.h)*3/4);
         unsigned look = gfx_media_button_style(style, retro_atomic_load_acquire_int(&media_element(item)->appearance));
         int radius = menu_media_radius(look, &r);
         int binding = item >= MEDIA_SLOT_SHORTCUT ? (int)media_edit_binding(item) : item;
         int command = binding & 15;
         int seek = binding >> 4 ? binding >> 4 : MEDIA_SEEK(draft);
         int button = item >= MEDIA_SLOT_SHORTCUT ? item-MEDIA_SLOT_SHORTCUT+7 :
               item >= MEDIA_SLOT_AUDIO ? -2 : item;
         uint32_t bg = retro_atomic_load_acquire_int(&media_demo_button) == button ? 0xff087972 : menu_media_fill(look, false);
         unsigned icon = command ? command+1 : (view & (1 << 18)) ? MEDIA_ICON_PLAY : MEDIA_ICON_PAUSE;
         media_edit_face(ctx, dims, rect, blend, r, radius, bg);
         if (command == 1 || command == 2)
         {
            int sign = command == 1 ? -1 : 1;
            snprintf(text, sizeof(text), "%d", seek);
            if (r.w >= 3*side)
            {
               label(ctx, dims, cx-sign*side/2, cy, media_label_height(side/2, blend), text, 0xffffffff);
               cx += sign*side/2;
            }
            else
            {
               snprintf(text, sizeof(text), "%+d", sign*seek);
               label(ctx, dims, cx, cy, media_label_height(MIN(side/2,r.w/4), blend), text, 0xffffffff);
               side = 0;
            }
         }
         if (side)
            media_edit_icon(ctx, dims, rect, cx-side/2, cy-side/2, side,
                  icon + MEDIA_ICON_STYLE(look)*MEDIA_ICON_BASE_COUNT, blend);
      }
      if ((state & MEDIA_EDIT_ACTIVE) && !(state & MEDIA_EDIT_SLIDER) &&
            (item == MEDIA_EDIT_SLOT(state) ||
            media_grouped(item)))
      {
         int line = MAX(1, MIN(MIN(r.w,r.h), l->unit)/16);
         uint32_t color = item == MEDIA_EDIT_SLOT(state) ? 0xffffc45c : 0xff48d8cc;
         rect(ctx, dims, r.x, r.y, r.w, line, color);
         rect(ctx, dims, r.x, r.y+r.h-line, r.w, line, color);
         rect(ctx, dims, r.x, r.y, line, r.h, color);
         rect(ctx, dims, r.x+r.w-line, r.y, line, r.h, color);
         if (item == MEDIA_EDIT_SLOT(state))
         {
            int handle = MIN(MIN(r.w, r.h)/2, l->unit/3);
            rect(ctx, dims, r.x+r.w-handle, r.y+r.h-handle, handle, handle, color);
         }
      }
   }
}
