/* Media controls share the widget canvas and its atomic draft.
 * Bits 0..7 scale, 8..17 seek, 18..23 timeout, 24..26 selected row, 27 top placement. */
#include "menu_media_controls.h"

#define MEDIA_PLACEMENT_BIT (1 << 30)
#define MEDIA_DRAFT(s,k,t,f,a) (((a)<<27) | MEDIA_PLACEMENT_BIT | (s) | ((k)<<8) | ((t)<<18) | ((f)<<24))
#define MEDIA_SCALE(d) ((d) & 255)
#define MEDIA_SEEK(d) (((d)>>8) & 1023)
#define MEDIA_TIMEOUT(d) (((d)>>18) & 63)
#define MEDIA_TOP(d) (((d)>>27) & 1)
#define MEDIA_ROW(d) (((d)>>24) & 7)

/* Menu-thread transport. Only the packed clock, track and button highlight
 * cross to the renderer. No decoder, media session or texture is needed. */
/* Start halfway through a 30-minute sample so a 600-second seek fits
 * in either direction. Keep the clock in microseconds on the menu thread.
 * At 32 ticks per second the entire timeline fits the low 16 bits. */
#define MEDIA_DEMO_MINUTES 30
#define MEDIA_DEMO_DURATION_US (MEDIA_DEMO_MINUTES * 60 * 1000000)
#define MEDIA_DEMO_TICKS_PER_SECOND 32
#define MEDIA_DEMO_TICKS (MEDIA_DEMO_MINUTES * 60 * MEDIA_DEMO_TICKS_PER_SECOND)
#define MEDIA_DEMO_HIDDEN (1 << 22)
static gfx_media_controls_t media_demo;
static retro_atomic_int_t media_demo_view;
static int64_t demo_position, demo_tick;
static int demo_track;
static bool demo_paused, demo_settings;

static bool media_demo_state(void *user, int64_t now, gfx_media_playback_state_t *out)
{
   if (!demo_paused && now > demo_tick)
      demo_position += now - demo_tick;
   demo_tick = now;
   if (demo_position >= MEDIA_DEMO_DURATION_US)
   {
      demo_position = MEDIA_DEMO_DURATION_US;
      demo_paused = true;
   }
   out->duration_us = MEDIA_DEMO_DURATION_US;
   out->position_us = demo_position;
   out->paused = demo_paused;
   out->seekable = true;
   return true;
}

static bool media_demo_pause(void *user, bool paused, int64_t now)
{
   demo_paused = paused;
   return true;
}

static bool media_demo_seek(void *user, int64_t us, int64_t now)
{
   demo_position = MAX(0, MIN(us, MEDIA_DEMO_DURATION_US));
   return true;
}

static bool media_demo_step(void *user, int direction)
{
   demo_track = (demo_track + direction + 3) % 3;
   demo_position = 0;
   return true;
}

static bool media_demo_options(void *user)
{
   demo_settings = true;
   return true;
}

static void media_demo_publish(void)
{
   int button = media_demo.row_focus ? (int)media_demo.focus :
         media_demo.held ? media_demo.hover : -1;
   int view = MEDIA_DEMO_HIDDEN;
   if (media_demo.visible || demo_paused)
   {
      int64_t us = media_demo.dragging ? media_demo.drag_us : demo_position;
      int ticks = (int)(us / (1000000 / MEDIA_DEMO_TICKS_PER_SECOND));
      view = ticks | (demo_track << 16) | (demo_paused << 18) | (MAX(0, button+1) << 19);
   }
   if (view != retro_atomic_load_acquire_int(&media_demo_view))
      retro_atomic_store_release_int(&media_demo_view, view);
}

static int media_row_height(int w, int h)
{
   return MAX(1, MIN(h/15, w/9));
}

/* Keep the settings under the pointer when switching edges. Only move
 * them if the enlarged preview needs the space. */
