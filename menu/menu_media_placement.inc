/* Media controls share the widget canvas and its atomic draft.
 * Bits 0..7 scale, 8..17 seek, 18..23 timeout, 24..26 selected row, 27 top placement. */
#include "menu_media_controls.h"

#define MEDIA_PLACEMENT_BIT (1 << 30)
#define MEDIA_LIVE_BIT (1 << 28)
#define MEDIA_DRAFT(s,k,t,f,a,live) ((live) | ((a)<<27) | MEDIA_PLACEMENT_BIT | (s) | ((k)<<8) | ((t)<<18) | ((f)<<24))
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
#define MEDIA_DEMO_HIDDEN (1 << 30)
static gfx_media_controls_t media_demo;
static retro_atomic_int_t media_demo_view, media_demo_button;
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
      view = ticks | (demo_track << 16) | (demo_paused << 18);
   }
   retro_atomic_store_release_int(&media_demo_button, button);
   if (view != retro_atomic_load_acquire_int(&media_demo_view))
      retro_atomic_store_release_int(&media_demo_view, view);
}

static int media_row_height(int w, int h)
{
   return MAX(1, MIN(h/15, w/9));
}

/* Leave space between the arrows for fixed-width bitmap labels without
 * making the five settings rows any taller on a small framebuffer. */
static int media_column_width(int w, int row)
{
   return MAX(row, MIN(32, w/9));
}

static int media_label_height(int size, menu_grid_span_t blend)
{
   return blend ? MAX(11, size) : size;
}

/* Keep the settings under the pointer when switching edges. Only move
 * them if the enlarged preview needs the space. */
static int media_settings_y(const gfx_media_layout_t *layout, int h, int row, bool ready)
{
   int y = (overlay_canvas_bar(h) + h - 5*row) / 2;
   if (!ready || layout->panel.h + overlay_canvas_bar(h) + 6*row > h-layout->panel.x)
      return MAX(overlay_canvas_bar(h), y);
   if (layout->top)
      return MAX(y, layout->panel.y + layout->panel.h + row/2);
   return MIN(y, layout->panel.y - 5*row - row/2);
}

static bool media_edit_target(gfx_media_target_t *target);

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
   if (media_edit_target(&target) || target.style != media_demo.target.style ||
         memcmp(target.appearance, media_demo.target.appearance, sizeof(target.appearance)) ||
         memcmp(target.shortcut, media_demo.target.shortcut, sizeof(target.shortcut)) ||
         memcmp(target.placement, media_demo.target.placement, sizeof(target.placement)) ||
         media_demo.layout.top != top || media_demo.pan_width != w || media_demo.pan_height != h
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
   return media_demo.layout.unit > 0;
}

#include "menu_media_arrange.inc"

/* The menu thread owns the revisions. Only availability is needed for
 * drawing. Exclude cursor movement, playback and toolbar focus. */
struct media_revision
{
   int draft, style;
   int count;
};
static struct media_revision media_history[MEDIA_HISTORY_SIZE];
static unsigned media_first, media_cursor, media_last, media_history_held;
static int media_history_pending;
static retro_atomic_int_t media_history_actions;

static void media_capture(struct media_revision *rev, int draft)
{
   int i;
   unsigned index = (unsigned)(rev - media_history);
   rev->draft = draft & ~(7 << 24);
   rev->style = retro_atomic_load_acquire_int(&media_edit_style);
   rev->count = media_slot_count();
   for (i = 0; i < rev->count; i++)
      media_element(i)->history[index] = media_read_element(i);
}

static void media_record(int draft)
{
   unsigned index = media_cursor % MEDIA_HISTORY_SIZE;
   const struct media_revision *rev = &media_history[index];
   int i;
   if (rev->draft == (draft & ~(7 << 24)) &&
         rev->style == retro_atomic_load_acquire_int(&media_edit_style))
   {
      for (i = 0; i < media_slot_count(); i++)
      {
         gfx_media_shortcut_t item = media_read_element(i);
         if (i < rev->count ? memcmp(&item, &media_element(i)->history[index], sizeof(item)) :
               (item.placement || item.appearance || item.binding))
            break;
      }
      if (i == media_slot_count())
         return;
   }
   media_last = ++media_cursor;
   if (media_cursor - media_first >= MEDIA_HISTORY_SIZE)
      media_first++;
   media_capture(&media_history[media_cursor % MEDIA_HISTORY_SIZE], draft);
   retro_atomic_store_release_int(&media_history_actions, 1);
}

