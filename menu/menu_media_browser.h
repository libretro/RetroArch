#ifndef MENU_MEDIA_BROWSER_H
#define MENU_MEDIA_BROWSER_H
#include <retro_atomic.h>
#include "menu_driver.h"
#include "../gfx/gfx_thumbnail.h"
RETRO_BEGIN_DECLS

/* Generated icons only. The driver owns the scratch pixels. */
void menu_icon_configure(void);
void menu_icon_layout(unsigned pixels);
unsigned menu_icon_limit(size_t count);
void menu_icon_reduce(struct texture_image *image, unsigned limit);
struct gfx_surface;
struct menu_media_controls;
#ifdef HAVE_RQR
#define MENU_QR_ICON_COUNT (MENU_SETTING_QR_UNDO - MENU_SETTING_QR_SHARE + 1)
void menu_qr_icons_load(struct gfx_surface **icons);
#else
#define MENU_QR_ICON_COUNT 0
#endif

/* A NULL batch uses the single-image path. Each canvas is writable until
 * submit, and all handles are ready when the batch ends. */
typedef struct menu_icon_batch menu_icon_batch_t;
/* Only plain menu sprites may use single-channel mask textures. */
menu_icon_batch_t *menu_icon_batch_begin(unsigned canvas_pixels, bool parallel,
      bool sprite_masks);
uint32_t *menu_icon_batch_pixels(menu_icon_batch_t *batch, uint32_t *fallback);
/* Dedicated non-NULL serial batch of equal-size, linear-filtered masks. */
void menu_icon_batch_coverage(menu_icon_batch_t *batch, struct gfx_surface *surface,
      const uint8_t *mask, unsigned size, bool rgba);
void menu_icon_batch_submit(menu_icon_batch_t *batch, struct gfx_surface *surface,
      struct texture_image *image, unsigned limit);
/* Renderers write only the supplied canvas and dimensions. A false
 * return leaves the caller responsible for rendering synchronously. */
typedef void (*menu_icon_render_t)(struct texture_image *, unsigned, unsigned);
bool menu_icon_batch_mask(menu_icon_batch_t *batch, struct gfx_surface *surface,
      menu_icon_render_t render, unsigned shape, unsigned limit, bool rgba);
/* Before reserving a new canvas, post a full batch and rotate to an
 * identical spare. End both batches before using their surfaces. */
void menu_icon_batch_advance(menu_icon_batch_t **current, menu_icon_batch_t **spare);
/* Finish pending uploads but retain the canvases for the next group. */
void menu_icon_batch_flush(menu_icon_batch_t *batch);
void menu_icon_batch_end(menu_icon_batch_t *batch);
bool menu_icon_submit(struct gfx_surface *surface,
      struct texture_image *image, size_t count);

void menu_tiles_media_icon(const char *path, struct texture_image *image);

enum menu_quick_glyph
{
   QUICK_ICON_LIST,
   QUICK_ICON_PLAY,
   QUICK_ICON_STOP,
   QUICK_ICON_SAVE,
   QUICK_ICON_LOAD,
   QUICK_ICON_RESET,
   QUICK_ICON_OPTIONS,
   QUICK_ICON_HEART,
   QUICK_ICON_CUP,
   QUICK_ICON_DISC,
   QUICK_ICON_PAD,
   QUICK_ICON_CAMERA,
   QUICK_ICON_SHADER,
   QUICK_ICON_CHEAT,
   QUICK_ICON_CLOCK,
   QUICK_ICON_RECORD,
   QUICK_ICON_SIGNAL,
   QUICK_ICON_DISPLAY,
   QUICK_ICON_ADD,
   QUICK_ICON_EDIT,
   QUICK_ICON_INFO,
   QUICK_ICON_REWIND,
   QUICK_ICON_SORT,
   QUICK_ICON_CHECK,
   QUICK_ICON_FOLDER,
   QUICK_ICON_SCALE,
   QUICK_ICON_PREPEND,
   QUICK_ICON_MOVE,
   QUICK_ICON_NEXT,
   QUICK_ICON_COMPARE,
   QUICK_ICON_NATIVE,
   QUICK_ICON_DLSS,
   QUICK_ICON_FSR,
   QUICK_ICON_XESS,
   QUICK_ICON_METALFX,
   QUICK_ICON_HDR,
   QUICK_ICON_COUNT
};

