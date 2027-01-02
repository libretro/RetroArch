/* The menu and renderer share one atomic draft. Low byte: target and
 * position. Volume packs height, rounding, focus and sample above it. */
/* The picker borrows the menu-thread draft. Publish only the selected RGB
 * to the renderer, so it never needs to follow the picker pointer. */
static unsigned widget_panel_rgb;
static retro_atomic_int_t widget_panel_swatch;
static unsigned widget_system_rgb;
static retro_atomic_int_t widget_system_swatch;

/* Statistics inherit the OSD color until a custom swatch is saved. */
static unsigned widget_panel_display_rgb(void)
{
   if (widget_panel_rgb > 0xffffff)
   {
      const settings_t *s = config_get_ptr();
      return ((unsigned)(s->floats.video_msg_color_r * 255) << 16)
           | ((unsigned)(s->floats.video_msg_color_g * 255) << 8)
           | (unsigned)(s->floats.video_msg_color_b * 255);
   }
   return widget_panel_rgb;
}

static bool widget_palette_open(void)
{
   return color_grid.draft == &widget_panel_rgb || color_grid.draft == &widget_system_rgb;
}

/* Rounding is 0..100, leaving bit 23 free for another target. */
#define WIDGET_UNLOCK_BIT (1 << 23)
#define WIDGET_TARGET_MASK (0xf0 | WIDGET_UNLOCK_BIT)
#define VOLUME_HEIGHT(d) (((d) >> 8) & 255)
#define VOLUME_ROUNDING(d) (((d) >> 16) & 127)
#define WIDGET_FOCUS(d) (((d) >> 24) & 7)
#define WIDGET_SAMPLE(d) (((d) >> 27) & 7)
#define WIDGET_STYLE_DRAFT(p,h,r,f) ((p) | ((h) << 8) | ((r) << 16) | ((f) << 24))
#define WIDGET_SHOT_BIT 128
#define WIDGET_LOAD_BIT 64
#define WIDGET_BANNER_BITS (WIDGET_LOAD_BIT | WIDGET_SHOT_BIT)
#define WIDGET_NOTIFICATION_BIT 32
#define WIDGET_CORE_MESSAGE_BIT 16
/* Tracker and unlock editors share the six-anchor, two-color layout. */
#define WIDGET_TRACKER_TARGET (WIDGET_UNLOCK_BIT | WIDGET_CORE_MESSAGE_BIT)
/* Composite targets share the single-color controls. */
#define WIDGET_PLAYBACK_TARGET (WIDGET_CORE_MESSAGE_BIT | WIDGET_LOAD_BIT)
#define WIDGET_STATUS_TARGET (WIDGET_CORE_MESSAGE_BIT | WIDGET_NOTIFICATION_BIT)
#define WIDGET_STATS_TARGET (WIDGET_CORE_MESSAGE_BIT | WIDGET_SHOT_BIT)
#define WIDGET_POSITION_MASK 15
#include "menu_media_placement.inc"

/* Menu-thread history. Only availability crosses to the toolbar.
 * Keep focus and preview samples independent of persistent edits. */
#define WIDGET_HISTORY_SIZE 32
#ifdef HAVE_HOME_PLACEMENT
#define WIDGET_HOME_TARGET 0xf1
#define WIDGET_GRID_TARGET 0xf2
#define WIDGET_IMAGE_TARGET 0xf3
static unsigned image_values[10];
static int grid_values, grid_slider, grid_track;
static retro_atomic_int_t grid_preview;
static int home_scale;
static bool home_detailed;
static unsigned home_shapes;
static char home_order[MENU_HOME_SHORTCUTS + 1];
#endif
struct widget_revision
{
   int style;
   unsigned panel, system;
#ifdef HAVE_HOME_PLACEMENT
   unsigned image[10];
   int layout, slider, track;
   int scale;
   char order[MENU_HOME_SHORTCUTS + 1];
   unsigned shapes;
   bool detailed;
#endif
};
static struct widget_revision widget_history[WIDGET_HISTORY_SIZE];
static unsigned widget_cursor, widget_first, widget_last;
static retro_atomic_int_t widget_history_actions;
static bool widget_dragging;

static void widget_history_record(int draft)
{
   struct widget_revision *prev = &widget_history[widget_cursor % WIDGET_HISTORY_SIZE];
   struct widget_revision current;
#ifdef HAVE_HOME_PLACEMENT
   memcpy(current.image, image_values, sizeof(image_values));
   if (draft == WIDGET_IMAGE_TARGET && !memcmp(prev->image, image_values, sizeof(image_values)))
      return;
   current.layout = grid_values;
   current.slider = grid_slider;
   current.track = grid_track;
   if (draft == WIDGET_GRID_TARGET && prev->layout == grid_values && prev->slider == grid_slider
         && prev->track == grid_track)
      return;
   current.scale = home_scale;
   current.detailed = home_detailed;
   current.shapes = home_shapes;
   memcpy(current.order, home_order, sizeof(home_order));
   if (draft == WIDGET_HOME_TARGET && prev->scale == current.scale
         && prev->shapes == current.shapes
         && prev->detailed == current.detailed
         && !memcmp(prev->order, current.order, sizeof(home_order)))
      return;
#endif
   current.style = draft & 0xffffff;
   current.panel = widget_panel_rgb;
   current.system = widget_system_rgb;
   if (
#ifdef HAVE_HOME_PLACEMENT
         draft != WIDGET_HOME_TARGET && draft != WIDGET_GRID_TARGET && draft != WIDGET_IMAGE_TARGET &&
#endif
         prev->style == current.style && prev->panel == current.panel
         && prev->system == current.system)
      return;
   widget_last = ++widget_cursor;
   if (widget_last - widget_first >= WIDGET_HISTORY_SIZE)
      widget_first++;
   widget_history[widget_cursor % WIDGET_HISTORY_SIZE] = current;
   retro_atomic_store_release_int(&widget_history_actions, 1);
}

