/* Only the menu thread owns the gesture. Publish each complete rectangle
 * as one word so a render frame never reads half of a drag. */
#define MEDIA_EDIT_CLEAR (1 << 25)
#define MEDIA_EDIT_ACTIVE (1 << 8)
#define MEDIA_EDIT_DRAG   (1 << 9)
#define MEDIA_EDIT_SNAP   (1 << 10)
#define MEDIA_EDIT_SLOT(v) ((v) & 15)
#define MEDIA_EDIT_PROP(v) (((v) >> 4) & 15)
#define MEDIA_EDIT_GROUP(v) (((v) >> 11) & 8191)
static retro_atomic_int_t media_edit_view, media_edit_style;
static retro_atomic_int_t media_slots[MEDIA_SLOT_COUNT];
static struct
{
   int x, y;
   bool resizing;
   gfx_media_rect_t rect[MEDIA_SLOT_COUNT];
   unsigned original[MEDIA_SLOT_COUNT];
} media_gesture;

static unsigned media_edit_get(int i)
{
   return retro_atomic_load_acquire_int(&media_slots[i]);
}

static void media_edit_target(gfx_media_target_t *target)
{
   int i;
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
      target->placement[i] = media_edit_get(i);
}

static void media_edit_open(settings_t *s)
{
   int i;
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
      retro_atomic_store_release_int(&media_slots[i], s ? s->uints.media_control_layout[i] & 0x7fffffff : 0);
   retro_atomic_store_release_int(&media_edit_style, s ? s->uints.media_control_style & 0xffff : 0);
   retro_atomic_store_release_int(&media_edit_view, MEDIA_EDIT_SNAP);
}

static void media_edit_reset(void)
{
   media_edit_open(NULL);
}