typedef struct menu_tiles_theme
{
   /* Surfaces and accents use RGB, text uses packed RGBA. */
   unsigned background, header, selection, hover, accent, scrollbar;
   unsigned button, button_hover, button_icon;
   unsigned header_text, counter, text, selected_text, hint, selected_hint;
   void *userdata;
   void (*draw_highlight)(void *userdata, video_frame_info_t *info,
         int x, int y, unsigned width, unsigned height, unsigned radius, unsigned rgb);
   uintptr_t (*icon_texture)(void *userdata, unsigned type);
   uintptr_t search_icon;
   uintptr_t clear_icon;
   uintptr_t icon_backplate;
   uintptr_t play_icon;
   uintptr_t play_backplate;
   uintptr_t back_icon;
   uintptr_t sort_icon[2]; /* Ascending, descending */
   uintptr_t view_icon[2]; /* Tiles, list */
   uintptr_t check_icon;
   uintptr_t chevron_icon;
   uintptr_t zipper_icon;
   uintptr_t landscape_icon;
   void (*draw_switch)(void *userdata, video_frame_info_t *info,
         int x, int y, unsigned size, bool on, float *progress);
   void (*draw_scrollbar)(void *userdata, video_frame_info_t *info,
         int right, int y, unsigned width, unsigned height, bool dragging, bool moving);
   struct gfx_surface *quick[QUICK_ICON_COUNT];
   struct gfx_surface *quick_atlas[3];
   uint8_t quick_cell[QUICK_ICON_COUNT]; /* One-based, zero for individual icons. */
} menu_tiles_theme_t;

void menu_quick_icons_init(menu_tiles_theme_t *theme);
void menu_quick_icons_defer(menu_tiles_theme_t *theme, struct menu_media_controls *media, bool display);
void menu_quick_icons_free(menu_tiles_theme_t *theme);

int menu_browser_scrollbar_height(int track, int width, float fraction);
int menu_browser_scrollbar_offset(int64_t position, int64_t range, int travel);

extern const menu_tiles_theme_t menu_tiles_default_theme;

#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_PIX16)
enum menu_tile_icon
{
   MENU_TILE_PARENT, MENU_TILE_SEARCH,
   MENU_TILE_ASCENDING, MENU_TILE_DESCENDING,
   MENU_TILE_GRID, MENU_TILE_LIST, MENU_TILE_PLAY, MENU_TILE_CHECK,
   MENU_TILE_ARCHIVE, MENU_TILE_ZIPPER,
   MENU_TILE_IMAGE, MENU_TILE_LANDSCAPE,
   MENU_TILE_MUSIC,
   MENU_TILE_BACK, MENU_TILE_CLEAR, MENU_TILE_FOLDER, MENU_TILE_FILE, MENU_TILE_MOVIE,
   MENU_TILE_CHEVRON, MENU_TILE_PLAY_DISC,
   MENU_TILE_ICON_COUNT
};

typedef struct menu_tile_icon_set
{
   menu_tiles_theme_t theme;
   struct gfx_surface *surfaces[MENU_TILE_ICON_COUNT];
   retro_atomic_int_t ready;
} menu_tile_icon_set_t;

void menu_tile_icons_init(menu_tile_icon_set_t *icons, bool pixel_grid);
void menu_tile_icons_defer(menu_tile_icon_set_t *icons, struct menu_media_controls *media);
const menu_tiles_theme_t *menu_tile_icons_theme(menu_tile_icon_set_t *icons);
void menu_tile_icons_free(menu_tile_icon_set_t *icons);
#endif

bool menu_browser_archive_label(const char *label);
size_t menu_tile_fit(const font_data_t *font, const char *text,
      size_t n, int space, float scale);
void menu_tiles_list_header(int x, int y, int width, int height,
      int bar_width, int bar_margin);
bool menu_tiles_draw_path(const font_data_t *font, video_frame_info_t *info,
      int baseline, float scale, unsigned color, int search_hover_x);
bool menu_tiles_update(struct menu_media_controls *media, unsigned dims, bool fullscreen, bool blocked,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary);
/* Call once per frame, even when inactive, to reset transient state.
 * Only prepare driver textures and draw when this returns true. */
bool menu_tiles_begin_frame(void);
bool menu_tiles_draw_frame(video_frame_info_t *info, const font_data_t *font,
      uintptr_t cursor, float cursor_size, const menu_tiles_theme_t *theme);
void menu_tiles_button(video_frame_info_t *info);
void menu_tiles_draw_transition(video_frame_info_t *info, unsigned background);
bool menu_tiles_action(enum menu_action action);
bool menu_quick_active(void);
bool menu_quick_backdrop(void);
bool menu_quick_dialog_drawn(void);
bool menu_quick_playlist_running(const menu_handle_t *menu);
size_t menu_quick_stack_root(const menu_rows_t *stack, const menu_handle_t *menu);
bool menu_quick_shader_preview_changed(char **last, const char *extension);
void menu_quick_shader_preview_set_active(bool active);
bool menu_quick_shader_preview_matches(const char *path);
bool menu_quick_shader_preview_take(char **path);
int menu_quick_shader_split(unsigned dims, bool available);
#define QUICK_SHADER_FAVORITES "quick-shaders://favorites"
#define QUICK_SHADER_RECENT    "quick-shaders://recent"
bool menu_quick_shader_collection(const char *path);
void menu_quick_shader_collect(menu_rows_t *list, const char *path, const char *extensions);
void menu_quick_preset_order(menu_rows_t *list, const char *directory);
bool menu_quick_edit_action(enum menu_action *input);
void menu_quick_hide(void);
bool menu_tiles_sort_action(enum menu_action action);
bool menu_tiles_activation_visible(size_t index, bool list_visible);
bool menu_tiles_take_preview(gfx_thumbnail_t *dest, const char *path);
bool menu_tiles_grid_active(void);
bool menu_tiles_touch_active(void);
bool menu_tiles_hold_select(bool down);
bool menu_tiles_select_ready(void);
bool menu_tiles_in_browser(void);
bool menu_tiles_scroll(int rows);
/* Main-thread displacement from the top of the grid in UI pixels. */
int64_t menu_tiles_scroll_position(void);
void menu_tiles_pinch(uint32_t first, uint32_t second, unsigned dims);
bool menu_tiles_right_click(unsigned pos, unsigned dims);
bool menu_tiles_pointer(int x, int y, unsigned dims, bool down,
      enum menu_input_pointer_gesture gesture, int *result);
