/* Home is a projection of visible menu entries and tabs. Only the main
 * thread resolves playlists and dispatches actions. */
#define OZONE_HOME_RECENT 12
#define OZONE_HOME_SCENE_FRAMES 3
/* Allow partial rows at both edges during a swipe. */
#define OZONE_HOME_PAGE 80
#define OZONE_HOME_SHORTCUTS MENU_HOME_SHORTCUTS
#define OZONE_HOME_DOCK (OZONE_HOME_SHORTCUTS + 1)
enum ozone_home_id
{
   OZ_HOME_RECENT, OZ_HOME_RESUME, OZ_HOME_LOAD, OZ_HOME_CORE,
   OZ_HOME_IMPORT, OZ_HOME_LIBRARY, OZ_HOME_FAVORITES, OZ_HOME_HISTORY,
   OZ_HOME_NETPLAY, OZ_HOME_UPDATE, OZ_HOME_SETTINGS, OZ_HOME_QUIT,
   OZ_HOME_MENU, OZ_HOME_CIRCLE, OZ_HOME_BACK, OZ_HOME_GRID, OZ_HOME_COLLECTION,
   OZ_HOME_CARD, OZ_HOME_FILTER, OZ_HOME_SORT, OZ_HOME_EDIT, OZ_HOME_ROUNDED, OZ_HOME_OVERLAYS,
   OZ_HOME_VIDEO_VIEWS, OZ_VIEW_FULL, OZ_VIEW_MENU, OZ_VIEW_QUEUE,
   OZ_VIEW_GAME,
   OZ_VIEW_SWAP,
   OZ_VIEW_PREVIOUS, OZ_VIEW_NEXT,
   OZ_VIEW_STEREO, OZ_VIEW_MIXER, OZ_VIEW_PAUSE, OZ_VIEW_CHECK, OZ_VIEW_IMAGE, OZ_HOME_COUNT
};

typedef struct ozone_home_item
{
   enum ozone_home_id id;
   unsigned index, seed, shape;
   char label[NAME_MAX_LENGTH];
} ozone_home_item_t;

enum ozone_grid_control
{
   OZ_GRID_TILES = 0, OZ_GRID_GAMES = OZONE_HOME_PAGE + 1, OZ_GRID_LISTS,
   OZ_GRID_FILTER, OZ_GRID_SORT, OZ_GRID_ZOOM, OZ_GRID_SOURCES, OZ_GRID_BACK, OZ_GRID_EDIT, OZ_GRID_DISMISS, OZ_GRID_CHOICE
};

typedef struct ozone_grid_choice
{
   unsigned kind;
   const char *name;
} ozone_grid_choice_t;

typedef struct ozone_grid_row
{
   unsigned index;
   union
   {
      const char *name;
      uint64_t value;
   } key;
} ozone_grid_row_t;

typedef struct ozone_grid
{
   /* Source indexes, or sort rows while reading runtime logs. */
   void *order;
   ozone_grid_choice_t *choices;
   unsigned saved[2];
   bool *sources;
   unsigned source_count, selected, cursor, first_source, visible_sources;
   int source_y, source_h, source_w, source_offset;
   float source_pos, source_target, source_start, source_speed;
   retro_time_t source_time;
   bool source_drag, source_thumb;
   unsigned matches, next, choice_count, choice, filter, sort, focus, popup;
   float zoom, grid_left;
   retro_time_t zoom_time;
   unsigned zoom_shape, zoom_track;
   int zoom_x, zoom_y, zoom_w, zoom_pad, zoom_margin;
   int tab_x, tab_y, tab_w, bottom, menu_x, menu_y, menu_w, line;
   int scroll_rows, drag_pixels, offset;
   float position, destination, velocity;
   retro_time_t scroll_time, sample_time;
   char query[256];
   bool lists, dirty, reading, tracking, scrolling, pending_favorites;
} ozone_grid_t;

typedef struct ozone_settings_panes
{
   char labels[32][128];
   unsigned count, category, visible;
   int width, label_width, top, row;
   float scroll;
   int last_y;
   bool focus, pressed, dragged, coasting, reveal;
   bool controls_pressed, suppress_release;
} ozone_settings_panes_t;

typedef struct ozone_home_context
{
   retro_time_t opened;
   unsigned items[OZONE_HOME_SHORTCUTS + 3], count, selection, pointer;
   unsigned shortcuts;
   int arrows, pressed_arrow;
   bool editing;
   char playlist[NAME_MAX_LENGTH];
   int x, top, row, press;
} ozone_home_context_t;

typedef struct ozone_home_shortcut
{
   enum ozone_home_id id;
   int index;
   char key;
   bool visible, default_visible;
} ozone_home_shortcut_t;

typedef struct ozone_home
{
   ozone_home_shortcut_t shortcuts_order[OZONE_HOME_SHORTCUTS];
   ozone_home_item_t tiles[OZONE_HOME_PAGE];
   ozone_home_item_t dock[OZONE_HOME_DOCK];
   gfx_surface_t *icons[OZ_HOME_COUNT];
   gfx_thumbnail_t *covers;
   unsigned char attempts[OZONE_HOME_PAGE];
#ifdef HAVE_NETWORKING
   bool requested[OZONE_HOME_PAGE];
   retro_time_t download_after, grid_settled;
#endif
   gfx_surface_t *scenes[4][OZONE_HOME_SCENE_FRAMES]; /* landscape, animation frame */
   unsigned scene_mask;
   bool detailed_landscapes;
   bool still_landscapes;
   unsigned count, shortcuts, tile, button, first, columns, dock_columns;
   struct ozone_home_catalog *catalog;
   char *pending_path;
   unsigned pending_tab;
   unsigned return_count;
   int return_depth;
   bool grid_game_running;
   enum msg_hash_enums pending_action;
   ozone_home_context_t context;
   unsigned page_start, total, page_size, saved_tile;
   bool grid, editing_canvas;
   ozone_settings_panes_t panes;
   ozone_grid_t browser;
   ozone_grid_t parent;
   struct ozone_home_catalog *parent_catalog;
   unsigned collection; /* One-based sidebar source, zero for the library. */
   unsigned pointer_pos, press_pos;
   int press, pitch, size, top, left, step, row_step, diameter, dock_y, dock_x;
   bool active, lower, saved_lower, classic, dragged;
   float scroll, focus;
   unsigned focus_index;
   retro_time_t last_time, grid_open_time, settings_fade_time;
   retro_time_t dock_press_time;
   enum ozone_home_id pressed_shortcut;
   bool settings_fading_out;
   char subtitle[NAME_MAX_LENGTH];
} ozone_home_t;