static void widget_history_begin(int draft)
{
   widget_first = widget_cursor = widget_last = 0;
#ifdef HAVE_HOME_PLACEMENT
   memcpy(widget_history[0].image, image_values, sizeof(image_values));
   widget_history[0].layout = grid_values;
   widget_history[0].slider = grid_slider;
   widget_history[0].track = grid_track;
   widget_history[0].scale = home_scale;
   widget_history[0].detailed = home_detailed;
   widget_history[0].shapes = home_shapes;
   memcpy(widget_history[0].order, home_order, sizeof(home_order));
#endif
   widget_history[0].style = draft & 0xffffff;
   widget_history[0].panel = widget_panel_rgb;
   widget_history[0].system = widget_system_rgb;
   widget_dragging = false;
   widget_latched = true;
   retro_atomic_store_release_int(&widget_history_actions, 0);
   retro_atomic_store_release_int(&widget_anchor, draft);
}

static void widget_history_step(int draft, bool redo)
{
   const struct widget_revision *entry;
   if (redo ? widget_cursor == widget_last : widget_cursor == widget_first)
      return;
   if (redo)
      widget_cursor++;
   else
      widget_cursor--;
   entry = &widget_history[widget_cursor % WIDGET_HISTORY_SIZE];
#ifdef HAVE_HOME_PLACEMENT
   if (draft == WIDGET_GRID_TARGET)
   {
      grid_values = entry->layout;
      grid_slider = entry->slider;
      grid_track = entry->track;
   }
   if (draft == WIDGET_IMAGE_TARGET)
      memcpy(image_values, entry->image, sizeof(image_values));
   if (draft == WIDGET_HOME_TARGET)
   {
      home_scale = entry->scale;
      home_detailed = entry->detailed;
      home_shapes = entry->shapes;
      memcpy(home_order, entry->order, sizeof(home_order));
   }
#endif
   widget_panel_rgb = entry->panel;
   widget_system_rgb = entry->system;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
   retro_atomic_store_release_int(&widget_anchor, (draft & ~0xffffff) | entry->style);
   retro_atomic_store_release_int(&widget_history_actions,
         (widget_cursor != widget_first ? 1 : 0) | (widget_cursor != widget_last ? 2 : 0));
}

#ifdef HAVE_HOME_PLACEMENT
#include "menu_home_placement.inc"
#include "menu_grid_placement.inc"
#include "menu_image_placement.inc"
#endif

/* The canvas numbers its perimeter 1..8. Achievements use two rows
 * of three, with no middle-left or middle-right anchors. */
static int widget_achievement_position(unsigned anchor)
{
   return anchor < 3 ? anchor + 1 : anchor < 6 ? anchor + 3 : 1;
}

int menu_tracker_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned anchor = s->uints.widget_tracker_position;
   widget_panel_rgb = s->uints.widget_tracker_score_color & 0xffffff;
   widget_system_rgb = s->uints.widget_tracker_progress_color & 0xffffff;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
   widget_history_begin(WIDGET_TRACKER_TARGET | widget_achievement_position(
         anchor < 6 ? anchor : DEFAULT_WIDGET_TRACKER_POSITION));
   return 0;
}

int menu_unlock_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   widget_panel_rgb = s->uints.widget_unlock_title_color & 0xffffff;
   widget_system_rgb = s->uints.widget_unlock_name_color & 0xffffff;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
   widget_history_begin(WIDGET_UNLOCK_BIT |
         widget_achievement_position(s->uints.cheevos_appearance_anchor));
   return 0;
}

int menu_shot_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_shot_position;
   widget_panel_rgb = s->uints.widget_shot_title_color & 0xffffff;
   widget_system_rgb = s->uints.widget_shot_name_color & 0xffffff;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
   widget_history_begin(WIDGET_SHOT_BIT |
         (pos >= 1 && pos <= 3 ? pos : DEFAULT_WIDGET_SHOT_POSITION));
   return 0;
}

int menu_load_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_load_position;
   widget_panel_rgb = s->uints.widget_load_title_color & 0xffffff;
   widget_system_rgb = s->uints.widget_load_system_color & 0xffffff;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
   widget_history_begin(WIDGET_LOAD_BIT |
         (pos >= 1 && pos <= 3 ? pos : 2));
   return 0;
}

int menu_notification_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_notification_position;
   widget_panel_rgb = s->uints.widget_notification_color & 0xffffff;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_begin(WIDGET_NOTIFICATION_BIT | (1 << 27) |
         (pos >= 6 && pos <= 8 ? pos : RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT));
   return 0;
}

int menu_playback_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_playback_position;
   widget_panel_rgb = s->uints.widget_playback_color;
   if (widget_panel_rgb > 0xffffff)
      widget_panel_rgb = DEFAULT_WIDGET_PLAYBACK_COLOR;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_begin(WIDGET_PLAYBACK_TARGET |
         (pos == 1 || pos == 6 || pos == 8 ? pos : DEFAULT_WIDGET_PLAYBACK_POSITION));
   return 0;
}

int menu_status_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_status_position;
   widget_panel_rgb = s->uints.widget_status_color;
   if (widget_panel_rgb > 0xffffff)
      widget_panel_rgb = DEFAULT_WIDGET_STATUS_COLOR;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_begin(WIDGET_STATUS_TARGET |
         (pos >= 1 && pos <= 8 ? pos : DEFAULT_WIDGET_STATUS_POSITION));
   return 0;
}

int menu_stats_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_stats_position;
   widget_panel_rgb = s->uints.widget_stats_color;
   if (widget_panel_rgb > 0xffffff)
      widget_panel_rgb = DEFAULT_WIDGET_STATS_COLOR;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_begin(WIDGET_STATS_TARGET |
         (pos >= 1 && pos <= 3 ? pos : DEFAULT_WIDGET_STATS_POSITION));
   return 0;
}

