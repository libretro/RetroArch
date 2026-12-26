/* Media controls share the widget canvas and its atomic draft.
 * Bits 0..7 scale, 8..17 seek, 18..23 timeout, 24..25 selected row. */
#include "menu_media_controls.h"

#define MEDIA_PLACEMENT_BIT (1 << 30)
#define MEDIA_DRAFT(s,k,t,f) (MEDIA_PLACEMENT_BIT | (s) | ((k)<<8) | ((t)<<18) | ((f)<<24))
#define MEDIA_SCALE(d) ((d) & 255)
#define MEDIA_SEEK(d) (((d)>>8) & 1023)
#define MEDIA_TIMEOUT(d) (((d)>>18) & 63)
#define MEDIA_ROW(d) (((d)>>24) & 3)

int menu_media_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned scale = s->uints.media_player_controls_scale;
   unsigned seek = s->uints.media_player_seek_seconds;
   unsigned timeout = s->uints.media_player_controls_timeout;
   widget_latched = true;
   retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(
         scale >= 75 && scale <= 200 ? scale : 100,
         seek >= 1 && seek <= 600 ? seek : 5, timeout <= 60 ? timeout : 3, 0));
   return 0;
}

static int media_row_height(int w, int h)
{
   return MAX(1, MIN(h/15, w/9));
}

static void media_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int draft)
{
   int scale = MEDIA_SCALE(draft), seek = MEDIA_SEEK(draft);
   int timeout = MEDIA_TIMEOUT(draft), focus = MEDIA_ROW(draft);
   int bar = overlay_canvas_bar(h), row = media_row_height(w, h);
   if (!down)
      widget_latched = false;
   else
   {
      int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
      if (widget_latched)
         return;
      widget_latched = true;
      if (y < bar && x < w/4)
         action = MENU_ACTION_CANCEL;
      else if (y < bar && x >= 3*w/4)
      {
         focus = 0;
         action = MENU_ACTION_OK;
      }
      else if (y >= bar + row && y < bar + 5*row
            && x >= w/2 - 4*row && x < w/2 + 4*row)
      {
         focus = (y-bar)/row - 1;
         action = focus == 3 ? MENU_ACTION_START :
               x < w/2 - 2*row ? MENU_ACTION_LEFT :
               x >= w/2 + 2*row ? MENU_ACTION_RIGHT : MENU_ACTION_NOOP;
      }
      else
         return;
   }
   if (action == MENU_ACTION_START || (action == MENU_ACTION_OK && focus == 3))
   {
      scale = 100;
      seek = 5;
      timeout = 3;
      focus = 0;
   }
   else if (action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL)
   {
      settings_t *s = config_get_ptr();
      if (action == MENU_ACTION_OK && (s->uints.media_player_controls_scale != (unsigned)scale
            || s->uints.media_player_seek_seconds != (unsigned)seek
            || s->uints.media_player_controls_timeout != (unsigned)timeout))
      {
         s->uints.media_player_controls_scale = scale;
         s->uints.media_player_seek_seconds = seek;
         s->uints.media_player_controls_timeout = timeout;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      retro_atomic_store_release_int(&widget_anchor, 0);
      color_grid.closing = true;
      settings_redraw = true;
      return;
   }
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      focus = (focus + (action == MENU_ACTION_UP ? 3 : 1)) % 4;
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      int step = action == MENU_ACTION_LEFT ? -1 : 1;
      if (!focus)
         scale = MAX(75, MIN(200, scale + 5*step));
      else if (focus == 1)
         seek = MAX(1, MIN(600, seek + step));
      else if (focus == 2)
         timeout = MAX(0, MIN(60, timeout + step));
   }
   if (draft != MEDIA_DRAFT(scale, seek, timeout, focus))
      retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(scale, seek, timeout, focus));
}