static void media_restore(int draft, int state, bool redo)
{
   const struct media_revision *rev;
   int i;
   if (redo ? media_cursor == media_last : media_cursor == media_first)
      return;
   if (redo)
      media_cursor++;
   else
      media_cursor--;
   rev = &media_history[media_cursor % MEDIA_HISTORY_SIZE];
   for (i = 0; i < media_slot_count(); i++)
      media_write_element(i, i < rev->count ?
            &media_element(i)->history[media_cursor % MEDIA_HISTORY_SIZE] : NULL);
   retro_atomic_store_release_int(&media_edit_style, rev->style);
   gfx_media_controls_cancel_pointer(&media_demo);
   media_demo.visible = true;
   if (MEDIA_EDIT_PROP(state) == MP_INTERVAL)
   {
      unsigned binding = media_edit_binding(MEDIA_EDIT_SLOT(state)) & 15;
      if (binding != MEDIA_SLOT_BACK && binding != MEDIA_SLOT_FORWARD)
         state = (state & ~MEDIA_EDIT_PROP_MASK) | MEDIA_EDIT_PROPERTY(MP_ACTION);
   }
   retro_atomic_store_release_int(&media_edit_view, MEDIA_EDIT_CLOSE(state));
   retro_atomic_store_release_int(&widget_anchor, rev->draft | (draft & (7 << 24)));
   retro_atomic_store_release_int(&media_history_actions,
         (media_cursor != media_first) | ((media_cursor != media_last) << 1));
   media_demo_publish();
}

bool menu_media_placement_history(bool down, unsigned code, bool command, bool shift)
{
   unsigned bit = code == RETROK_z ? 1 : 2;
   if (!(retro_atomic_load_acquire_int(&widget_anchor) & MEDIA_PLACEMENT_BIT))
      return false;
   if (!down)
   {
      bool held = (media_history_held & bit) != 0;
      media_history_held &= ~bit;
      return held;
   }
   if (!command)
      return false;
   if (!(media_history_held & bit))
      media_history_pending = (code == RETROK_y || shift) ? 1 : -1;
   media_history_held |= bit;
   return true;
}

/* A quick press and release can both arrive between two menu polls.
 * Keep the edge for the menu thread, retaining polling for drivers
 * without keyboard events. Ignore key repeats until release. */
static bool media_delete_pending, media_delete_key_down;
static retro_atomic_int_t media_press_pos;
#ifdef HAVE_HOME_PLACEMENT
static retro_atomic_int_t grid_sidebar_capture;

/* A quick drag can cross several rows before the first mouse poll. */
void menu_grid_sidebar_capture(bool enabled)
{
   retro_atomic_store_release_int(&grid_sidebar_capture, enabled);
}
#endif

void menu_media_placement_press(unsigned pos)
{
#ifdef HAVE_HOME_PLACEMENT
   if (menu_grid_placement_active() || retro_atomic_load_acquire_int(&grid_sidebar_capture))
      retro_atomic_store_release_int(&media_press_pos, (int)pos);
   else
#endif
   if ((retro_atomic_load_acquire_int(&widget_anchor) & MEDIA_PLACEMENT_BIT) &&
         (retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_ACTIVE))
      retro_atomic_store_release_int(&media_press_pos, (int)pos);
}

/* Capture the first sample in window coordinates, before the menu
 * converts it to a viewport or software framebuffer position. */
static unsigned media_mouse_position(unsigned pos, bool down)
{
   if ((retro_atomic_load_acquire_int(&widget_anchor) & MEDIA_PLACEMENT_BIT)
#ifdef HAVE_HOME_PLACEMENT
         || menu_grid_placement_active() || retro_atomic_load_acquire_int(&grid_sidebar_capture)
#endif
      )
   {
      int press = retro_atomic_exchange_int(&media_press_pos, -1);
      if (down && !widget_latched && press != -1 &&
            VIDEO_POS_X(press) >= 0 && VIDEO_POS_Y(press) >= 0)
         return (unsigned)press;
   }
   return pos;
}