int menu_core_message_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_core_message_position;
   widget_panel_rgb = s->uints.widget_core_message_color & 0xffffff;
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_begin(WIDGET_CORE_MESSAGE_BIT |
         (pos >= 1 && pos <= 8 ? pos : RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT));
   return 0;
}

int menu_widget_placement_open(const char *path, const char *label,
      unsigned type, size_t idx, size_t entry_idx)
{
   settings_t *s = config_get_ptr();
   unsigned pos = s->uints.widget_volume_position;
   unsigned height = MAX(50u, MIN(150u, s->uints.widget_volume_height));
   unsigned rounding = MIN(100u, s->uints.widget_volume_rounding);
   widget_panel_rgb = ((s->uints.widget_volume_red & 255) << 16)
              | ((s->uints.widget_volume_green & 255) << 8)
              | (s->uints.widget_volume_blue & 255);
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_begin(WIDGET_STYLE_DRAFT(pos >= 1 && pos <= 8
         ? pos : 1, height, rounding, 0));
   return 0;
}

bool menu_widget_placement_preview(video_frame_info_t *frame)
{
   int pos = retro_atomic_load_acquire_int(&widget_anchor);
   if (!pos)
      return false;
#ifdef HAVE_HOME_PLACEMENT
   if (pos == WIDGET_HOME_TARGET || pos == WIDGET_GRID_TARGET || pos == WIDGET_IMAGE_TARGET)
      return true;
#endif
   if ((pos & MEDIA_PLACEMENT_BIT) || widget_palette_open())
      return true;
   if ((pos & WIDGET_TARGET_MASK) == WIDGET_PLAYBACK_TARGET)
   {
      frame->widget_playback_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_playback_color = widget_panel_rgb;
      frame->widget_preview_sample = (uint8_t)WIDGET_SAMPLE(pos);
      frame->widget_playback_placing = true;
      frame->statistics_show = false;
      return true;
   }
   if ((pos & WIDGET_TARGET_MASK) == WIDGET_STATUS_TARGET)
   {
      frame->widget_status_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_status_color = widget_panel_rgb;
      frame->widget_preview_sample = (uint8_t)WIDGET_SAMPLE(pos);
      frame->widget_status_placing = true;
      frame->statistics_show = false;
      return true;
   }
   if ((pos & WIDGET_TARGET_MASK) == WIDGET_STATS_TARGET)
   {
      frame->widget_stats_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_stats_color = widget_panel_display_rgb();
      frame->widget_stats_placing = true;
      frame->statistics_show = false;
      return true;
   }
   if (pos & WIDGET_UNLOCK_BIT)
   {
      int cell = pos & WIDGET_POSITION_MASK;
      if ((pos & WIDGET_TARGET_MASK) == WIDGET_TRACKER_TARGET)
      {
         frame->widget_tracker_preview = true;
         frame->widget_tracker_position = (uint8_t)(cell <= 3 ? cell - 1 : cell - 3);
         frame->widget_tracker_score_color = widget_panel_rgb;
         frame->widget_tracker_progress_color = widget_system_rgb;
         return true;
      }
      frame->widget_unlock_preview = (uint8_t)(cell <= 3 ? cell : cell - 2);
      frame->widget_unlock_title_color = widget_panel_rgb;
      frame->widget_unlock_name_color = widget_system_rgb;
      return true;
   }
   if (pos & WIDGET_SHOT_BIT)
   {
      frame->widget_shot_title_color = widget_panel_rgb;
      frame->widget_shot_name_color = widget_system_rgb;
      frame->widget_shot_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_shot_placing = true;
      return true;
   }
   if (pos & WIDGET_LOAD_BIT)
   {
      frame->widget_load_title_color = widget_panel_rgb;
      frame->widget_load_system_color = widget_system_rgb;
      frame->widget_load_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_preview_sample = (uint8_t)WIDGET_SAMPLE(pos);
      frame->widget_load_placing = true;
      return true;
   }
   if (pos & WIDGET_NOTIFICATION_BIT)
   {
      frame->widget_notification_color = widget_panel_rgb;
      frame->widget_notification_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_preview_sample = (uint8_t)WIDGET_SAMPLE(pos);
      frame->widget_notification_placing = true;
      return true;
   }
   if (pos & WIDGET_CORE_MESSAGE_BIT)
   {
      frame->widget_core_message_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
      frame->widget_core_message_color = widget_panel_rgb;
      frame->widget_core_message_placing = true;
      return true;
   }
   frame->widget_volume_color = widget_panel_rgb;
   frame->widget_volume_position = (uint8_t)(pos & WIDGET_POSITION_MASK);
   frame->widget_volume_height = (uint8_t)VOLUME_HEIGHT(pos);
   frame->widget_volume_rounding = (uint8_t)VOLUME_ROUNDING(pos);
   frame->widget_preview_sample = (uint8_t)WIDGET_SAMPLE(pos);
   frame->widget_volume_placing = true;
   return true;
}