static int media_settings_y(const gfx_media_layout_t *layout, int h, int row, bool ready)
{
   int y = (overlay_canvas_bar(h) + h - 5*row) / 2;
   if (!ready)
      return MAX(overlay_canvas_bar(h), y);
   if (layout->top)
      return MAX(y, layout->panel.y + layout->panel.h + row/2);
   return MIN(y, layout->panel.y - 5*row - row/2);
}

static bool media_demo_update(int w, int h, int scale, int seek, int timeout, bool top, int64_t now)
{
   static gfx_media_target_t target;
   if (!target.user)
   {
      target.user = &media_demo;
      target.state = media_demo_state;
      target.seek = media_demo_seek;
      target.pause = media_demo_pause;
      target.step = media_demo_step;
      target.directions = 3;
      target.settings = media_demo_options;
   }
   target.controls_top = top;
   gfx_media_controls_configure(&media_demo, seek, timeout);
   if (media_demo.layout.top != top || media_demo.pan_width != w || media_demo.pan_height != h
         || media_demo.scale_percent != (unsigned)scale)
   {
      media_demo.scale_percent = scale;
      if (!gfx_media_controls_update(&media_demo, &target, w, h, now))
         return false;
   }
   else if (!demo_paused)
   {
      media_demo_state(NULL, now, &media_demo.playback);
      gfx_media_controls_visibility(&media_demo, now);
   }
   return media_demo.layout.panel.h + overlay_canvas_bar(h) + 6*media_row_height(w,h)
         <= h - media_demo.layout.panel.x;
}

int menu_media_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned scale = s->uints.media_player_controls_scale;
   unsigned seek = s->uints.media_player_seek_seconds;
   unsigned timeout = s->uints.media_player_controls_timeout;
   gfx_media_controls_reset(&media_demo);
   demo_position = MEDIA_DEMO_DURATION_US / 2;
   demo_track = 0;
   demo_paused = true;
   demo_settings = false;
   media_demo_publish();
   widget_latched = true;
   retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(
         scale >= 75 && scale <= 200 ? scale : 100,
         seek >= 1 && seek <= 600 ? seek : 5, timeout <= 60 ? timeout : 3, 0, s->bools.media_player_controls_top));
   return 0;
}

