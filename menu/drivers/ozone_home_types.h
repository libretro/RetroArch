/* Home is a projection of visible menu entries and tabs. Only the main
 * thread resolves playlists and dispatches actions. */
#define OZONE_HOME_RECENT 12
#define OZONE_HOME_PAGE 18
#define OZONE_HOME_DOCK 8
enum ozone_home_id
{
   OZ_HOME_RECENT, OZ_HOME_RESUME, OZ_HOME_LOAD, OZ_HOME_CORE,
   OZ_HOME_IMPORT, OZ_HOME_LIBRARY, OZ_HOME_FAVORITES, OZ_HOME_HISTORY,
   OZ_HOME_NETPLAY, OZ_HOME_UPDATE, OZ_HOME_SETTINGS, OZ_HOME_QUIT,
   OZ_HOME_MENU, OZ_HOME_CIRCLE, OZ_HOME_BACK, OZ_HOME_GRID, OZ_HOME_COLLECTION,
   OZ_HOME_CARD, OZ_HOME_COUNT
};

typedef struct ozone_home_item
{
   enum ozone_home_id id;
   unsigned index, seed;
   char label[NAME_MAX_LENGTH];
} ozone_home_item_t;

typedef struct ozone_home
{
   ozone_home_item_t tiles[OZONE_HOME_PAGE];
   ozone_home_item_t dock[OZONE_HOME_DOCK];
   gfx_surface_t *icons[OZ_HOME_COUNT];
   gfx_thumbnail_t *covers;
   unsigned char attempts[OZONE_HOME_PAGE];
   gfx_surface_t *scenes[4];
   unsigned count, shortcuts, tile, button, first, columns, dock_columns;
   struct ozone_home_catalog *catalog;
   char *pending_path;
   unsigned pending_tab;
   bool pending_options;
   unsigned page_start, total, page_size, saved_tile;
   bool grid;
   unsigned pointer_pos, press_pos;
   int press, pitch, size, top, left, step, row_step, diameter, dock_y, dock_x;
   bool active, lower, classic, dragged;
   float scroll, focus;
   unsigned focus_index;
   retro_time_t last_time;
   char subtitle[NAME_MAX_LENGTH];
} ozone_home_t;