/* Reset the draft only. Apply remains the sole configuration write. */
static void widget_placement_reset(int target)
{
   int draft;
   switch (target)
   {
      case WIDGET_TRACKER_TARGET:
         draft = target | widget_achievement_position(DEFAULT_WIDGET_TRACKER_POSITION);
         widget_panel_rgb = widget_system_rgb = DEFAULT_WIDGET_TRACKER_COLOR;
         retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
         break;
      case WIDGET_UNLOCK_BIT:
         draft = target | 1;
         widget_panel_rgb = DEFAULT_WIDGET_UNLOCK_TITLE_COLOR;
         widget_system_rgb = DEFAULT_WIDGET_UNLOCK_NAME_COLOR;
         retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
         break;
      case WIDGET_SHOT_BIT:
         draft = target | DEFAULT_WIDGET_SHOT_POSITION;
         widget_panel_rgb = DEFAULT_WIDGET_SHOT_TITLE_COLOR;
         widget_system_rgb = DEFAULT_WIDGET_SHOT_NAME_COLOR;
         retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
         break;
      case WIDGET_LOAD_BIT:
         draft = target | DEFAULT_WIDGET_LOAD_POSITION;
         widget_panel_rgb = DEFAULT_WIDGET_LOAD_TITLE_COLOR;
         widget_system_rgb = DEFAULT_WIDGET_LOAD_SYSTEM_COLOR;
         retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
         break;
      case WIDGET_NOTIFICATION_BIT:
         draft = target | DEFAULT_WIDGET_NOTIFICATION_POSITION | (1 << 27);
         widget_panel_rgb = DEFAULT_WIDGET_NOTIFICATION_COLOR;
         break;
      case WIDGET_PLAYBACK_TARGET:
         draft = target | DEFAULT_WIDGET_PLAYBACK_POSITION;
         widget_panel_rgb = DEFAULT_WIDGET_PLAYBACK_COLOR;
         break;
      case WIDGET_STATUS_TARGET:
         draft = target | DEFAULT_WIDGET_STATUS_POSITION;
         widget_panel_rgb = DEFAULT_WIDGET_STATUS_COLOR;
         break;
      case WIDGET_STATS_TARGET:
         draft = target | DEFAULT_WIDGET_STATS_POSITION;
         widget_panel_rgb = DEFAULT_WIDGET_STATS_COLOR;
         break;
      case WIDGET_CORE_MESSAGE_BIT:
         draft = target | DEFAULT_WIDGET_CORE_MESSAGE_POSITION;
         widget_panel_rgb = DEFAULT_WIDGET_CORE_MESSAGE_COLOR;
         break;
      default:
         draft = WIDGET_STYLE_DRAFT(DEFAULT_WIDGET_VOLUME_POSITION,
               DEFAULT_WIDGET_VOLUME_HEIGHT, DEFAULT_WIDGET_VOLUME_ROUNDING, 0);
         widget_panel_rgb = (DEFAULT_WIDGET_VOLUME_RED << 16)
                          | (DEFAULT_WIDGET_VOLUME_GREEN << 8)
                          | DEFAULT_WIDGET_VOLUME_BLUE;
         break;
   }
   retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
   widget_history_record(draft);
   retro_atomic_store_release_int(&widget_anchor, draft);
}

static int widget_panel_rows(int draft)
{
   if ((draft & WIDGET_TARGET_MASK) == WIDGET_STATUS_TARGET ||
       (draft & WIDGET_TARGET_MASK) == WIDGET_PLAYBACK_TARGET)
      return 4;
   if ((draft & WIDGET_CORE_MESSAGE_BIT) && !(draft & WIDGET_UNLOCK_BIT))
      return 3;
   if (draft & WIDGET_LOAD_BIT)
      return 5;
   if (draft & (WIDGET_NOTIFICATION_BIT | WIDGET_SHOT_BIT | WIDGET_UNLOCK_BIT))
      return 4;
   return 6;
}

static bool widget_two_colors(int draft)
{
   int target = draft & WIDGET_TARGET_MASK;
   return target == WIDGET_SHOT_BIT || target == WIDGET_LOAD_BIT ||
         (target & WIDGET_UNLOCK_BIT);
}

static bool widget_panel_palette(int draft, int row, int rows)
{
   return widget_two_colors(draft) ? (row == 1 || row == 2) : row == rows - 2;
}

struct widget_style_panel
{
   int x, y, width, row;
};

static struct widget_style_panel widget_style_panel_layout(int w, int h, int bar, int draft)
{
   int pos = draft & WIDGET_POSITION_MASK;
   int rows = widget_panel_rows(draft);
   bool loading = (draft & WIDGET_TARGET_MASK) != WIDGET_PLAYBACK_TARGET && (draft & WIDGET_BANNER_BITS);
   struct widget_style_panel p;
   p.row = MAX(1, MIN(bar, h / (loading ? 15 : 13)));
   if (rows == 6 && (pos == RETRO_VIDEO_SCREEN_ANCHOR_LEFT ||
         pos == RETRO_VIDEO_SCREEN_ANCHOR_RIGHT))
      p.row = MAX(1, h / 18);
   p.width = MIN(w, p.row * 7);
   p.x = (w - p.width) / 2;
   /* Keep the middle left/right samples clear of the controls. */
   p.y = pos == RETRO_VIDEO_SCREEN_ANCHOR_LEFT || pos == RETRO_VIDEO_SCREEN_ANCHOR_RIGHT
         ? bar : (h + bar - rows * p.row) / 2;
   /* Reserve the lower half for up to four notification samples,
    * including when the stack is horizontally centered. */
   if ((draft & WIDGET_TARGET_MASK) == WIDGET_NOTIFICATION_BIT)
      p.y = bar + p.row;
   /* The loading banner spans the viewport. Keep the controls on
    * the opposite edge and below the centered sample. */
   if ((draft & WIDGET_TARGET_MASK) == WIDGET_STATS_TARGET)
      p.y = h - rows * p.row;
   else if (loading)
      p.y = pos == 3 ? bar : h - rows * p.row;
   if (draft & WIDGET_UNLOCK_BIT)
      p.y = pos >= 6 ? bar : h - rows * p.row;
   return p;
}