static void media_edit_apply(settings_t *s)
{
   unsigned style = retro_atomic_load_acquire_int(&media_edit_style);
   int i;
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
   {
      unsigned value = media_edit_get(i);
      if (s->uints.media_control_layout[i] != value)
      {
         s->uints.media_control_layout[i] = value;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
   }
   if (s->uints.media_control_style != style)
   {
      s->uints.media_control_style = style;
      s->flags |= SETTINGS_FLG_MODIFIED;
   }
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
   int group = MEDIA_EDIT_GROUP(state);
   int dx = x - media_gesture.x, dy = y - media_gesture.y;
   gfx_media_rect_t anchor = media_gesture.rect[slot];
   if (media_gesture.resizing)
   {
      unsigned value = media_gesture.original[slot];
      int sx = (value >> 18) & 63;
      int sy = (value >> 24) & 63;
      int width = MAX(6, MIN(w-anchor.x, anchor.w+dx));
      int height = MAX(6, MIN(h-anchor.y, anchor.h+dy));
      sx = ((sx ? sx : 20)*width + anchor.w/2) / anchor.w;
      sy = ((sy ? sy : 20)*height + anchor.h/2) / anchor.h;
      value = (MIN(63, MAX(2, sx)) << 18) | (MIN(63, MAX(2, sy)) << 24);
      anchor.w = width;
      anchor.h = height;
      retro_atomic_store_release_int(&media_slots[slot], media_edit_pack(anchor, value, w, h));
      return;
   }
   if (!(group & (1 << slot)))
      group = 1 << slot;
   if (state & MEDIA_EDIT_SNAP)
   {
      int grid = MAX(2, MIN(w,h)/96);
      dx = ((anchor.x + dx + grid/2) / grid) * grid - anchor.x;
      dy = ((anchor.y + dy + grid/2) / grid) * grid - anchor.y;
   }
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
   {
      gfx_media_rect_t r = media_gesture.rect[i];
      if (!(group & (1 << i)) || !r.w)
         continue;
      dx = MAX(-r.x, MIN(dx, w-r.x-r.w));
      dy = MAX(-r.y, MIN(dy, h-r.y-r.h));
   }
   for (i = 0; i < MEDIA_SLOT_COUNT; i++)
   {
      gfx_media_rect_t r = media_gesture.rect[i];
      if (!(group & (1 << i)) || !r.w)
         continue;
      r.x += dx;
      r.y += dy;
      retro_atomic_store_release_int(&media_slots[i],
            media_edit_pack(r, media_gesture.original[i], w, h));
   }
}

enum media_property
{
   MP_WIDTH, MP_HEIGHT, MP_X, MP_Y, MP_GROUP, MP_SNAP, MP_COLOR,
   MP_OPACITY, MP_RADIUS, MP_PANEL, MP_RESET, MP_COUNT
};

static bool media_edit_input(enum menu_action *action, int w, int h, bool down,
      unsigned pos, int first, int row, int *focus, bool ready)
{
   int state = retro_atomic_load_acquire_int(&media_edit_view);
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   int slot = MEDIA_EDIT_SLOT(state), prop = MEDIA_EDIT_PROP(state);
   int i, step;
   bool inside = y >= first && y < first+5*row && x >= w/2-4*row && x < w/2+4*row;
   bool tap = down && !widget_latched;
   gfx_media_layout_t base;
   unsigned value = media_edit_get(slot);
   if (!ready)
   {
      retro_atomic_store_release_int(&media_edit_view, state & ~(MEDIA_EDIT_ACTIVE | MEDIA_EDIT_CLEAR | MEDIA_EDIT_DRAG));
      return false;
   }
   if (state & MEDIA_EDIT_CLEAR)
      inside = false;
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
      if (down)
      {
         if (x != media_gesture.x || y != media_gesture.y)
            media_edit_move(state, x, y, w, h);
      }
      else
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
      for (i = 0; i < MEDIA_SLOT_COUNT; i++)
      {
         unsigned v = media_edit_get(i);
         gfx_media_rect_t r = media_edit_rect(&base, i, v, w, h);
         media_gesture.rect[i] = r;
         media_gesture.original[i] = v;
         if (x >= r.x && x < r.x+r.w && y >= r.y && y < r.y+r.h &&
               (hit < 0 || i < MEDIA_SLOT_TIMELINE || i == slot))
            hit = i;
      }
      if (hit >= 0)
      {
         gfx_media_rect_t r = media_gesture.rect[hit];
         int handle = MIN(MIN(r.w, r.h)/2, base.unit/3);
         media_gesture.resizing = hit == slot && x >= r.x+r.w-handle && y >= r.y+r.h-handle;
         media_gesture.x = x;
         media_gesture.y = y;
         state = (state & ~15) | hit | MEDIA_EDIT_DRAG;
         retro_atomic_store_release_int(&media_edit_view, state);
      }
      return true;
   }
   if (tap)
   {
      *focus = (y-first)/row;
      *action = x < w/2 ? MENU_ACTION_LEFT : MENU_ACTION_RIGHT;
   }
   if (*action == MENU_ACTION_CANCEL || *action == MENU_ACTION_START)
      return false;
   if (*action == MENU_ACTION_UP || *action == MENU_ACTION_DOWN)
      *focus = (*focus + (*action == MENU_ACTION_UP ? 4 : 1)) % 5;
   else if (*action == MENU_ACTION_LEFT || *action == MENU_ACTION_RIGHT || *action == MENU_ACTION_OK)
   {
      step = *action == MENU_ACTION_LEFT ? -1 : 1;
      if (*focus == 0)
         state = (state & ~15) | ((slot + MEDIA_SLOT_COUNT + step) % MEDIA_SLOT_COUNT);
      else if (*focus == 1)
         state = (state & ~240) | (((prop + MP_COUNT + step) % MP_COUNT) << 4);
      else if (*focus == 4)
      {
         state &= ~MEDIA_EDIT_ACTIVE;
         *focus = 0;
      }
      else if (*focus == 3)
      {
         if (!(value & 0x3ffc0000) && (slot == MEDIA_SLOT_TRACK || (slot >= MEDIA_SLOT_AUDIO && slot <= MEDIA_SLOT_SHADER)))
            value = (20 << 18) | (20 << 24) | (128 * (slot == MEDIA_SLOT_TRACK ? 1 : slot-6)) | (base.top ? 340 : 160) << 9;
         else
            value ^= MEDIA_SLOT_HIDDEN;
      }
      else if (prop == MP_GROUP)
         state ^= 1 << (11 + slot);
      else if (prop == MP_SNAP)
         state ^= MEDIA_EDIT_SNAP;
      else if (prop == MP_RESET)
         value = 0;
      else if (prop >= MP_COLOR)
      {
         int shift = (prop-MP_COLOR)*4;
         int style = retro_atomic_load_acquire_int(&media_edit_style);
         int count = prop == MP_COLOR ? 8 : 11;
         int next = (((style >> shift) & 15) + step + count) % count;
         retro_atomic_store_release_int(&media_edit_style, (style & ~(15 << shift)) | (next << shift));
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
      retro_atomic_store_release_int(&media_slots[slot], value);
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
      MSG_MEDIA_LAYOUT_BUTTON_COLOR,
      MSG_MEDIA_LAYOUT_BUTTON_OPACITY,
      MSG_MEDIA_LAYOUT_CORNER_RADIUS,
      MSG_MEDIA_LAYOUT_PANEL_OPACITY,
      MSG_MEDIA_LAYOUT_RESET_ELEMENT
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
   bool optional = slot == MEDIA_SLOT_TRACK || (slot >= MEDIA_SLOT_AUDIO && slot <= MEDIA_SLOT_SHADER);
   const char *name = NULL;
   if (!row)
      name = msg_hash_to_str(names[slot]);
   else if (row == 1)
      name = msg_hash_to_str(properties[prop]);
   else if (row == 3)
      name = (value & MEDIA_SLOT_HIDDEN) || (!value && optional) ? msg_hash_to_str(MSG_MEDIA_LAYOUT_ADD) : msg_hash_to_str(MSG_MEDIA_LAYOUT_REMOVE);
   else if (row == 4)
      name = msg_hash_to_str(MSG_MEDIA_LAYOUT_BACK);
   else if (prop == MP_GROUP)
      name = MEDIA_EDIT_GROUP(state) & (1 << slot) ? msg_hash_to_str(MSG_MEDIA_LAYOUT_GROUPED) : msg_hash_to_str(MSG_MEDIA_LAYOUT_SINGLE);
   else if (prop == MP_SNAP)
      name = state & MEDIA_EDIT_SNAP ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON) : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
   else if (prop == MP_RESET)
      name = msg_hash_to_str(MSG_MEDIA_LAYOUT_RESTORE);
   else if (prop == MP_COLOR)
      name = msg_hash_to_str(colors[style & 7]);
   else if (prop >= MP_OPACITY)
   {
      int n = MIN(10, (style >> (4*(prop-MP_COLOR))) & 15);
      snprintf(text, len, "%d%%", prop == MP_RADIUS ? n*5 : 100-n*10);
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

/* Rasterize the same signed distances as the playback textures.
 * Merge adjacent pixels with equal coverage into horizontal spans. */
static void media_edit_icon(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int left, int top, int side, unsigned icon, uint32_t bg)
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
         {
            unsigned k = 255-prev;
            uint32_t color = 0xff000000u | ((prev + ((bg>>16)&255)*k/255)<<16)
                  | ((prev + ((bg>>8)&255)*k/255)<<8) | (prev + (bg&255)*k/255);
            rect(ctx, dims, left+start, top+y, x-start, 1, color);
         }
         start = x;
         prev = a;
      }
   }
}