static void media_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, int draft)
{
   static const enum msg_hash_enums names[] = {
      MSG_MEDIA_CONTROL_SIZE, MSG_MEDIA_SEEK_STEP, MSG_MEDIA_HIDE_DELAY, MSG_RESET };
   static const enum menu_media_icon icons[] = {
      MEDIA_ICON_PLAY, MEDIA_ICON_BACK, MEDIA_ICON_FORWARD, MEDIA_ICON_STOP,
      MEDIA_ICON_PREVIOUS, MEDIA_ICON_NEXT, MEDIA_ICON_SETTINGS };
   /* Render-thread only. Regenerate masks only when the glyph size changes. */
   static uint32_t masks[7][24];
   static int cached, last_scale;
   static unsigned last_dims;
   static gfx_media_layout_t layout;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h), row = media_row_height(w, h);
   int i, side, n;
   gfx_media_rect_t *r;
   for (i = 0; i < 4; i++)
   {
      char text[128];
      int y = bar + (i+1)*row;
      uint32_t ink = i == MEDIA_ROW(draft) ? 0xff10212b : 0xffffffff;
      const char *name = msg_hash_to_str(names[i]);
      rect(ctx, dims, w/2-4*row, y, 8*row, row,
            i == MEDIA_ROW(draft) ? 0xff48d8cc : 0xff354f61);
      if (i < 3)
      {
         snprintf(text, sizeof(text), "%s  %d%s", name,
               i == 0 ? MEDIA_SCALE(draft) : i == 1 ? MEDIA_SEEK(draft) : MEDIA_TIMEOUT(draft),
               i == 0 ? "%" : " s");
         name = text;
         label(ctx, dims, w/2-3*row, y+row/2, row/2, "-", ink);
         label(ctx, dims, w/2+3*row, y+row/2, row/2, "+", ink);
      }
      label(ctx, dims, w/2, y+row/2, row/3, name, ink);
   }
   if (last_dims != dims || last_scale != MEDIA_SCALE(draft))
   {
      if (!gfx_media_preview_layout(&layout, w, h, MEDIA_SCALE(draft)))
         return;
      last_dims = dims;
      last_scale = MEDIA_SCALE(draft);
   }
   if (layout.panel.y < bar + 5*row)
      return;
   r = &layout.panel;
   rect(ctx, dims, r->x, r->y, r->w, r->h, 0xff060f14);
   label(ctx, dims, w/2, r->y + layout.unit/2, layout.unit/2, "00:24 / 01:00", 0xffffffff);
   r = &layout.timeline;
   rect(ctx, dims, r->x, r->y, r->w, r->h, 0xff354f61);
   rect(ctx, dims, r->x, r->y, r->w*2/5, r->h, 0xff48d8cc);
   side = MIN(layout.buttons[0].w, layout.unit)*3/4;
   n = MIN(side, 24);
   if (n <= 0)
      return;
   if (cached != n)
   {
      for (i = 0; i < 7; i++)
         menu_media_icon_rows(icons[i], n, masks[i]);
      cached = n;
   }
   for (i = 0; i < 7; i++)
   {
      int y, end, left;
      r = &layout.buttons[i];
      rect(ctx, dims, r->x, r->y, r->w, r->h, 0xff354f61);
      left = r->x + (r->w-side)/2;
      if (i == 1 || i == 2)
      {
         int seek = MEDIA_SEEK(draft);
         int digits = seek >= 100 ? 3 : seek >= 10 ? 2 : 1;
         int size = MAX(1, MIN(side*3/4, r->w/(digits+1)));
         int gap = MAX(1, side/8);
         int space = size*digits + gap;
         char text[8];
         if (side + space > r->w)
         {
            /* As in playback, use a signed label on narrow buttons. */
            snprintf(text, sizeof(text), "%+d", i == 1 ? -seek : seek);
            label(ctx, dims, r->x+r->w/2, r->y+r->h/2, size, text, 0xffffffff);
            continue;
         }
         snprintf(text, sizeof(text), "%d", seek);
         left += i == 1 ? -space/2 : space/2;
         label(ctx, dims, i == 1 ? left+side+gap+size*digits/2
               : left-gap-size*digits/2, r->y+r->h/2, size, text, 0xffffffff);
      }
      /* Coalesce equal scanlines before submitting rectangles. */
      for (y = 0; y < n; y = end)
      {
         uint32_t bits = masks[i][y];
         int x = 0;
         end = y + 1;
         while (end < n && masks[i][end] == bits)
            end++;
         while (bits)
         {
            int start;
            while (!(bits & 1)) { bits >>= 1; x++; }
            start = x;
            while (bits & 1) { bits >>= 1; x++; }
            rect(ctx, dims, left + start*side/n,
                  r->y + (r->h-side)/2 + y*side/n,
                  x*side/n - start*side/n, end*side/n - y*side/n, 0xffffffff);
         }
      }
   }
}