static void widget_style_panel_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      menu_grid_label_t label, int draft, const char *position)
{
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int rows = widget_panel_rows(draft);
   struct widget_style_panel p = widget_style_panel_layout(w, h, overlay_canvas_bar(h), draft);
   int i;
   for (i = 0; i < rows; i++)
   {
      int y = p.y + i * p.row;
      int mid = y + p.row / 2;
      int size = MAX(1, MIN(p.row / 3, p.width / 18));
      bool palette = widget_panel_palette(draft, i, rows);
      bool stack_preview = i == 1 && (draft & WIDGET_TARGET_MASK) == WIDGET_NOTIFICATION_BIT;
      bool load_preview = i == 3 && (draft & WIDGET_LOAD_BIT);
      bool status_preview = i == 1 && (draft & WIDGET_TARGET_MASK) == WIDGET_STATUS_TARGET;
      bool playback_preview = i == 1 && (draft & WIDGET_TARGET_MASK) == WIDGET_PLAYBACK_TARGET;
      bool preview = playback_preview || status_preview || stack_preview || load_preview || (i == 3 && rows == 6);
      bool numeric = i && !palette && !preview;
      bool active = WIDGET_FOCUS(draft) == i;
      uint32_t ink = active ? 0xff10212b : 0xffffffff;
      const char *text;
      rect(ctx, dims, p.x, y, p.width, p.row, active ? 0xff48d8cc : 0xff354f61);
      if (i == rows - 1)
      {
         label(ctx, dims, w / 2, mid, size, msg_hash_to_str(MSG_RESET), ink);
         continue;
      }
      text = !i ? position
            : preview ? msg_hash_to_str(MSG_WIDGET_PREVIEW)
            : (draft & WIDGET_TARGET_MASK) == WIDGET_TRACKER_TARGET
               ? msg_hash_to_str(i == 1 ? MSG_WIDGET_SCORE_COLOR : MSG_WIDGET_PROGRESS_COLOR)
            : widget_two_colors(draft) ? msg_hash_to_str(i == 1
               ? MSG_WIDGET_TITLE_COLOR : draft & WIDGET_UNLOCK_BIT
               ? MSG_WIDGET_UNLOCK_NAME_COLOR : draft & WIDGET_SHOT_BIT
               ? MSG_WIDGET_FILENAME_COLOR : MSG_WIDGET_SYSTEM_COLOR)
            : palette ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PICKER_PALETTE)
            : msg_hash_to_str(i == 1 ? MSG_OVERLAY_EDIT_HEIGHT : MSG_WIDGET_ROUNDING);
      label(ctx, dims, p.x + p.width / 10, mid, size, numeric ? "-" : "<", ink);
      label(ctx, dims, i ? p.x + p.width * 38 / 100 : w / 2, mid, size, text, ink);
      if (palette)
      {
         int sw = MAX(1, p.width / 7);
         int sh = MAX(1, p.row / 2);
         int sx = p.x + p.width * 69 / 100 - sw / 2;
         int sy = mid - sh / 2;
         rect(ctx, dims, sx-1, sy-1, sw+2, sh+2, ink);
         rect(ctx, dims, sx, sy, sw, sh, 0xff000000u |
               (unsigned)retro_atomic_load_acquire_int(widget_two_colors(draft) && i == 2
                  ? &widget_system_swatch : &widget_panel_swatch));
      }
      else if (playback_preview)
      {
         static const char *const modes[] = { "II", ">>", "<<", "|>" };
         label(ctx, dims, p.x + p.width * 69 / 100, mid, size,
               modes[WIDGET_SAMPLE(draft) & 3], ink);
      }
      else if (status_preview)
      {
         static const char *const fields[] = { "FPS+MEM", "FPS", "MEM" };
         label(ctx, dims, p.x + p.width * 69 / 100, mid, size,
               fields[WIDGET_SAMPLE(draft) % 3], ink);
      }
      else if (stack_preview)
      {
         static const char *const counts[] = { "1", "2", "3", "4" };
         label(ctx, dims, p.x + p.width * 69 / 100, mid, size,
               counts[WIDGET_SAMPLE(draft) & 3], ink);
      }
      else if (load_preview)
      {
         static const char *const levels[] = { NULL, "0%", "25%", "50%", "75%", "100%" };
         const char *level = levels[WIDGET_SAMPLE(draft) % 6];
         label(ctx, dims, p.x + p.width * 69 / 100, mid, size,
               level ? level : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), ink);
      }
      else if (preview)
      {
         const char *sample = gfx_volume_samples[WIDGET_SAMPLE(draft)].label;
         label(ctx, dims, p.x + p.width * 69 / 100, mid, size,
               sample ? sample : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUDIO_MUTE), ink);
      }
      else if (i)
      {
         int n = i == 1 ? VOLUME_HEIGHT(draft) : VOLUME_ROUNDING(draft);
         char value[5];
         char *start = value + 3;
         value[4] = '\0';
         value[3] = '%';
         do
         {
            *--start = (char)('0' + n % 10);
            n /= 10;
         } while (n);
         label(ctx, dims, p.x + p.width * 69 / 100, mid, size, start, ink);
      }
      label(ctx, dims, p.x + p.width * 9 / 10, mid, size, numeric ? "+" : ">", ink);
   }
}

static bool widget_placement_draw(void *ctx, unsigned dims,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t blend)
{
   int draft = retro_atomic_load_acquire_int(&widget_anchor);
   int pos = draft & WIDGET_POSITION_MASK;
   enum msg_hash_enums name = !(draft & WIDGET_CORE_MESSAGE_BIT) && (draft & WIDGET_BANNER_BITS)
         ? (pos == 1 ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP
            : pos == 3 ? MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_BOTTOM
            : MSG_WIDGET_CENTER)
         : (enum msg_hash_enums)(MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_CORNER_TOP_LEFT + pos - 1);
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h);
   int actions, toolbar_y = 0;
   int title_height = (draft & MEDIA_PLACEMENT_BIT) ? media_label_height(bar/3, blend) : bar/3;
   if ((!pos && !(draft & MEDIA_PLACEMENT_BIT)) || !w || h <= bar)
      return false;