static void media_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int draft, int64_t now, bool mouse)
{
   int scale = MEDIA_SCALE(draft), seek = MEDIA_SEEK(draft);
   int timeout = MEDIA_TIMEOUT(draft), focus = MEDIA_ROW(draft);
   int bar = overlay_canvas_bar(h), row = media_row_height(w, h);
   bool top = MEDIA_TOP(draft);
   bool ready = media_demo_update(w, h, scale, seek, timeout, top, now);
   int first = media_settings_y(&media_demo.layout, h, row, ready);
   if (action != MENU_ACTION_NOOP)
   {
      media_demo.visible = true;
      media_demo.last_activity = now;
   }
   if (!ready && focus == 5)
      focus = 0;
   if (!down)
   {
      widget_latched = false;
      if (media_demo.held)
      {
         /* A lifted touchscreen may report (0,0). */
         gfx_media_controls_release(&media_demo, media_demo.last_x, media_demo.last_y, now);
         action = MENU_ACTION_NOOP;
      }
      /* A lifted finger must not leave the last button hovered. */
      if (ready && (mouse || media_demo.release_inhibit || media_demo.last_x >= 0))
         gfx_media_controls_pointer(&media_demo, mouse ? VIDEO_POS_X(pos) : -1,
               mouse ? VIDEO_POS_Y(pos) : -1, false, true, now);
   }
   else
   {
      int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
      /* The first tap reveals hidden controls without activating one. */
      if (ready && !widget_latched && !media_demo.visible && y >= bar
            && (y < first || y >= first + 5*row))
      {
         widget_latched = true;
         media_demo.visible = true;
         media_demo.last_activity = now;
         media_demo_publish();
         return;
      }
      if (!widget_latched)
      {
         media_demo.visible = true;
         media_demo.last_activity = now;
      }
      if (ready && (media_demo.held ||
            (!widget_latched && y >= media_demo.layout.panel.y
             && y < media_demo.layout.panel.y + media_demo.layout.panel.h)))
      {
         widget_latched = true;
         media_demo.row_focus = false;
         gfx_media_controls_pointer(&media_demo, x, y, true, true, now);
         media_demo_publish();
         return;
      }
      if (widget_latched)
      {
         media_demo_publish();
         return;
      }
      widget_latched = true;
      if (y < bar && x < w/4)
         action = MENU_ACTION_CANCEL;
      else if (y < bar && x >= 3*w/4)
      {
         focus = 0;
         action = MENU_ACTION_OK;
      }
      else if (y >= first && y < first + 5*row
            && x >= w/2 - 4*row && x < w/2 + 4*row)
      {
         focus = (y-first)/row;
         action = focus == 4 ? MENU_ACTION_START :
               x < w/2 - 2*row ? MENU_ACTION_LEFT :
               x >= w/2 + 2*row ? MENU_ACTION_RIGHT : MENU_ACTION_NOOP;
      }
      else
         return;
   }
   if (focus == 5 && (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT
         || action == MENU_ACTION_OK))
   {
      media_demo.row_focus = true;
      gfx_media_controls_action(&media_demo, action == MENU_ACTION_LEFT
            ? GFX_MEDIA_PREVIOUS : action == MENU_ACTION_RIGHT
            ? GFX_MEDIA_NEXT : GFX_MEDIA_ACTIVATE, now);
      action = MENU_ACTION_NOOP;
   }
   if (demo_settings)
   {
      demo_settings = false;
      focus = 0;
   }
   if (action == MENU_ACTION_START || (action == MENU_ACTION_OK && focus == 4))
   {
      scale = 100;
      seek = 5;
      timeout = 3;
      top = false;
      focus = 0;
   }
   else if (action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL)
   {
      settings_t *s = config_get_ptr();
      if (action == MENU_ACTION_OK && (s->uints.media_player_controls_scale != (unsigned)scale
            || s->uints.media_player_seek_seconds != (unsigned)seek
            || s->uints.media_player_controls_timeout != (unsigned)timeout
            || s->bools.media_player_controls_top != top))
      {
         s->uints.media_player_controls_scale = scale;
         s->uints.media_player_seek_seconds = seek;
         s->uints.media_player_controls_timeout = timeout;
         s->bools.media_player_controls_top = top;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      retro_atomic_store_release_int(&widget_anchor, 0);
      color_grid.closing = true;
      settings_redraw = true;
      return;
   }
   else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
   {
      int rows = ready ? 6 : 5;
      focus = (focus + (action == MENU_ACTION_UP ? rows-1 : 1)) % rows;
   }
   else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
   {
      int step = action == MENU_ACTION_LEFT ? -1 : 1;
      if (!focus)
         scale = MAX(75, MIN(200, scale + 5*step));
      else if (focus == 1)
         seek = MAX(1, MIN(600, seek + step));
      else if (focus == 2)
         timeout = MAX(0, MIN(60, timeout + step));
      else if (focus == 3)
         top = !top;
   }
   media_demo.row_focus = focus == 5;
   media_demo_publish();
   if (draft != MEDIA_DRAFT(scale, seek, timeout, focus, top))
      retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(scale, seek, timeout, focus, top));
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
   static bool cached_paused;
   static unsigned last_dims;
   static gfx_media_layout_t layout;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h), row = media_row_height(w, h);
   bool top = MEDIA_TOP(draft);
   int first;
   bool ready;
   int i, side, n;
   int view = retro_atomic_load_acquire_int(&media_demo_view);
   unsigned ticks = view & 65535;
   unsigned seconds = ticks / MEDIA_DEMO_TICKS_PER_SECOND;
   bool paused = (view & (1 << 18)) != 0;
   char clock_text[32];
   gfx_media_rect_t *r;
   if (last_dims != dims || last_scale != MEDIA_SCALE(draft) || layout.top != top)
   {
      if (gfx_media_preview_layout(&layout, w, h, MEDIA_SCALE(draft), top))
      {
         last_dims = dims;
         last_scale = MEDIA_SCALE(draft);
      }
   }
   ready = last_dims == dims && layout.panel.h + bar + 6*row <= h - layout.panel.x;
   first = media_settings_y(&layout, h, row, ready);
   for (i = 0; i < 5; i++)
   {
      char text[128];
      int y = first + i*row;
      uint32_t ink = i == MEDIA_ROW(draft) ? 0xff10212b : 0xffffffff;
      const char *name = msg_hash_to_str(i == 3
            ? (top ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP
                   : MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM)
            : names[i == 4 ? 3 : i]);
      rect(ctx, dims, w/2-4*row, y, 8*row, row,
            i == MEDIA_ROW(draft) ? 0xff48d8cc : 0xff354f61);
      if (i == 3)
      {
         label(ctx, dims, w/2-3*row, y+row/2, row/2, "<", ink);
         label(ctx, dims, w/2+3*row, y+row/2, row/2, ">", ink);
      }
      else if (i < 3)
      {
         if (i == 2 && !MEDIA_TIMEOUT(draft))
            snprintf(text, sizeof(text), "%s  %s", name, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF));
         else
            snprintf(text, sizeof(text), "%s  %d%s", name,
                  i == 0 ? MEDIA_SCALE(draft) : i == 1 ? MEDIA_SEEK(draft) : MEDIA_TIMEOUT(draft),
                  i == 0 ? "%" : " s");
         name = text;
         label(ctx, dims, w/2-3*row, y+row/2, row/2, "-", ink);
         label(ctx, dims, w/2+3*row, y+row/2, row/2, "+", ink);
      }
      label(ctx, dims, w/2, y+row/2, row/3, name, ink);
   }
   if (!ready)
      return;
   if (view & MEDIA_DEMO_HIDDEN)
   {
      int mid = layout.panel.y + layout.panel.h/2;
      label(ctx, dims, w/2, mid, MIN(row/3, layout.unit),
            msg_hash_to_str(MSG_MEDIA_SHOW_CONTROLS), 0xff48d8cc);
      return;
   }
   r = &layout.panel;
   rect(ctx, dims, r->x, r->y, r->w, r->h, 0xff060f14);
   snprintf(clock_text, sizeof(clock_text), "%d/3    %02u:%02u / %02d:00",
         1+((view >> 16) & 3), seconds/60, seconds%60, MEDIA_DEMO_MINUTES);
   label(ctx, dims, w/2, r->y + layout.unit/2, MIN(w/14, layout.unit/2), clock_text, 0xffffffff);
   r = &layout.timeline;
   rect(ctx, dims, r->x, r->y, r->w, r->h, 0xff354f61);
   if (ticks)
      rect(ctx, dims, r->x, r->y, MAX(1u, r->w*ticks/MEDIA_DEMO_TICKS), r->h, 0xff48d8cc);
   side = MIN(layout.buttons[0].w, layout.unit)*3/4;
   n = MIN(side, 24);
   if (n <= 0)
      return;
   if (cached != n || cached_paused != paused)
   {
      menu_media_icon_rows(paused ? MEDIA_ICON_PLAY : MEDIA_ICON_PAUSE, n, masks[0]);
      cached_paused = paused;
      if (cached != n)
         for (i = 1; i < 7; i++)
            menu_media_icon_rows(icons[i], n, masks[i]);
      cached = n;
   }
   for (i = 0; i < 7; i++)
   {
      int y, end, left;
      r = &layout.buttons[i];
      rect(ctx, dims, r->x, r->y, r->w, r->h,
            (view >> 19) == i+1 ? 0xff087972 : 0xff354f61);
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