void menu_tiles_reset(void);

#ifdef HAVE_RGUI
enum menu_quick_color
{
   QUICK_BACKGROUND, QUICK_TILE, QUICK_SELECTED, QUICK_TEXT, QUICK_ACCENT, QUICK_HINT
};
typedef struct menu_quick_canvas
{
   void *data;
   int cell_width;
   void (*rect)(void *, int, int, int, int, unsigned);
   void (*text)(void *, int, int, int, const char *, unsigned);
   bool (*preview)(void *, int, int, int, int, int);
} menu_quick_canvas_t;
bool menu_quick_software_update(unsigned dims, bool blocked);
void menu_quick_software_draw(const menu_quick_canvas_t *canvas);
#endif
bool menu_media_music_supported(const char *path);
bool menu_media_open_dvd_file(gfx_thumbnail_t *primary,
      gfx_thumbnail_t *secondary, const char *path);
typedef struct menu_media_queue menu_media_queue_t;
menu_media_queue_t *menu_media_queue_new(struct menu_state *menu_st);
struct menu_row;
bool menu_media_picture_supported(const struct menu_row *item);
menu_media_queue_t *menu_picture_queue_new(struct menu_state *menu_st);
#ifdef HAVE_AUDIOMIXER
struct gfx_music_player;
void menu_media_queue_prepare(menu_media_queue_t *queue, struct gfx_music_player *player);
#endif
void menu_media_queue_free(menu_media_queue_t *queue);
void menu_media_queue_position(const menu_media_queue_t *queue, unsigned *position, unsigned *count);
unsigned menu_media_queue_directions(const menu_media_queue_t *queue);
/* Play a one-based queue entry without moving the browser selection. */
bool menu_media_queue_play_at(menu_media_queue_t *queue, unsigned position,
      gfx_thumbnail_t *player, char *title, size_t title_len);
/* Step a player that outlives the browser selection. */
bool menu_media_queue_play_adjacent(menu_media_queue_t *queue, int direction,
      gfx_thumbnail_t *player, char *title, size_t title_len);
/* One-based like menu_media_queue_position. Names live with the queue. */
const char *menu_media_queue_name(const menu_media_queue_t *queue, unsigned position);
bool menu_media_queue_select(menu_media_queue_t *queue,
      struct menu_state *menu_st, unsigned position);
bool menu_media_queue_step(menu_media_queue_t *queue,
      struct menu_state *menu_st, int direction);

void menu_media_viewer_begin(struct menu_media_controls *media,
      struct menu_state *menu_st);
/* Consume vertical navigation among pictures and, for movie sessions, movies. */
bool menu_media_step_viewer(struct menu_media_controls *media,
      struct menu_state *menu_st, enum menu_action action, bool wrap);

bool menu_media_selected_is_image(const struct menu_state *menu_st);

/* Whether the selected row may open in the viewer. Directories and
 * FILE_TYPE_IMAGE rows may not: an image row is a pick, such as the menu
 * background browser's, and keeps its own OK action. */
bool menu_media_selected_is_viewable(struct menu_state *menu_st);

/* The file of the selected Images/Music history row, or NULL */
const char *menu_media_selected_history_image(struct menu_state *menu_st);

/* Whether the selected row is a viewer history entry, its file present,
 * that OK opens in the viewer rather than through its Run action. */
bool menu_media_selected_in_history(struct menu_state *menu_st);

/* Main-thread image/movie activation, independent of playlist thumbnail settings.
 * Retains a matching preview and removes a duplicate/obsolete second one.
 * @title (@title_len bytes) is the viewer's title: it is rewritten for the
 * file opened, so the title follows every step to another file - the OK
 * that opens the viewer, Up/Down/Left/Right, and continuous playback. */
bool menu_media_open_selected_file(struct menu_state *menu_st,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary,
      char *title, size_t title_len);
RETRO_END_DECLS
#endif