bool menu_media_placement_delete(bool down)
{
   if (!(retro_atomic_load_acquire_int(&widget_anchor) & MEDIA_PLACEMENT_BIT))
      return false;
   if (down && !media_delete_key_down &&
         (retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_ACTIVE))
      media_delete_pending = true;
   media_delete_key_down = down;
   return true;
}

bool menu_media_placement_active(void)
{
   return (retro_atomic_load_acquire_int(&widget_anchor) & MEDIA_PLACEMENT_BIT) != 0;
}

int menu_media_placement_start(bool playback)
{
   settings_t *s = config_get_ptr();
   unsigned scale = s->uints.media_player_controls_scale;
   unsigned seek = s->uints.media_player_seek_seconds;
   unsigned timeout = s->uints.media_player_controls_timeout;
   gfx_media_controls_reset(&media_demo);
   if (!media_edit_open(s))
      return -1;
   retro_atomic_store_release_int(&media_press_pos, -1);
   media_delete_pending = media_delete_key_down = false;
   demo_position = MEDIA_DEMO_DURATION_US / 2;
   demo_track = 0;
   demo_paused = true;
   demo_settings = false;
   media_demo_publish();
   widget_latched = true;
   media_first = media_cursor = media_last = media_history_held = 0;
   media_history_pending = 0;
   retro_atomic_store_release_int(&media_history_actions, 0);
   retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(
         scale >= 75 && scale <= 200 ? scale : 100,
         seek >= 1 && seek <= 600 ? seek : 5, timeout <= 60 ? timeout : 3, 0, s->bools.media_player_controls_top,
         playback ? MEDIA_LIVE_BIT : 0));
   media_capture(&media_history[0], retro_atomic_load_acquire_int(&widget_anchor));
   return 0;
}

int menu_media_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   return menu_media_placement_start(false);
}

static void media_placement_input(enum menu_action action, int w, int h,
      bool down, unsigned pos, int draft, int64_t now, bool mouse, bool right, bool del)
{
   int scale = MEDIA_SCALE(draft), seek = MEDIA_SEEK(draft);
   int timeout = MEDIA_TIMEOUT(draft), focus = MEDIA_ROW(draft);
   int bar = overlay_canvas_bar(h), row = media_row_height(w, h);
   bool top = MEDIA_TOP(draft);
   int col = media_column_width(w, row);
   bool ready = media_demo_update(w, h, scale, seek, timeout, top, now);
   int first = media_settings_y(&media_demo.layout, h, row, ready);
   int state = retro_atomic_load_acquire_int(&media_edit_view);
   bool changed;
   {
      int x = VIDEO_POS_X(pos);
      int request = media_history_pending;
      if (!(state & MEDIA_EDIT_DRAG))
      {
         if (!down && (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN))
            request = action == MENU_ACTION_SCROLL_UP ? -1 : 1;
         if (down && !widget_latched && !(state & MEDIA_EDIT_POPUP) &&
               retro_atomic_load_acquire_int(&media_history_actions) &&
               VIDEO_POS_Y(pos) >= 0 && VIDEO_POS_Y(pos) < bar &&
               x >= w/4 && x < 3*w/4 && (x < 7*w/16 || x >= 9*w/16))
            request = x < w/2 ? -1 : 1;
         if (request)
         {
            widget_latched = down;
            media_history_pending = 0;
            media_delete_pending = false;
            media_restore(draft, state, request > 0);
            return;
         }
      }
   }
   del = del || media_delete_pending;
   media_delete_pending = false;
   changed = (down && !widget_latched) || del || action != MENU_ACTION_NOOP ||
         (state & MEDIA_EDIT_DRAG);
   if (media_edit_input(&action, w, h, down, pos, first, row, &focus, ready, mouse, right, del, now))
   {
      media_demo.visible = true;
      media_demo_publish();
      if (changed && !(retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_DRAG))
         media_record(MEDIA_DRAFT(scale, seek, timeout, focus, top, draft & MEDIA_LIVE_BIT));
      retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(scale, seek, timeout, focus, top, draft & MEDIA_LIVE_BIT));
      return;
   }
   if (ready && (retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_CLEAR))
      first = h;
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
            (!widget_latched && y >= bar &&
             !(y >= first && y < first+5*row && x >= w/2-4*col && x < w/2+4*col))))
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
            && x >= w/2 - 4*col && x < w/2 + 4*col)
      {
         focus = (y-first)/row;
         action = focus == 4 ? MENU_ACTION_START :
               x < w/2 - 2*col ? MENU_ACTION_LEFT :
               x >= w/2 + 2*col ? MENU_ACTION_RIGHT : MENU_ACTION_NOOP;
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
      media_edit_reset();
      scale = 100;
      seek = 5;
      timeout = 3;
      top = false;
      focus = 0;
   }
   else if (action == MENU_ACTION_OK || action == MENU_ACTION_CANCEL)
   {
      settings_t *s = config_get_ptr();
      if (action == MENU_ACTION_OK && !media_edit_apply(s))
         return;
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
   if (draft != MEDIA_DRAFT(scale, seek, timeout, focus, top, draft & MEDIA_LIVE_BIT) ||
         action == MENU_ACTION_START || action == MENU_ACTION_OK)
   {
      media_record(MEDIA_DRAFT(scale, seek, timeout, focus, top, draft & MEDIA_LIVE_BIT));
      retro_atomic_store_release_int(&widget_anchor, MEDIA_DRAFT(scale, seek, timeout, focus, top, draft & MEDIA_LIVE_BIT));
   }
}