#ifdef HAVE_HOME_PLACEMENT
   if (draft == WIDGET_GRID_TARGET || draft == WIDGET_IMAGE_TARGET)
      bar = MAX(12, h / 16);
   else if (draft != WIDGET_HOME_TARGET)
#endif
   if (!(draft & MEDIA_PLACEMENT_BIT) || !(draft & MEDIA_LIVE_BIT))
      rect(ctx, dims, 0, bar, w, h-bar, 0xff10212b);
#ifdef HAVE_HOME_PLACEMENT
   if (draft == WIDGET_IMAGE_TARGET)
      toolbar_y = h / 10;
#endif
   rect(ctx, dims, 0, toolbar_y, w, bar, 0xff354f61);
   label(ctx, dims, w/8, toolbar_y + bar/2, title_height,
         msg_hash_to_str(MSG_OVERLAY_EDIT_TRACE_CANCEL), 0xffffffff);
#ifdef HAVE_HOME_PLACEMENT
   if (draft == WIDGET_GRID_TARGET)
   {
      grid_placement_draw(ctx, dims, rect, label);
      name = MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT;
   }
   else if (draft == WIDGET_IMAGE_TARGET)
   {
      image_placement_draw(ctx, dims, rect, label);
      name = MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT;
   }
   else if (draft == WIDGET_HOME_TARGET)
   {
      home_placement_draw(ctx, dims, rect, label);
      name = MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT;
   }
   else
#endif
   if (draft & MEDIA_PLACEMENT_BIT)
   {
      int edit = retro_atomic_load_acquire_int(&media_edit_view);
      media_placement_draw(ctx, dims, rect, label, draft, blend);
      name = (edit & MEDIA_EDIT_SLIDER) ? MSG_OVERLAY_EDIT_SHAPE :
            (edit & MEDIA_EDIT_CLEAR) ? MSG_MEDIA_LAYOUT_SHOW :
            (edit & MEDIA_EDIT_ACTIVE) ? MSG_MEDIA_LAYOUT_DRAG : MSG_EDIT_MEDIA_CONTROLS;
   }
   else
   {
      widget_style_panel_draw(ctx, dims, rect, label, draft, msg_hash_to_str(name));
      name = (draft & WIDGET_TARGET_MASK) == WIDGET_TRACKER_TARGET ? MSG_EDIT_TRACKER_WIDGET
        : (draft & WIDGET_TARGET_MASK) == WIDGET_PLAYBACK_TARGET ? MSG_EDIT_PLAYBACK_WIDGET
        : (draft & WIDGET_TARGET_MASK) == WIDGET_STATUS_TARGET ? MSG_EDIT_STATUS_WIDGET
        : (draft & WIDGET_TARGET_MASK) == WIDGET_STATS_TARGET ? MSG_EDIT_STATS_WIDGET
        : draft & WIDGET_UNLOCK_BIT ? MSG_EDIT_UNLOCK_WIDGET
        : draft & WIDGET_SHOT_BIT ? MSG_EDIT_SCREENSHOT_WIDGET
        : draft & WIDGET_LOAD_BIT ? MSG_EDIT_LOAD_WIDGET
        : draft & WIDGET_NOTIFICATION_BIT ? MSG_EDIT_NOTIFICATION_STACK
        : draft & WIDGET_CORE_MESSAGE_BIT ? MSG_EDIT_CORE_MESSAGE : MSG_EDIT_VOLUME_WIDGET;
   }
   actions = (draft & MEDIA_PLACEMENT_BIT) ? retro_atomic_load_acquire_int(&media_history_actions)
         : retro_atomic_load_acquire_int(&widget_history_actions);
   if (!actions)
      label(ctx, dims, w/2, toolbar_y + bar/2, MIN(title_height, MAX(1, w/24)), msg_hash_to_str(name), 0xff48d8cc);
   else
   {
      int size = MIN(bar/3, MAX(1, w/32));
      int left = 3*w/8;
      if (draft & MEDIA_PLACEMENT_BIT)
      {
         left = 11*w/32;
         size = media_label_height(size, blend);
         label(ctx, dims, w/2, toolbar_y + bar/2, size, name == MSG_MEDIA_LAYOUT_SHOW ? "+" : "-", 0xff48d8cc);
      }
      label(ctx, dims, left, toolbar_y + bar/2, size, msg_hash_to_str(MSG_OVERLAY_EDIT_UNDO),
            actions & 1 ? 0xffffffff : 0xff92a5af);
      label(ctx, dims, w-left, toolbar_y + bar/2, size, msg_hash_to_str(MSG_OVERLAY_EDIT_REDO),
            actions & 2 ? 0xffffffff : 0xff92a5af);
   }
   label(ctx, dims, 7*w/8, toolbar_y + bar/2, title_height,
         msg_hash_to_str(MSG_WIDGET_APPLY), 0xffffffff);
   /* Let menu_grid_draw composite the palette over the completed canvas. */
   return !widget_palette_open();
}