static void media_edit_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_label_t label, int draft, int view, const gfx_media_layout_t *l, int state)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int i, seconds = (view & 65535) / MEDIA_DEMO_TICKS_PER_SECOND;
   unsigned style = retro_atomic_load_acquire_int(&media_edit_style);
   char text[48];
   gfx_media_rect_t r = l->panel;
   if ((view & MEDIA_DEMO_HIDDEN) && !(state & MEDIA_EDIT_ACTIVE))
   {
      label(ctx, dims, w/2, r.y+r.h/2, l->unit/2,
            msg_hash_to_str(MSG_MEDIA_SHOW_CONTROLS), 0xff48d8cc);
      return;
   }
   rect(ctx, dims, r.x, r.y, r.w, r.h, menu_media_fill(style, true));
   for (i = MEDIA_SLOT_COUNT-1; i >= 0; i--)
   {
      unsigned value = media_edit_get(i);
      int cx, cy;
      r = media_edit_rect(l, i, value, w, h);
      if (!r.w || !r.h)
         continue;
      cx = r.x+r.w/2;
      cy = r.y+r.h/2;
      if (i == MEDIA_SLOT_CLOCK || i == MEDIA_SLOT_TRACK)
      {
         if (i == MEDIA_SLOT_CLOCK)
            snprintf(text, sizeof(text), "%02d:%02d / 30:00", seconds/60, seconds%60);
         else
            snprintf(text, sizeof(text), "%d/3", 1+((view >> 16)&3));
         label(ctx, dims, cx, cy, MIN(r.h/2, (int)(r.w/strlen(text))), text, 0xffffffff);
      }
      else if (i == MEDIA_SLOT_TIMELINE)
      {
         rect(ctx, dims, r.x, r.y, r.w, r.h, 0xff354f61);
         rect(ctx, dims, r.x, r.y, MAX(1u, (unsigned)r.w*(view&65535)/MEDIA_DEMO_TICKS), r.h, 0xff48d8cc);
      }
      else
      {
         int side = MAX(1, MIN(r.w, r.h)*3/4);
         int radius = menu_media_radius(style, &r);
         int y;
         uint32_t bg = (view >> 19) == i+1 ? 0xff087972 : menu_media_fill(style, false);
         unsigned icon = i ? i+1 : (view & (1 << 18)) ? MEDIA_ICON_PLAY : MEDIA_ICON_PAUSE;
         for (y = 0; y < radius; y++)
         {
            int dx = menu_media_inset(radius, y);
            rect(ctx, dims, r.x+dx, r.y+y, r.w-2*dx, 1, bg);
            rect(ctx, dims, r.x+dx, r.y+r.h-1-y, r.w-2*dx, 1, bg);
         }
         if (r.h > radius*2)
            rect(ctx, dims, r.x, r.y+radius, r.w, r.h-2*radius, bg);
         if (i == 1 || i == 2)
         {
            int sign = i == 1 ? -1 : 1;
            snprintf(text, sizeof(text), "%d", MEDIA_SEEK(draft));
            if (r.w >= 3*side)
            {
               label(ctx, dims, cx-sign*side/2, cy, side/2, text, 0xffffffff);
               cx += sign*side/2;
            }
            else
            {
               snprintf(text, sizeof(text), "%+d", sign*MEDIA_SEEK(draft));
               label(ctx, dims, cx, cy, MIN(side/2,r.w/4), text, 0xffffffff);
               side = 0;
            }
         }
         if (side)
            media_edit_icon(ctx, dims, rect, cx-side/2, cy-side/2, side, icon, bg);
      }
      if ((state & MEDIA_EDIT_ACTIVE) && (i == MEDIA_EDIT_SLOT(state) ||
            (MEDIA_EDIT_GROUP(state) & (1 << i))))
      {
         int line = MAX(1, MIN(MIN(r.w,r.h), l->unit)/16);
         uint32_t color = i == MEDIA_EDIT_SLOT(state) ? 0xffffc45c : 0xff48d8cc;
         rect(ctx, dims, r.x, r.y, r.w, line, color);
         rect(ctx, dims, r.x, r.y+r.h-line, r.w, line, color);
         rect(ctx, dims, r.x, r.y, line, r.h, color);
         rect(ctx, dims, r.x+r.w-line, r.y, line, r.h, color);
         if (i == MEDIA_EDIT_SLOT(state))
         {
            int handle = MIN(MIN(r.w, r.h)/2, l->unit/3);
            rect(ctx, dims, r.x+r.w-handle, r.y+r.h-handle, handle, handle, color);
         }
      }
   }
}