static void media_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, int draft, menu_grid_span_t blend)
{
   static const enum msg_hash_enums names[] = {
      MSG_MEDIA_CONTROL_SIZE, MSG_MEDIA_SEEK_STEP, MSG_MEDIA_HIDE_DELAY, MSG_RESET };
   gfx_media_layout_t layout;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int row = media_row_height(w, h);
   bool top = MEDIA_TOP(draft);
   int col = media_column_width(w, row);
   int i, first;
   int view = retro_atomic_load_acquire_int(&media_demo_view);
   bool ready = gfx_media_preview_layout(&layout, w, h, MEDIA_SCALE(draft), top);
   int edit = retro_atomic_load_acquire_int(&media_edit_view);
   first = media_settings_y(&layout, h, row, ready);
   if (ready)
      media_edit_draw(ctx, dims, rect, label, draft, view, &layout, edit, blend);
   if (ready && (edit & MEDIA_EDIT_POPUP))
   {
      if (edit & MEDIA_EDIT_SLIDER)
         media_slider_draw(ctx, dims, rect, label, edit, row, blend);
      else
         media_popup_draw(ctx, dims, rect, label, edit, row, blend);
      return;
   }
   if (ready && (edit & (MEDIA_EDIT_DRAG | MEDIA_EDIT_CLEAR)))
      return;
   for (i = 0; i < 5; i++)
   {
      char text[128];
      int y = first + i*row;
      uint32_t ink = i == MEDIA_ROW(draft) ? 0xff10212b : 0xffffffff;
      const char *name = msg_hash_to_str(i == 3
            ? (top ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP
                   : MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM)
            : names[i == 4 ? 3 : i]);
      rect(ctx, dims, w/2-4*col, y, 8*col, row,
            i == MEDIA_ROW(draft) ? 0xff48d8cc : 0xff354f61);
      if (edit & MEDIA_EDIT_ACTIVE)
      {
         media_edit_label(text, sizeof(text), i, edit);
         name = text;
         if (i < 3)
         {
            label(ctx, dims, w/2-3*col, y+row/2, media_label_height(row/2, blend), "<", ink);
            label(ctx, dims, w/2+3*col, y+row/2, media_label_height(row/2, blend), ">", ink);
         }
      }
      else if (i == 4 && ready)
      {
         label(ctx, dims, w/2-2*col, y+row/2, media_label_height(row/3, blend), msg_hash_to_str(MSG_MEDIA_LAYOUT_EDIT), ink);
         label(ctx, dims, w/2+2*col, y+row/2, media_label_height(row/3, blend), name, ink);
         continue;
      }
      else if (i == 3)
      {
         label(ctx, dims, w/2-3*col, y+row/2, media_label_height(row/2, blend), "<", ink);
         label(ctx, dims, w/2+3*col, y+row/2, media_label_height(row/2, blend), ">", ink);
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
         label(ctx, dims, w/2-3*col, y+row/2, media_label_height(row/2, blend), "-", ink);
         label(ctx, dims, w/2+3*col, y+row/2, media_label_height(row/2, blend), "+", ink);
      }
      label(ctx, dims, w/2, y+row/2, media_label_height(row/3, blend), name, ink);
   }
}