static void widget_placement_input(struct menu_state *menu_st,
      enum menu_action action, unsigned dims, int64_t now)
{
   menu_input_pointer_hw_state_t *hw = &menu_st->input_pointer_hw_state;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int bar = overlay_canvas_bar(h);
   int draft = retro_atomic_load_acquire_int(&widget_anchor);
   int target = draft & WIDGET_TARGET_MASK;
   int rows = widget_panel_rows(draft);
   int focus = WIDGET_FOCUS(draft);
   int height = VOLUME_HEIGHT(draft);
   int rounding = VOLUME_ROUNDING(draft);
   int sample = WIDGET_SAMPLE(draft);
   int pos = draft & WIDGET_POSITION_MASK;
   int cell = (target & WIDGET_BANNER_BITS) ? (pos - 1) * 3 : (pos <= 4 ? pos - 1 : pos);
   int x = cell % 3, y = cell / 3;
   bool down = menu_st->input_state.pointer.type != MENU_POINTER_DISABLED
         && (hw->flags & MENU_INP_PTR_FLG_PRESS_SELECT);
#ifdef HAVE_HOME_PLACEMENT
   if (draft == WIDGET_GRID_TARGET)
   {
      grid_placement_input(action, w, h, down, hw->pos, now,
            menu_st->input_state.pointer.type == MENU_POINTER_MOUSE &&
            (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL));
      return;
   }
   if (draft == WIDGET_IMAGE_TARGET)
   {
      image_placement_input(action, w, h, down, hw->pos);
      return;
   }
   if (draft == WIDGET_HOME_TARGET)
   {
      home_placement_input(action, w, h, down, hw->pos, now,
            menu_st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN,
            menu_st->input_state.pointer.type == MENU_POINTER_MOUSE
            && (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL));
      return;
   }
#endif
   if (draft & MEDIA_PLACEMENT_BIT)
   {
      unsigned pos = hw->pos;
#ifdef HAVE_PIX16
      /* Pix16 composites live controls in the video viewport, but its
       * pointer samples arrive in software framebuffer coordinates. */
      if ((draft & MEDIA_LIVE_BIT) && menu_st->driver_ctx == &menu_ctx_pix16 && w && h)
      {
         unsigned ui = video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
         int width = VIDEO_SCALE_W(ui), height = VIDEO_SCALE_H(ui);
         if (width && height)
         {
            pos = VIDEO_POS_PACK(VIDEO_POS_X(pos) * width / w, VIDEO_POS_Y(pos) * height / h);
            w = width;
            h = height;
         }
      }
#endif
      media_placement_input(action, w, h, down, pos, draft, now,
            menu_st->input_state.pointer.type == MENU_POINTER_MOUSE,
            menu_st->input_state.pointer.type == MENU_POINTER_MOUSE &&
            (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL) != 0,
            (menu_st->legend_keys & (1u << RETRO_DEVICE_ID_JOYPAD_Y)) != 0);
      return;
   }
   if (widget_palette_open())
   {
      bool system_color = color_grid.draft == &widget_system_rgb;
      /* Ignore the release of the touch that opened the palette. */
      if (widget_latched && down)
         return;
      widget_latched = false;
      grid_input(menu_st, action, dims);
      if (!color_grid.draft)
      {
         widget_history_record(draft);
         if (system_color)
            retro_atomic_store_release_int(&widget_system_swatch, widget_system_rgb);
         else
            retro_atomic_store_release_int(&widget_panel_swatch, widget_panel_display_rgb());
      }
      return;
   }
   if (!down)
   {
      if (widget_dragging)
         widget_history_record(draft);
      widget_latched = false;
      widget_dragging = false;
   }
   if (!down && (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN))
   {
      widget_history_step(draft, action == MENU_ACTION_SCROLL_DOWN);
      return;
   }
   if (action == MENU_ACTION_START ||
       (focus == rows - 1 && action == MENU_ACTION_OK && !down))
   {
      widget_placement_reset(target);
      return;
   }
   if (down && !widget_latched && w && h > bar)
   {
      int px = VIDEO_POS_X(hw->pos), py = VIDEO_POS_Y(hw->pos);
      if (!widget_dragging)
      {
         struct widget_style_panel p = widget_style_panel_layout(w, h, bar, draft);
         if (px >= p.x && px < p.x + p.width && py >= p.y && py < p.y + rows * p.row)
         {
            focus = (py - p.y) / p.row;
            widget_latched = true;
            if (focus == rows - 1)
            {
               widget_placement_reset(target);
               return;
            }
            action = widget_panel_palette(draft, focus, rows)
                  ? MENU_ACTION_RIGHT
                  : px < p.x + p.width / 4 ? MENU_ACTION_LEFT
                  : px >= p.x + 3 * p.width / 4 ? MENU_ACTION_RIGHT : MENU_ACTION_NOOP;
         }
      }
      if (py < bar && !widget_dragging)
      {
         if (px < w/4)
            action = MENU_ACTION_CANCEL;
         else if (px >= 3*w/4)
            action = MENU_ACTION_OK;
         else
         {
            widget_latched = true;
            widget_history_step(draft, px >= w/2);
            return;
         }
      }
      else if (!widget_latched)
      {
         widget_dragging = true;
         x = MIN(2, MAX(0, px * 3 / w));
         y = MIN(2, MAX(0, (py-bar) * 3 / (h-bar)));
      }
   }
   if (action != MENU_ACTION_OK && action != MENU_ACTION_CANCEL)
   {
      if (widget_dragging)
      {
         cell = y * 3 + x;
         /* Compact rows always grow upward from the bottom edge. */
         if (target == WIDGET_PLAYBACK_TARGET)
            pos = (VIDEO_POS_Y(hw->pos) < (h + bar) / 2 ? 1 : 6)
                  + (VIDEO_POS_X(hw->pos) < w / 2 ? 0 : 2);
         else if (target == WIDGET_STATS_TARGET)
            pos = x + 1;
         else if (target & WIDGET_BANNER_BITS)
            pos = y + 1;
         else if (target & WIDGET_UNLOCK_BIT)
            pos = x + (VIDEO_POS_Y(hw->pos) < (h + bar) / 2 ? 1 : 6);
         else if (target == WIDGET_NOTIFICATION_BIT)
            pos = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT + x;
         else if (cell != 4)
            pos = cell < 4 ? cell + 1 : cell;
         focus = 0;
      }
      else if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
         focus = (focus + (action == MENU_ACTION_UP ? rows - 1 : 1)) % rows;
      else if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         int step = action == MENU_ACTION_LEFT ? -1 : 1;
         if (focus == rows - 1)
            return;
         if (!focus && target == WIDGET_PLAYBACK_TARGET)
         {
            static const int corners[] = { 1, 3, 6, 8 };
            int corner = (pos >= 6 ? 2 : 0) + (pos == 3 || pos == 8);
            pos = corners[(corner + step + 4) % 4];
         }
         else if (!focus && (target & WIDGET_BANNER_BITS))
            pos = (pos + step + 2) % 3 + 1;
         else if (!focus && (target & WIDGET_UNLOCK_BIT))
            pos = widget_achievement_position(((pos <= 3 ? pos - 1 : pos - 3) + step + 6) % 6);
         else if (!focus && target == WIDGET_NOTIFICATION_BIT)
            pos = RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT + (x + step + 3) % 3;
         else if (!focus)
            pos = (pos + step + 7) % 8 + 1;
         else if (target == WIDGET_LOAD_BIT && focus == 3)
            sample = (sample + step + 6) % 6;
         else if (widget_two_colors(target))
            menu_grid_open(focus == 1 ? &widget_panel_rgb : &widget_system_rgb);
         else if (focus == rows - 2)
            menu_grid_open(&widget_panel_rgb);
         else if (target == WIDGET_STATUS_TARGET)
            sample = (sample + step + 3) % 3;
         else if (target == WIDGET_NOTIFICATION_BIT || target == WIDGET_PLAYBACK_TARGET)
            sample = (sample + step + 4) % 4;
         else if (focus == 3)
            sample = (sample + step + 8) % 8;
         else if (focus == 1)
            height = MAX(50, MIN(150, height + 10 * step));
         else
            rounding = MAX(0, MIN(100, rounding + 10 * step));
      }
      {
         int next = target | WIDGET_STYLE_DRAFT(pos, height, rounding, focus) | (sample << 27);
         if (draft != next)
         {
            if (!widget_dragging)
               widget_history_record(next);
            retro_atomic_store_release_int(&widget_anchor, next);
         }
      }
      return;
   }
   if (action == MENU_ACTION_OK)
   {
      settings_t *s = config_get_ptr();
      unsigned *setting = target == WIDGET_TRACKER_TARGET
            ? &s->uints.widget_tracker_position
            : target == WIDGET_UNLOCK_BIT
            ? &s->uints.cheevos_appearance_anchor
            : target == WIDGET_SHOT_BIT
            ? &s->uints.widget_shot_position
            : target == WIDGET_LOAD_BIT
            ? &s->uints.widget_load_position
            : target == WIDGET_NOTIFICATION_BIT
            ? &s->uints.widget_notification_position
            : target == WIDGET_PLAYBACK_TARGET
            ? &s->uints.widget_playback_position
            : target == WIDGET_STATUS_TARGET
            ? &s->uints.widget_status_position
            : target == WIDGET_STATS_TARGET
            ? &s->uints.widget_stats_position
            : target == WIDGET_CORE_MESSAGE_BIT
            ? &s->uints.widget_core_message_position
            : &s->uints.widget_volume_position;
      unsigned *color = target == WIDGET_TRACKER_TARGET
            ? &s->uints.widget_tracker_score_color
            : target == WIDGET_UNLOCK_BIT
            ? &s->uints.widget_unlock_title_color
            : target == WIDGET_SHOT_BIT
            ? &s->uints.widget_shot_title_color
            : target == WIDGET_LOAD_BIT
            ? &s->uints.widget_load_title_color
            : target == WIDGET_NOTIFICATION_BIT
            ? &s->uints.widget_notification_color
            : target == WIDGET_PLAYBACK_TARGET
            ? &s->uints.widget_playback_color
            : target == WIDGET_STATUS_TARGET
            ? &s->uints.widget_status_color
            : target == WIDGET_STATS_TARGET
            ? &s->uints.widget_stats_color
            : target == WIDGET_CORE_MESSAGE_BIT
            ? &s->uints.widget_core_message_color : NULL;
      if (target & WIDGET_UNLOCK_BIT)
      {
         unsigned *secondary = target == WIDGET_TRACKER_TARGET
               ? &s->uints.widget_tracker_progress_color : &s->uints.widget_unlock_name_color;
         pos -= pos <= 3 ? 1 : 3;
         if (*secondary != widget_system_rgb)
         {
            *secondary = widget_system_rgb;
            s->flags |= SETTINGS_FLG_MODIFIED;
         }
         if (*setting != (unsigned)pos)
            menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      }
      if (target == WIDGET_SHOT_BIT && s->uints.widget_shot_name_color != widget_system_rgb)
      {
         s->uints.widget_shot_name_color = widget_system_rgb;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (target == WIDGET_LOAD_BIT && s->uints.widget_load_system_color != widget_system_rgb)
      {
         s->uints.widget_load_system_color = widget_system_rgb;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (color && *color != widget_panel_rgb)
      {
         *color = widget_panel_rgb;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (!target && (s->uints.widget_volume_red != (widget_panel_rgb >> 16) ||
                      s->uints.widget_volume_green != ((widget_panel_rgb >> 8) & 255) ||
                      s->uints.widget_volume_blue != (widget_panel_rgb & 255)))
      {
         s->uints.widget_volume_red = widget_panel_rgb >> 16;
         s->uints.widget_volume_green = (widget_panel_rgb >> 8) & 255;
         s->uints.widget_volume_blue = widget_panel_rgb & 255;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (!target && (s->uints.widget_volume_height != (unsigned)height ||
                      s->uints.widget_volume_rounding != (unsigned)rounding))
      {
         s->uints.widget_volume_height = height;
         s->uints.widget_volume_rounding = rounding;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
      if (*setting != (unsigned)pos)
      {
         *setting = pos;
         s->flags |= SETTINGS_FLG_MODIFIED;
      }
#ifdef HAVE_CHEEVOS
      if (target == WIDGET_UNLOCK_BIT)
         gfx_widgets_update_cheevos_appearance();
#endif
   }
   retro_atomic_store_release_int(&widget_anchor, 0);
   widget_dragging = false;
   color_grid.closing = true;
   settings_redraw = true;
}
