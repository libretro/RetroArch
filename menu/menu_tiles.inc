/* One active browser. The render thread only reads the published page,
 * never the directory list, which can be replaced during navigation. */
/* Allow a partially visible row at each end of the viewport. */
#define MENU_TILES_MAX_ROWS 8
#define MENU_TILES_MAX ((MENU_TILES_MAX_ROWS + 1) * 4)
#define MENU_TILES_FADE_US 150000
/* A pause that stops a flick must also expire its velocity samples. */
#define MENU_TILES_FLICK_TIMEOUT_US 80000
typedef struct menu_tile
{
   char name[256];
   size_t index;
   unsigned type;
   int64_t duration_us;
   uint64_t bytes;
   bool folder, poster, parent, movie, music, archive, image;
   bool playback_checked, marked;
} menu_tile_t;

typedef struct menu_tile_sort
{
   unsigned key, focus, density, actions;
   enum msg_hash_enums item[11];
   float opening, density_position;
   bool available, open, descending;
} menu_tile_sort_t;

#define TILE_PATH_MAX 6
enum menu_tile_button
{
   TILE_BACK, TILE_SEARCH, TILE_CLEAR, TILE_SORT, TILE_VIEW, TILE_ENTRY, TILE_CRUMB,
   TILE_BUTTONS = TILE_CRUMB + TILE_PATH_MAX - 1
};

typedef struct menu_tile_page
{
   gfx_thumbnail_t *live; /* Borrowed from the viewer. */
   menu_tile_sort_t sort;
   menu_tile_t items[MENU_TILES_MAX];
   char title[256];
   char paste_name[256];
   unsigned search_depth, marked_count;
   unsigned browser_status;
   bool search_button;
   unsigned dims, columns, rows, header, unit, height, count;
   size_t start, total, selected;
   int hover, header_focus;
   int offset, pull, bar_width, bar_margin;
   bool bar_drag, scrolling;
   unsigned pressed_entry;
   int drag_x, drag_y;
   char drag_name[256];
   uint8_t feedback[TILE_BUTTONS];
   int mouse_x, mouse_y;
   float switch_alpha;
   float focus_dx, focus_dy;
   bool available, grid, stacked, folder_previews, dragging_file;
} menu_tile_page_t;

static menu_tile_page_t tiles, tiles_pending, tiles_view;
/* The producer owns tiles_dirty. Access tiles_pending_dirty only under
 * tiles_lock so a missed frame never loses a pending page change. */
static bool tiles_dirty, tiles_pending_dirty;
static retro_atomic_int_t tiles_lock, tiles_active;
static gfx_thumbnail_t tiles_art[MENU_TILES_MAX];
static bool tiles_initialized, tiles_in_archive;
#define MENU_TILES_EMPTY_PRESS (-4)
#define MENU_TILES_SORT_BUTTON (-5)
#define MENU_TILES_SEARCH_BUTTON (-12)
#define MENU_TILES_CLEAR_BUTTON (-13)
#define MENU_TILES_SORT_FIRST (-6)
#define MENU_TILES_SORT_ROWS (MENU_BROWSER_SORT_LAST + 1)
#define MENU_TILES_DENSITY_FIRST (-14)
#define MENU_TILES_DENSITY_LABEL (-20)
#define MENU_TILES_SCROLLBAR (-18)
#define MENU_TILES_CONTROL_REPEAT (-19)
static int64_t tiles_thumb_origin;
static int tiles_list_bar_width, tiles_list_bar_margin;
static int tiles_press_x;
static unsigned tiles_new_press_dims;
#define MENU_TILES_ACTION_HOLD_US 250000
static retro_time_t tiles_select_start;
static bool tiles_header_mouse;
static float tiles_pinch_span;
static struct
{
   unsigned dims;
   uint32_t first, second;
} tiles_pending_pinch;
static bool tiles_wait_for_lift;
static int tiles_pinch_target = -1;
static int tiles_press = -1, tiles_y;
static bool tiles_scrolled, tiles_drag_active, tiles_sideways, tiles_file_armed;
static struct
{
   int distance, moved;
   float velocity, last_speed;
   bool sustained;
   retro_time_t last_move, start;
} tiles_flick;
static struct
{
   int raw, released;
   float impulse;
   retro_time_t start;
} tiles_edge;
static char tiles_press_name[PATH_MAX_LENGTH];
static unsigned tiles_press_type;
static size_t tiles_drag_index;
static int tiles_drag_edge;
static retro_time_t tiles_drag_next;
enum menu_tile_open_kind
{
   TILE_OPEN_FOLDER, TILE_SWITCH_VIEW, TILE_CLOSE_SORT
};
static struct
{
   uintptr_t path;
   retro_time_t until;
   enum menu_pointer_type device;
   int x, y;
   enum menu_tile_open_kind kind;
} tiles_last_open;
static retro_time_t tiles_feedback_time;
static uintptr_t tiles_path;
static uintptr_t tiles_return_path;
static retro_time_t tiles_switch_start;
static retro_time_t tiles_sort_start;
static retro_time_t tiles_density_start;
static float tiles_density_from;
static struct
{
   retro_time_t start;
   size_t target;
   float dx, dy;
} tiles_focus;
static retro_time_t tiles_folder_ready;
static uintptr_t tiles_switch_path;
static size_t tiles_first_row;
static size_t tiles_column_offset;

#define TILE_PATH_HIT (-21)
typedef struct tile_path_bar
{
   int x, y, width, height, count;
   bool skipped;
   struct
   {
      char name[1024]; /* Room for 255 four-byte UTF-8 characters. */
      int left, width;
      size_t end;
   } part[TILE_PATH_MAX];
} tile_path_bar_t;

/* Only publish labels and geometry when the path or layout changes.
 * The renderer never follows pointers into the browser stack. */
static tile_path_bar_t tile_bar, tile_bar_pending, tile_bar_view;
static bool tile_bar_dirty, tile_bar_pending_dirty;
static bool tile_bar_measure;
static size_t tile_bar_skip, tile_bar_next;
static int tile_bar_x, tile_bar_y, tile_bar_w, tile_bar_h;

void menu_tiles_list_header(int x, int y, int width, int height,
      int bar_width, int bar_margin)
{
   tiles_list_bar_width = bar_width;
   tiles_list_bar_margin = bar_margin;
   tile_bar_x = x;
   tile_bar_y = y;
   tile_bar_w = width;
   tile_bar_h = height;
}

/* Keep the title, breadcrumbs and counter clear of the trailing actions. */
static int menu_tiles_title_width(const menu_tile_page_t *page)
{
   int u = page->header;
   int w = VIDEO_SCALE_W(page->dims);
   return w - (2 + page->sort.available + page->search_button + (page->search_depth != 0) +
         (w >= 10*u ? 2 : 0))*u - u/4;
}

static void menu_tiles_path_layout(const char *path, bool enabled)
{
   int u = tiles.header;
   int x = tiles.grid ? u : tile_bar_x;
   int y = tiles.grid ? 0 : tile_bar_y;
   int w = tiles.grid ? menu_tiles_title_width(&tiles) : tile_bar_w;
   int h = tiles.grid ? u : tile_bar_h;
   int i, n, slots, left, space;
   size_t start[TILE_PATH_MAX], end[TILE_PATH_MAX], pos, root, depth = 0;
   bool more;
   if (!enabled || h <= 0 || w < 3*h)
      w = 0;
   if ((uintptr_t)path == tiles_path && tile_bar.x == x && tile_bar.y == y
         && tile_bar.width == w && tile_bar.height == h)
      return;
   if ((uintptr_t)path != tiles_path)
      tile_bar_skip = 0;
   tile_bar_dirty = true;
   memset(tiles.feedback + TILE_CRUMB, 0, TILE_BUTTONS - TILE_CRUMB);
   tile_bar.count = 0;
   tile_bar.skipped = tile_bar_skip != 0;
   tile_bar.x = x;
   tile_bar.y = y;
   tile_bar.width = w;
   tile_bar.height = h;
   if (!w)
      return;
   /* Only local absolute paths have a predictable drive/root boundary.
    * Do not turn virtual paths, archive members or shares into links. */
   if (path[0] == '/' && !PATH_CHAR_IS_SLASH(path[1]))
      root = 1;
#ifdef _WIN32
   else if (path[0] && path[1] == ':' && PATH_CHAR_IS_SLASH(path[2]))
      root = 3;
#endif
   else
      return;
   pos = strlen(path);
   while (pos > root && PATH_CHAR_IS_SLASH(path[pos-1]))
      pos--;
   if (pos <= root || pos >= PATH_MAX_LENGTH)
      return;
   /* Reserve a slot for cycling back to the nearest ancestors even
    * when the last page happens to be exactly full. */
   slots = MIN(TILE_PATH_MAX - (tile_bar_skip ? 1 : 0), MAX(2,w/(2*h)));
   n = 0;
   while (pos > root)
   {
      size_t last = pos;
      while (pos > root && !PATH_CHAR_IS_SLASH(path[pos-1]))
         pos--;
      if (!depth || depth > tile_bar_skip)
      {
         start[n] = pos;
         end[n++] = last;
      }
      depth++;
      while (pos > root && PATH_CHAR_IS_SLASH(path[pos-1]))
         pos--;
      if (n == slots)
         break;
   }
   more = pos > root || (n == slots && (root != 1 || frontend_driver_root_in_drive_list()));
   if (pos == root && n < slots && (root != 1 || frontend_driver_root_in_drive_list()))
   {
      start[n] = 0;
      end[n++] = root;
   }
   left = x;
   space = w;
   /* The leading ellipsis cycles through older ancestors. Always keep
    * the current folder at the trailing edge, even on narrow screens. */
   if (more || tile_bar_skip)
   {
      if (more && n == slots && slots > 2 && !tile_bar_skip)
         n--;
      tile_bar_next = more ? tile_bar_skip+n-1 : 0;
      tile_bar.part[0].left = left;
      tile_bar.part[0].width = h;
      tile_bar.part[0].end = 0;
      strlcpy(tile_bar.part[0].name,"...",sizeof(tile_bar.part[0].name));
      tile_bar.count++;
      left += h;
      space -= h;
   }
   for (i = n-1; i >= 0; i--)
   {
      int k = tile_bar.count++;
      size_t len = MIN(end[i]-start[i],sizeof(tile_bar.part[k].name)-1);
      int width = i ? MIN(space/(i+1),MAX(h,(int)len*h/4+h)) : space;
      while (len && ((unsigned char)path[start[i]+len] & 0xC0) == 0x80)
         len--;
      memcpy(tile_bar.part[k].name,path+start[i],len);
      tile_bar.part[k].name[len] = '\0';
      tile_bar.part[k].left = left;
      tile_bar.part[k].width = width;
      tile_bar.part[k].end = end[i];
      left += width;
      space -= width;
   }
}

/* Main thread only. The listing owns its strings and a refresh can
 * replace them with a partial preview before the final order arrives. */
static char *tiles_sort_name;
static unsigned tiles_sort_type;
static uintptr_t tiles_paste_dir;

static void menu_tiles_forget_sort_name(void)
{
   free(tiles_sort_name);
   tiles_sort_name = NULL;
   tiles_paste_dir = 0;
}

/* Bound the history independently of directory size and nesting depth. */
#define MENU_TILES_HISTORY 16
static struct menu_tile_position
{
   uintptr_t path;
   size_t first_row, total;
   int offset;
   unsigned dims;
} tiles_history[MENU_TILES_HISTORY];

/* A row entering the viewport reuses the slots of the row leaving it.
 * Thumbnail callbacks retain their original addresses while scrolling. */
static unsigned menu_tile_slot(const menu_tile_page_t *page, unsigned i)
{
   return (unsigned)((page->start + i) % (page->columns * (page->rows + 1)));
}

static void menu_tiles_copy_input(menu_tile_page_t *dst, const menu_tile_page_t *src)
{
   dst->offset = src->offset;
   dst->pull = src->pull;
   dst->bar_width = src->bar_width;
   dst->bar_margin = src->bar_margin;
   dst->bar_drag = src->bar_drag;
   dst->scrolling = src->scrolling;
   dst->live = src->live;
   dst->selected = src->selected;
   dst->focus_dx = src->focus_dx;
   dst->focus_dy = src->focus_dy;
   dst->hover = src->hover;
   dst->header_focus = src->header_focus;
   dst->pressed_entry = src->pressed_entry;
   dst->dragging_file = src->dragging_file;
   dst->drag_x = src->drag_x;
   dst->drag_y = src->drag_y;
   memcpy(dst->feedback, src->feedback, sizeof(dst->feedback));
   dst->mouse_x = src->mouse_x;
   dst->mouse_y = src->mouse_y;
}

static void menu_tiles_publish(void)
{
   if (!tiles.available)
   {
      retro_atomic_store_release_int(&tiles_active, 0);
      return;
   }
   if (retro_atomic_cas_int(&tiles_lock, 0, 1))
   {
      if (tiles.grid)
      {
         if (tiles_dirty || !tiles_pending.grid)
         {
            tiles_pending = tiles;
            tiles_pending_dirty = true;
            tiles_dirty = false;
         }
         else
            menu_tiles_copy_input(&tiles_pending, &tiles);
      }
      else
      {
         tiles_pending.available = tiles.available;
         tiles_pending.grid = false;
         tiles_pending.header = tiles.header;
         menu_tiles_copy_input(&tiles_pending, &tiles);
         tiles_pending.dims = tiles.dims;
      }
      tiles_pending.switch_alpha = tiles.switch_alpha;
      tiles_pending.sort = tiles.sort;
      if (tile_bar_dirty)
      {
         tile_bar_pending = tile_bar;
         tile_bar_pending_dirty = true;
         tile_bar_dirty = false;
      }
      retro_atomic_store_release_int(&tiles_active, tiles.available);
      retro_atomic_store_release_int(&tiles_lock, 0);
   }
}

static void menu_tiles_clear_marks(void);
static void menu_tiles_clear_clipboard(void);

/* Keep completed, file-backed posters in their slots during a fullscreen
 * visit. A matching row alone cannot identify a file after a refresh. */
static struct retro_vfs_file_identity tiles_poster_ids[MENU_TILES_MAX];

static bool menu_tiles_same_poster(unsigned slot, const menu_rows_t *list,
      const char *path, bool returning)
{
   const menu_tile_t *tile = &tiles.items[slot];
   gfx_thumbnail_t *art = &tiles_art[slot];
   struct retro_vfs_file_identity id = {0};
   const char *name;
   char full[PATH_MAX_LENGTH];
   if (tiles_in_archive || tile->folder || tile->index >= list->size ||
         retro_atomic_load_acquire_int(&art->status) != GFX_THUMBNAIL_STATUS_AVAILABLE ||
         !art->texture || art->anim || !art->anim_surface)
      return false;
   name = list->list[tile->index].path;
   if (tile->type != list->list[tile->index].type || !name
         || fill_pathname_join(full, path, name, sizeof(full)) >= sizeof(full)
         || !gfx_thumbnail_has_file(art, full)
         || filestream_stat_identity(full, &id) != 1
         || id.type != RETRO_VFS_IDENTITY_REGULAR
         || (tile->bytes && id.size != tile->bytes))
      return false;
   if (returning)
      return memcmp(&id, &tiles_poster_ids[slot], sizeof(id)) == 0;
   tiles_poster_ids[slot] = id;
   return true;
}

static void menu_tiles_release_page(const menu_rows_t *list, const char *path)
{
   unsigned i;
   bool kept = false;
   menu_tiles_clear_marks();
   menu_tiles_forget_sort_name();
   if (tiles_initialized)
      for (i = 0; i < MENU_TILES_MAX; i++)
      {
         if (list && tiles.items[i].index >= tiles.start
               && tiles.items[i].index - tiles.start < tiles.count
               && menu_tiles_same_poster(i, list, path, false))
         {
            tiles.items[i].playback_checked = false;
            kept = true;
            continue;
         }
         gfx_thumbnail_reset(&tiles_art[i]);
         tiles.items[i].index = SIZE_MAX;
      }
   tiles_flick.distance = tiles.pull = 0;
   tiles_pinch_span = 0;
   tiles_select_start = 0;
   tiles_initialized = kept;
   tiles_column_offset = 0;
   tiles.available = tiles.grid = false;
   tiles_focus.start = 0;
   tiles.focus_dx = tiles.focus_dy = 0;
   memset(tiles.feedback, 0, sizeof(tiles.feedback));
   tiles_feedback_time = 0;
   tiles.sort.open = false;
   tiles.sort.actions = 0;
   tiles.header_focus = 0;
   tiles_press = -1;
   tiles.dragging_file = false;
   if (tiles_last_open.kind != TILE_SWITCH_VIEW)
      tiles_last_open.until = 0;
   tiles_path = 0;
   tiles_return_path = 0;
   menu_tiles_publish();
}

static void menu_tiles_reset_browser(void)
{
   tiles_switch_start = 0;
   tiles_last_open.until = 0;
   memset(tiles_history, 0, sizeof(tiles_history));
   menu_tiles_release_page(NULL, NULL);
}

void menu_tiles_reset(void)
{
   menu_quick_hide();
   menu_tiles_clear_clipboard();
   menu_tiles_reset_browser();
}

bool menu_browser_archive_label(const char *label)
{
   return string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_STR)
       || string_is_equal(label, MENU_ENUM_LABEL_DEFERRED_ARCHIVE_OPEN_DETECT_CORE_STR);
}

static bool menu_tiles_context(menu_rows_t **out, const char **path)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *stack, *list;
   const char *label;
   if (!st->entries.list || menu_input_dialog_get_display_kb())
      return false;
   stack = MENU_LIST_GET(st->entries.list, 0);
   list = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   if (!stack || !stack->size || !list || !list->size)
      return false;
   label = stack->list[stack->size - 1].label;
   *path = stack->list[stack->size - 1].path;
   *out = list;
   return label && *path && **path &&
         (stack->list[stack->size - 1].type == FILE_TYPE_HTTP_DIRECTORY_PAGE
          || list->list[0].type == FILE_TYPE_PARENT_DIRECTORY
          || string_is_equal(label, MENU_ENUM_LABEL_FAVORITES_STR)
          || menu_browser_archive_label(label));
}

bool menu_tiles_in_browser(void)
{
   menu_rows_t *list;
   const char *path;
   return menu_tiles_context(&list, &path);
}

/* Tiles adds a density control below the five common sort options. */
typedef struct menu_sort_box
{
   int x, y, width, row, rows;
} menu_sort_box_t;

static menu_sort_box_t menu_tiles_sort_box(const menu_tile_page_t *page)
{
   menu_sort_box_t box;
   int w = VIDEO_SCALE_W(page->dims), h = VIDEO_SCALE_H(page->dims);
   int u = page->header, pad = u/6;
   int bottom = page->grid ? h : h-2*u;
   int top = page->grid ? u : 0;
   box.rows = page->sort.actions ? (int)page->sort.actions :
         MENU_TILES_SORT_ROWS + (page->grid ? 2 : 0);
   box.row = MIN(u,(bottom-top-2*pad)/(box.rows+1));
   box.width = MIN((page->grid ? 8 : 7)*u,w-2*pad);
   box.x = MAX(pad,w-box.width-(page->grid ? pad : u));
   box.y = page->grid ? top+pad : bottom-pad-box.row*(box.rows+1);
   if (page->sort.actions)
   {
      box.x = (w-box.width)/2;
      box.y = top + (bottom-top-box.row*(box.rows+1))/2;
   }
   return box;
}

static int menu_tiles_thumb(const menu_tile_page_t *page, int *height, int *travel);

static int menu_tiles_bar_target(void)
{
   return MAX(tiles.bar_width * 3, (int)tiles.header / 3);
}

static int menu_tiles_hit(int x, int y)
{
   int w = VIDEO_SCALE_W(tiles.dims);
   int h = tiles.header;
   unsigned column, index;
   if (x < 0 || y < 0 || x >= w || y >= (int)VIDEO_SCALE_H(tiles.dims))
      return -1;
   if (tiles.sort.open)
   {
      menu_sort_box_t box = menu_tiles_sort_box(&tiles);
      int offset = y-box.y-box.row;
      if (x >= box.x && x < box.x+box.width &&
            offset >= 0 && offset < box.rows*box.row)
      {
         if (!tiles.sort.actions && offset >= MENU_TILES_SORT_ROWS*box.row)
         {
            int pad = box.row/4;
            int dx = x-box.x-pad;
            int width = box.width-2*pad;
            if (offset < (MENU_TILES_SORT_ROWS+1)*box.row || dx < 0 || dx >= width)
               return MENU_TILES_DENSITY_LABEL;
            return MENU_TILES_DENSITY_FIRST - ((dx+1)*MENU_TILE_DENSITY_LAST-1)/width;
         }
         return MENU_TILES_SORT_FIRST - offset/box.row;
      }
      return -1;
   }
   if (tiles.sort.available)
   {
      int i;
      int sx = w - (tiles.grid ? 2 : 3)*h;
      int sy = tiles.grid ? 0 : (int)VIDEO_SCALE_H(tiles.dims)-2*h;
      if (y >= tile_bar.y && y < tile_bar.y+tile_bar.height)
         for (i = 0; i+1 < tile_bar.count; i++)
            if (x >= tile_bar.part[i].left && x < tile_bar.part[i].left+tile_bar.part[i].width)
               return TILE_PATH_HIT-i;
      if (x >= sx && x < sx+h && y >= sy && y < sy+h)
         return MENU_TILES_SORT_BUTTON;
   }
   if (!tiles.grid)
      return (x >= w-2*h && x < w-h && y >= (int)VIDEO_SCALE_H(tiles.dims)-2*h
            && y < (int)VIDEO_SCALE_H(tiles.dims)-h) ? -2 : -1;
   if (y < h)
   {
      if (x >= w - h) return -2;
      if (tiles.search_button && x >= w-3*h) return MENU_TILES_SEARCH_BUTTON;
      if (x < h) return -3;
      if (tiles.search_depth && x < 2*h) return MENU_TILES_CLEAR_BUTTON;
      return -1;
   }
   if (tiles.total > tiles.rows * tiles.columns)
   {
      /* Enlarge only the grip for touch. Keep track jumps at the edge,
       * leaving the rest of the rightmost tile available for taps. */
      if (x >= w - menu_tiles_bar_target())
         return MENU_TILES_SCROLLBAR;
      /* A small list margin can otherwise leave no extra grip area
       * on a landscape display with missing DPI information. */
      if (x >= w - MAX(h/2, tiles.bar_width + 2*tiles.bar_margin) &&
            menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN)
      {
         int height, travel;
         int top = menu_tiles_thumb(&tiles, &height, &travel);
         if (y >= top - 2*tiles.bar_margin && y < top + height + 2*tiles.bar_margin)
            return MENU_TILES_SCROLLBAR;
      }
   }
   /* Match the integer cell width used by menu_tiles_draw_frame. Ignore
    * leftover pixels instead of wrapping them onto the next row. */
   column = x / (w / tiles.columns);
   if (column >= tiles.columns)
      return -1;
   y += tiles.offset + tiles.pull;
   if (y < h)
      return -1;
   index = (y-h) / tiles.height * tiles.columns + column;
   return index < tiles.count ? (int)index : -1;
}

static void menu_tiles_update_buttons(struct menu_state *st, unsigned dims,
      const settings_t *settings)
{
   static const int hits[TILE_ENTRY] = {
      -3, MENU_TILES_SEARCH_BUTTON, MENU_TILES_CLEAR_BUTTON, MENU_TILES_SORT_BUTTON, -2
   };
   unsigned pos = st->input_state.pointer.pos;
   unsigned pd = st->driver_ctx->set_texture && !menu_tiles_touch_active()
         ? disp_get_ptr()->framebuf_dims : dims;
   bool mouse = st->input_state.pointer.type == MENU_POINTER_MOUSE;
   bool down = tiles_press != -1 && !(st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED);
   int hit = -1, step = 0;
   retro_time_t now = 0;
   unsigned i;
   if (!mouse)
      tiles.mouse_x = tiles.mouse_y = -1;
   if ((mouse || down) && VIDEO_SCALE_W(pd) && VIDEO_SCALE_H(pd))
   {
      int x = VIDEO_POS_X(pos)*VIDEO_SCALE_W(dims)/VIDEO_SCALE_W(pd);
      int y = VIDEO_POS_Y(pos)*VIDEO_SCALE_H(dims)/VIDEO_SCALE_H(pd);
      hit = menu_tiles_hit(x, y);
      if (tiles_press >= 0 && abs(y-tiles_y) > (int)tiles.height/2)
         down = false;
      if (mouse)
      {
         /* Mouse movement changes hover, not the underlined OK target.
          * A parked cursor must not hide a new D-pad selection. */
         if (x != tiles.mouse_x || y != tiles.mouse_y)
            tiles_header_mouse = true;
         tiles.mouse_x = x;
         tiles.mouse_y = y;
      }
   }
   tiles.hover = mouse && (!tiles.header_focus || tiles_header_mouse)
         ? hit : (tiles.header_focus ? tiles.header_focus : -1);
   if (tiles_press == MENU_TILES_SCROLLBAR || tiles.scrolling)
      tiles.hover = -1;
   if (tiles.dragging_file)
   {
      int target = menu_tiles_hit(tiles.drag_x, tiles.drag_y);
      const menu_tile_t *item = target >= 0
            ? &tiles.items[menu_tile_slot(&tiles, target)] : NULL;
      tiles.hover = item && item->folder ? target : -1;
   }
   /* Blend from the current level so a quick reversal never jumps.
    * 100 is the theme hover colour, 200 is a held press. */
   for (i = 0; i < TILE_CRUMB + (unsigned)MAX(0,tile_bar.count-1); i++)
   {
      int level = tiles.feedback[i];
      int target = 0;
      if (i == TILE_ENTRY)
      {
         /* Only one tile can be held. Keep its index through release,
          * but never carry the previous tint into a different cell. */
         if (tiles.grid && down && hit >= 0 && tiles_press == hit
               && string_is_equal(st->driver_ctx->ident, "glui"))
         {
            if (tiles.pressed_entry != (unsigned)hit)
               level = 0;
            tiles.pressed_entry = (unsigned)hit;
            target = 200;
         }
      }
      else
      {
         int id = i >= TILE_CRUMB ? TILE_PATH_HIT - ((int)i - TILE_CRUMB) : hits[i];
         if (down && hit == id && tiles_press == hit)
            target = 200;
         else if (tiles.hover == id || (i == TILE_SORT && tiles.sort.open))
            target = 100;
      }
      if (level == target)
         continue;
      if (!step)
      {
         step = 200;
         if (settings->uints.menu_materialui_transition_animation != MATERIALUI_TRANSITION_ANIM_NONE
               && string_is_equal(st->driver_ctx->ident, "glui"))
         {
            retro_time_t elapsed;
            now = menu_driver_get_current_time();
            elapsed = now - tiles_feedback_time;
            step = !tiles_feedback_time ? 16 : (int)MIN(200, MAX(1, elapsed / 1000));
         }
      }
      tiles.feedback[i] = level < target ? MIN(target, level + step*(target == 200 ? 3 : 1))
                                         : MAX(target, level - step*(i == TILE_ENTRY ? 2 : 1));
   }
   tiles_feedback_time = now;
}

static void menu_tiles_select(size_t index)
{
   struct menu_state *st = menu_state_get_ptr();
   if (index == st->selection_ptr) return;
   st->selection_ptr = index;
   if (st->driver_ctx->navigation_set)
      st->driver_ctx->navigation_set(st->userdata, true);
}

static size_t menu_tiles_last_start(const menu_tile_page_t *page)
{
   size_t rows = (page->total - 1) / page->columns + 1;
   return rows > page->rows ? rows - page->rows : 0;
}

#include "menu_quick.inc"

#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI)
static void menu_quick_icons_visible(menu_tiles_theme_t *theme);
#endif

bool menu_tiles_grid_active(void)
{
   return tiles.available && tiles.grid;
}

/* Touch uses the full UI resolution even on software menu drivers. */
bool menu_tiles_touch_active(void)
{
   return menu_tiles_grid_active() &&
         menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
}

bool menu_tiles_take_preview(gfx_thumbnail_t *dest, const char *path)
{
   unsigned i;
   if (tiles_initialized && menu_tiles_grid_active())
      for (i = 0; i < tiles.count; i++)
         if (gfx_thumbnail_take_preview(dest,
                  &tiles_art[menu_tile_slot(&tiles, i)], path))
            return true;
   return false;
}

static bool menu_tiles_scroll_rows(int rows)
{
   menu_rows_t *list;
   const char *path;
   size_t first, end, selected;
   if (tiles.sort.open)
      return true;
   if (rows)
      tiles.header_focus = 0;
   if (tiles_sort_name && rows)
      menu_tiles_forget_sort_name();
   if (!tiles.grid || !menu_tiles_context(&list, &path)
         || (uintptr_t)path != tiles_path || list->size != tiles.total)
      return false;
   tiles_column_offset = 0;
   tiles_first_row = (size_t)MAX(0, (int64_t)tiles_first_row + rows);
   tiles_first_row = MIN(tiles_first_row, menu_tiles_last_start(&tiles));
   first = tiles_first_row * tiles.columns;
   end = MIN(first + tiles.columns * tiles.rows, list->size);
   selected = menu_state_get_ptr()->selection_ptr;
   if (selected < first)
      menu_tiles_select(MIN(first + selected % tiles.columns, end - 1));
   else if (selected >= end)
      menu_tiles_select(end - tiles.columns + selected % tiles.columns);
   return true;
}

bool menu_tiles_scroll(int rows)
{
   if (menu_quick_active())
   {
      struct menu_state *st = menu_state_get_ptr();
      if (rows)
         quick_drag.glide = 0;
      if (rows && !quick_compare && !quick_main.upscale_compare && !quick_drag.sorting &&
            !(st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED))
         quick_scroll_to(st, (quick_custom_list() ? (int64_t)quick_editor.index :
               (int64_t)st->selection_ptr) + rows);
      return true;
   }
   if (rows)
   {
      tiles.offset = tiles.pull = 0;
      tiles_flick.distance = 0;
   }
   return menu_tiles_scroll_rows(rows);
}

/* Allow a pause to drop onto an edge row before scrolling. Repeat by
 * time, never by frame count or by replaying missed steps after a stall. */
static void menu_tiles_drag_scroll(int x, int y)
{
   retro_time_t now = menu_driver_get_current_time();
   int top = (int)tiles.header;
   int bottom = VIDEO_SCALE_H(tiles.dims);
   int margin = MIN(top * 2 / 3, (bottom - top) / 4);
   int edge = 0;
   if (y >= top && x < (int)VIDEO_SCALE_W(tiles.dims) - MAX(6, top / 4))
   {
      if (y < top + margin && tiles_first_row)
         edge = -1;
      else if (y >= bottom - margin && tiles_first_row < menu_tiles_last_start(&tiles))
         edge = 1;
   }
   if (edge != tiles_drag_edge)
   {
      tiles_drag_edge = edge;
      tiles_drag_next = now + 350000;
   }
   else if (edge && now >= tiles_drag_next)
   {
      menu_tiles_scroll_rows(edge);
      tiles_drag_next = now + 180000;
   }
}

static int64_t menu_tiles_content_position(void)
{
   return (int64_t)tiles_first_row * tiles.height + tiles.offset;
}

int64_t menu_tiles_scroll_position(void)
{
   return menu_tiles_content_position() + tiles.pull;
}

/* The first row owns the thumbnail slots. Keep the fractional row in
 * pixels so a change of slot never changes the motion of the content. */
static bool menu_tiles_scroll_pixels(int64_t delta)
{
   int64_t height = tiles.height;
   int64_t pos = menu_tiles_content_position() + delta;
   int64_t limit = menu_tiles_last_start(&tiles) * height;
   int64_t row;
   pos = MAX(0, MIN(limit, pos));
   row = pos / height;
   if (row != (int64_t)tiles_first_row &&
         !menu_tiles_scroll_rows((int)(row - (int64_t)tiles_first_row)))
      return false;
   tiles.offset = (int)(pos % height);
   return pos > 0 && pos < limit;
}

/* Match MaterialUI list resistance without moving thumbnail slots,
 * the scrollbar or saved folder positions beyond the content. */
#define MENU_TILES_RESISTANCE 0.35f
static void menu_tiles_return_edge(void)
{
   retro_time_t now = menu_driver_get_current_time();
   float t;
   if (!tiles_edge.start)
   {
      tiles_edge.start = now;
      tiles_edge.released = tiles.pull;
      tiles_edge.impulse = 0.0f;
   }
   t = 1.0f - MIN(1.0f, (now - tiles_edge.start) / 320000.0f);
   /* A held pull starts at rest. A flick arrives with outward speed.
    * Both curves finish at the boundary with zero velocity. */
   tiles.pull = (int)(t * t * (tiles_edge.released * (3.0f - 2.0f * t)
         + tiles_edge.impulse * (1.0f - t)));
   /* Zero ends the animation. Keep the first pixel on the rising
    * side of a flick whose peak will be visible. The impulse term
    * t*t(1-t) peaks at t = 2/3 with a value of 4/27. */
   if (!tiles.pull && t > 2.0f / 3.0f &&
         fabsf(tiles_edge.impulse) >= 27.0f / 4.0f)
      tiles.pull = tiles_edge.impulse < 0.0f ? -1 : 1;
}

/* Integrate the release speed over time, independent of frame rate. */
static void menu_tiles_coast(void)
{
   retro_time_t elapsed = menu_driver_get_current_time() - tiles_flick.start;
   float t = MIN(1.0f, (float)elapsed / 360000.0f);
   int target = (int)(tiles_flick.distance * t * (2.0f - t));
   int64_t origin = menu_tiles_content_position() - tiles_flick.moved;
   /* A late frame still owes the remaining travel. Both the glide
    * and the rebound clamp their progress to the end of the curve. */
   if (elapsed < 0)
   {
      tiles_flick.distance = 0;
      return;
   }
   if (!menu_tiles_scroll_pixels(target - tiles_flick.moved))
   {
      int distance = tiles_flick.distance;
      int travelled = (int)(menu_tiles_content_position() - origin);
      if (travelled == target && t < 1.0f)
      {
         tiles_flick.moved = target;
         return;
      }
      tiles_flick.distance = 0;
      if (abs(travelled) < abs(distance))
      {
         /* Invert the coast curve at contact so a slow frame does
          * not change the impact speed or delay the rebound. */
         float remaining = sqrtf(1.0f - (float)travelled / distance);
         float limit = (VIDEO_SCALE_H(tiles.dims) - tiles.header) * 0.5f;
         float impulse = 2.0f * distance * remaining *
               MENU_TILES_RESISTANCE * (320000.0f / 360000.0f);
         tiles_edge.start = tiles_flick.start +
               (retro_time_t)(360000.0f * (1.0f - remaining));
         tiles_edge.released = 0;
         tiles_edge.impulse = MAX(-limit, MIN(limit, impulse));
         menu_tiles_return_edge();
      }
   }
   else if (t >= 1.0f)
      tiles_flick.distance = 0;
   tiles_flick.moved = target;
}

/* The same minimum grip and end insets as the MaterialUI list. */
int menu_browser_scrollbar_height(int track, int width, float fraction)
{
   int proportional = (int)(track * fraction);
   return MIN(track - 1, MAX(proportional, MIN(track / 2, width * 6)));
}

int menu_browser_scrollbar_offset(int64_t position, int64_t range, int travel)
{
   /* Match the nearest-pixel rounding used by List and by the
    * inverse mapping in menu_tiles_drag_thumb(). */
   return range > 0 ? (int)((position * travel + range / 2) / range) : 0;
}

static int menu_tiles_thumb(const menu_tile_page_t *page, int *height, int *travel)
{
   size_t last = menu_tiles_last_start(page);
   int track = VIDEO_SCALE_H(page->dims) - page->header - 2 * page->bar_width;
   int64_t pos = (int64_t)(page->start / page->columns) * page->height + page->offset;
   *height = menu_browser_scrollbar_height(track, page->bar_width,
         (float)page->rows / (last + page->rows));
   *travel = track - *height;
   return page->header + page->bar_width +
         menu_browser_scrollbar_offset(pos, (int64_t)last * page->height, *travel);
}

static void menu_tiles_drag_thumb(int y, bool down)
{
   int height, travel;
   int top = menu_tiles_thumb(&tiles, &height, &travel);
   int64_t last = (int64_t)menu_tiles_last_start(&tiles) * tiles.height;
   int64_t position;
   int64_t current = menu_tiles_content_position();
   if (travel <= 0)
      return;
   if (down)
   {
      /* Several rows can share a pixel. Anchor a thumb drag to the
       * actual starting row, and center a track press on the pointer. */
      int margin = menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
            ? 2 * tiles.bar_margin : tiles.bar_width / 2;
      tiles_y = y;
      if (y >= top - margin && y < top + height + margin)
      {
         /* A thumb grab has no competing tap action. Follow even
          * small movements from the original point of contact. */
         tiles_drag_active = true;
         tiles_thumb_origin = current * travel;
      }
      else
      {
         /* At either end the thumb cannot center under the pointer.
          * Start dragging from the clamped position without overshoot. */
         int offset = y - (int)tiles.header - tiles.bar_width - height / 2;
         tiles_thumb_origin = MAX(0, MIN(offset, travel)) * last;
      }
      /* Defer touch track jumps until a vertical drag or a tap.
       * A second finger or a sideways swipe can still cancel them. */
      if (menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN)
         return;
   }
   position = tiles_thumb_origin + (y - tiles_y) * last;
   if (position < 0 || position > last * travel)
   {
      /* Discard travel beyond either end so the first pixel back
       * moves the thumb, even when the pointer left the track. */
      position = MAX(0, MIN(position, last * travel));
      tiles_thumb_origin = position;
      tiles_y = y;
   }
   menu_tiles_scroll_pixels((position + travel/2) / travel - current);
}

/* Main-thread activation only. Native list geometry is frozen while
 * the grid owns the viewport. Never accept a tile from a previous folder. */
bool menu_tiles_activation_visible(size_t index, bool list_visible)
{
   menu_rows_t *list;
   const char *path;
   if (!tiles.grid)
      return list_visible;
   return index >= tiles.start && index - tiles.start < tiles.count
         && menu_tiles_context(&list, &path) && (uintptr_t)path == tiles_path
         && index < list->size;
}

/* Auto is first on screen, but follows Large in saved settings. */
static unsigned menu_tiles_density_segment(unsigned density)
{
   return density == MENU_TILE_DENSITY_AUTO ? 0 : density + 1;
}

/* Use the physical size of the standard cell unit. Portrait reserves
 * more space for stacked labels. Requery display metrics on rotation,
 * never on each animation frame. */
static unsigned menu_tiles_auto_density(unsigned dims, unsigned header)
{
   static unsigned last_dims;
   static float dpi;
   bool portrait = VIDEO_SCALE_H(dims) >= VIDEO_SCALE_W(dims);
   float target;
   if (dims != last_dims)
   {
      gfx_ctx_metrics_t metrics;
      metrics.type = DISPLAY_METRIC_DPI;
      metrics.value = &dpi;
      if (!video_context_driver_get_metrics(&metrics))
         dpi = 0.0f;
      last_dims = dims;
   }
   if (!(dpi > 0.0f))
      return portrait ? MENU_TILE_DENSITY_STANDARD : MENU_TILE_DENSITY_LARGE;
   /* Choose the closest of the existing 0.8x, 1x and 1.33x sizes. */
   target = dpi * (portrait ? 0.30f : 0.27f);
   if (target < header * 0.90f)
      return MENU_TILE_DENSITY_COMPACT;
   if (target > header * (7.0f / 6.0f))
      return MENU_TILE_DENSITY_LARGE;
   return MENU_TILE_DENSITY_STANDARD;
}

static void menu_tiles_set_density(unsigned density)
{
   settings_t *settings = config_get_ptr();
   tiles.sort.focus = MENU_TILES_SORT_ROWS;
   if (settings->uints.menu_file_browser_tile_density != density)
   {
      /* Retarget from the last displayed position, even on a reversal. */
      tiles_density_from = tiles.sort.density_position;
      tiles_density_start = menu_driver_get_current_time();
      tiles.sort.density = density;
      settings->uints.menu_file_browser_tile_density = density;
      settings->flags |= SETTINGS_FLG_MODIFIED;
   }
}

/* A completed zoom consumes the pair until either finger lifts.
 * Invalid gestures stay cancelled until all fingers lift. */
void menu_tiles_pinch(uint32_t first, uint32_t second, unsigned dims)
{
   static int start_cell;
   int w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   int x1 = VIDEO_POS_X(first), y1 = VIDEO_POS_Y(first);
   int x2 = VIDEO_POS_X(second), y2 = VIDEO_POS_Y(second);
   int width = VIDEO_SCALE_W(tiles.dims), height = VIDEO_SCALE_H(tiles.dims);
   int right = width - menu_tiles_bar_target();
   float dx, dy, span, threshold;
   unsigned density = tiles.sort.density;
   tiles_pending_pinch.dims = 0;
   if (!dims)
   {
      tiles_pinch_span = 0;
      return;
   }
   tiles_flick.distance = 0;
   /* The input driver leaves the second position zero for extra
    * contacts. The origin itself is also outside the grid. */
   if (!second)
      tiles_wait_for_lift = true;
   if (tiles_wait_for_lift || tiles_pinch_span < 0)
      return;
   /* Input precedes layout. Only a new pair may start on the first
    * frame after rotation. Hit-test both contacts against the new grid. */
   if (tiles.dims != dims && !tiles_pinch_span && tiles_press == -1)
   {
      const struct menu_state *st = menu_state_get_ptr();
      if (!st->input_state.select_inhibit &&
            !(st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED))
      {
         tiles_pending_pinch.dims = dims;
         tiles_pending_pinch.first = first;
         tiles_pending_pinch.second = second;
         return;
      }
   }
   /* The first contact may have left its original control. Consume
    * the pair before cancellation clears the press or file drag.
    * Empty grid space accepts a pinch until the first contact starts
    * scrolling or catches a glide. */
   if (!tiles.grid || tiles.sort.open || !w || !h ||
         (tiles_press < -1 && (tiles_press != MENU_TILES_EMPTY_PRESS ||
               tiles_scrolled || tiles_sideways)) ||
         tiles.dragging_file || (tiles_press >= 0 && tiles_file_armed) ||
         tiles.dims != video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU) ||
         x1 < 0 || x2 < 0 || y1 >= h || y2 >= h ||
         x1*width >= right*w || x2*width >= right*w ||
         y1*height < (int)tiles.header*h || y2*height < (int)tiles.header*h)
   {
      tiles_wait_for_lift = true;
      return;
   }
   dx = (float)(x1-x2)*width/w;
   dy = (float)(y1-y2)*height/h;
   span = sqrtf(dx*dx + dy*dy);
   if (!tiles_pinch_span)
   {
      /* A held contact without a grid press was canceled, e.g. by
       * rotation. Do not revive it when the second finger lands.
       * Simultaneous contacts have no prior press to check. */
      if ((tiles_press == -1 && (menu_state_get_ptr()->input_state.pointer.flags
                  & MENU_INP_PTR_FLG_PRESSED)) ||
            span == 0.0f ||
            menu_tiles_hit(x1*width/w, y1*height/h) == MENU_TILES_SCROLLBAR ||
            menu_tiles_hit(x2*width/w, y2*height/h) == MENU_TILES_SCROLLBAR)
         tiles_wait_for_lift = true;
      else
      {
         /* One finger may stay still while the other crosses a row.
          * Pick the cell when the pair forms, before the midpoint drifts. */
         start_cell = menu_tiles_hit((x1+x2)*width/(2*w), (y1+y2)*height/(2*h));
         /* A close pair can still spread. Require it to clear the
          * minimum separation before counting movement toward zoom. */
         tiles_pinch_span = MAX(span, tiles.header / 2.0f);
      }
      return;
   }
   if (density == MENU_TILE_DENSITY_AUTO)
      density = menu_tiles_auto_density(tiles.dims, tiles.header);
   threshold = MAX(tiles.header*0.75f, tiles_pinch_span*0.25f);
   if (span >= tiles_pinch_span + threshold)
   {
      if (density < MENU_TILE_DENSITY_LARGE)
         menu_tiles_set_density(density + 1);
   }
   else if (span <= tiles_pinch_span - threshold)
   {
      if (density > MENU_TILE_DENSITY_COMPACT)
         menu_tiles_set_density(density - 1);
   }
   else
      return;
   tiles_pinch_target = start_cell;
   tiles_pinch_span = -1;
}

/* Sorting a large folder temporarily replaces its entries with a preview.
 * Keep the existing grid's header controls until the final rows arrive. */
static bool menu_tiles_can_sort(const menu_rows_t *list, const char *path)
{
   return list->browser_sortable || (tiles.grid && tiles.sort.available &&
         tiles_path == (uintptr_t)path && (menu_dirwalk_pending() ||
            menu_displaylist_filebrowser_pending()));
}

/* The item menu shares the sort panel's modal input and drawing.
 * Keep the original press identity until the menu is dismissed. */
static bool menu_tiles_press_valid(menu_rows_t *list, const char *path, size_t index)
{
   return tiles.grid && tiles_path == (uintptr_t)path && index < list->size &&
         list->list[index].type == tiles_press_type &&
         string_is_equal(list->list[index].path, tiles_press_name);
}

static bool menu_tiles_item_valid(menu_rows_t *list, const char *path)
{
   return menu_tiles_press_valid(list, path, menu_state_get_ptr()->selection_ptr);
}

static bool menu_tiles_record_item(const menu_rows_t *list, const char *path, size_t index)
{
   if ((uintptr_t)path != tiles_path || index >= list->size ||
         !list->list[index].path ||
         strlcpy(tiles_press_name, list->list[index].path,
            sizeof(tiles_press_name)) >= sizeof(tiles_press_name))
      return false;
   tiles_press_type = list->list[index].type;
   return true;
}

#include "menu_tile_transfer.inc"

static bool menu_tiles_can_transfer(const char *path)
{
   return tiles.sort.available && !tiles_in_archive && !tiles_transfer_busy &&
         path_is_absolute(path) && !strstr(path, "://");
}

static bool menu_tiles_file_type(unsigned type)
{
   return type != FILE_TYPE_DIRECTORY && type != FILE_TYPE_PARENT_DIRECTORY &&
         type != FILE_TYPE_USE_DIRECTORY && type != FILE_TYPE_NONE;
}

static bool menu_tiles_read_selection(const char *text, size_t length, void *userdata)
{
   char **copy = (char**)userdata;
   if (!text || !length || memchr(text, 0, length))
      return false;
   *copy = strdup(text);
   return *copy != NULL;
}

/* Replace the marks only after the complete filtered listing has been
 * captured. A directory walk preview may still be missing rows. */
static void menu_tiles_bulk_select(menu_rows_t *list, const char *path,
      enum msg_hash_enums action)
{
   bool invert = action == MSG_TILES_INVERT_SELECTION;
   bool paste = action == MSG_TILES_SELECT_CLIPBOARD;
   char *lines = NULL;
   size_t count = 0;
   struct menu_tile_set picked = {0};
   struct menu_tile_pick **tail = &picked.first;
   const char **names = NULL;
   size_t i;
   if (!list->browser_sortable || !menu_tiles_can_transfer(path))
      goto fail;
   if (paste)
   {
      char *line, *next;
      size_t capacity = 1;
      uintptr_t origin = (uintptr_t)path;
      bool native;
#ifdef HAVE_CLIPBOARD_FILE_LIST
      lines = frontend_clipboard_get_files();
#else
      lines = frontend_clipboard_get_file();
      if (lines)
      {
         /* A native reference is one absolute path, never a list of names. */
         if (!path_is_absolute(lines) || strpbrk(lines, "\r\n"))
            goto fail;
      }
#endif
      native = lines != NULL;
      if (!native && !frontend_clipboard_read_text(menu_tiles_read_selection, &lines))
         goto fail;
      /* Clipboard backends can pump events and replace the listing. */
      if (!menu_tiles_context(&list, &path) || origin != (uintptr_t)path ||
            !menu_tiles_item_valid(list, path) || !list->browser_sortable ||
            !menu_tiles_can_transfer(path))
         goto fail;
      for (line = lines; *line; line++)
         if (*line == '\n')
            capacity++;
      names = (const char**)calloc(capacity, sizeof(*names));
      if (!names)
         goto fail;
      /* Only compare names against browser rows. Never open a clipboard path. */
      for (line = lines; line; line = next)
      {
         const char *name;
         next = strchr(line, '\n');
         if (next)
         {
            if (next > line && next[-1] == '\r')
               next[-1] = 0;
            *next++ = 0;
         }
         if (!*line || strchr(line, '\r') || (native && !path_is_absolute(line)))
            continue;
         /* Windows Copy as path quotes each absolute path separately.
          * Keep literal quotes on bare filenames where they are legal. */
         if (*line == '"' && path_is_absolute(line + 1))
         {
            char *end = line + strlen(line) - 1;
            if (*end != '"')
               continue;
            *end = 0;
            line++;
         }
         name = path_basename_nocompression(line);
         if (name != line && (!path_is_absolute(line) ||
               !menu_tiles_in_directory(line, path)))
            continue;
         if (*name)
            names[count++] = name;
      }
      if (!count)
         goto fail;
   }
   else if (invert && tiles_marks.count)
   {
      /* Avoid scanning every mark for each file in large listings. */
      const struct menu_tile_pick *item;
      names = (const char**)calloc(tiles_marks.count, sizeof(*names));
      if (!names)
         goto fail;
      for (item = tiles_marks.first, i = 0; item; item = item->next)
         names[i++] = item->name;
      count = tiles_marks.count;
   }
   if (count)
      qsort((void*)names, count, sizeof(*names), menu_media_name_compare);
   for (i = 0; i < list->size; i++)
   {
      const char *name = list->list[i].path;
      if (!name || !*name || !menu_tiles_file_type(list->list[i].type))
         continue;
      if (count)
      {
         bool found = bsearch(&name, names, count, sizeof(*names),
               menu_media_name_compare) != NULL;
         if (found != paste)
            continue;
      }
      if (!(*tail = menu_tiles_pick(path, name, true)))
         goto fail;
      tail = &(*tail)->next;
      picked.count++;
   }
   if (!picked.count && !invert)
      goto fail;
   free(lines);
   free((void*)names);
   menu_tiles_clear_marks();
   tiles_marks = picked;
   tiles_dirty = true;
   return;

fail:
   free(lines);
   free((void*)names);
   menu_tiles_clear_set(&picked);
   menu_tiles_path_message(paste ? MSG_TILES_PASTE_FAILED : MSG_TILES_TRANSFER_FAILED);
}

static void menu_tiles_open_actions(const char *path)
{
   menu_tile_sort_t *panel = &tiles.sort;
   bool can_transfer = menu_tiles_can_transfer(path);
   bool can_select = can_transfer && !menu_dirwalk_pending() &&
         !menu_displaylist_filebrowser_pending();
   panel->open = true;
   panel->actions = 0;
   if (tiles_marks.count)
   {
      panel->item[panel->actions++] = MSG_TILES_COPY_SELECTED;
#ifdef MENU_TILES_NATIVE_MOVE
      if (menu_tiles_can_move(&tiles_marks))
         panel->item[panel->actions++] = MSG_TILES_CUT_SELECTED;
#endif
      if (can_select)
         panel->item[panel->actions++] = MSG_TILES_SELECT_CLIPBOARD;
      panel->item[panel->actions++] = MSG_TILES_COPY_SELECTED_FILENAMES;
      panel->item[panel->actions++] = MSG_TILES_COPY_SELECTED_PATHS;
      if (can_select)
      {
         panel->item[panel->actions++] = MSG_TILES_INVERT_SELECTION;
         panel->item[panel->actions++] = MSG_TILES_SELECT_ALL_FILES;
      }
      panel->item[panel->actions++] = MSG_TILES_CLEAR_SELECTION;
      panel->item[panel->actions++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
      panel->focus = 0;
      tiles_sort_start = menu_driver_get_current_time();
      return;
   }
   panel->item[panel->actions++] = MSG_OZONE_CONFIRM_OPEN;
   if (!config_get_ptr()->bools.menu_disable_info_button)
      panel->item[panel->actions++] = MENU_ENUM_LABEL_VALUE_INFORMATION;
   if (panel->available && !tiles_in_archive)
   {
      if (can_transfer)
      {
         if (menu_tiles_file_type(tiles_press_type))
         {
            panel->item[panel->actions++] = MSG_TILES_COPY_FILE;
#ifdef MENU_TILES_NATIVE_MOVE
            panel->item[panel->actions++] = MSG_TILES_CUT_FILE;
#endif
            panel->item[panel->actions++] = MSG_TILES_SELECT_FILES;
         }
         if (can_select)
            panel->item[panel->actions++] = MSG_TILES_SELECT_CLIPBOARD;
         if (tiles_clipboard.count)
         {
            panel->item[panel->actions++] = MSG_TILES_CLEAR_CLIPBOARD;
            if (tiles_press_type == FILE_TYPE_DIRECTORY ||
                  tiles_press_type == FILE_TYPE_PARENT_DIRECTORY)
               panel->item[panel->actions++] = tiles_file_cut
                     ? MSG_TILES_MOVE_INTO : MSG_TILES_PASTE_INTO;
            panel->item[panel->actions++] = tiles_file_cut
                  ? MSG_TILES_MOVE_FILE : MSG_TILES_PASTE_FILE;
            if (tiles_clipboard.count > 1)
               snprintf(tiles.paste_name, sizeof(tiles.paste_name),
                     msg_hash_to_str(MSG_TILES_SELECTED), tiles_clipboard.count);
            else
               strlcpy(tiles.paste_name, tiles_clipboard.first->name, sizeof(tiles.paste_name));
            tiles_dirty = true;
         }
      }
      panel->item[panel->actions++] = MSG_TILES_COPY_PATH;
      panel->item[panel->actions++] = MSG_TILES_PASTE_PATH;
   }
   panel->item[panel->actions++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
   panel->focus = 0;
   tiles_sort_start = menu_driver_get_current_time();
}

/* Files toggle in place. A folder opens the group actions so a tap
 * cannot silently discard the selection by changing directories. */
static void menu_tiles_toggle_mark(const char *path)
{
   if (menu_tiles_file_type(tiles_press_type))
      menu_tiles_transfer_action(MSG_TILES_SELECT_FILES, path);
   else
      menu_tiles_open_actions(path);
}

static bool tiles_drop_parent;

/* The drop panel is bound to both rows. A refreshed listing can
 * replace either row without changing its size or stack path. */
static bool menu_tiles_panel_valid(menu_rows_t *list, const char *path)
{
   if (tiles.sort.item[0] != MSG_TILES_COPY_TO)
      return menu_tiles_item_valid(list, path);
   if (!menu_tiles_press_valid(list, path, tiles_drag_index) ||
         tiles_drop_index >= list->size)
      return false;
   if (tiles_drop_parent)
      return list->list[tiles_drop_index].type == FILE_TYPE_PARENT_DIRECTORY;
   return list->list[tiles_drop_index].type == FILE_TYPE_DIRECTORY &&
         string_is_equal(list->list[tiles_drop_index].path,
            path_basename_nocompression(tiles_drop_dir));
}

static void menu_tiles_drop(menu_rows_t *list, const char *path, int hit)
{
   menu_tile_sort_t *panel = &tiles.sort;
   const char *folder;
   if (hit < 0 || !menu_tiles_can_transfer(path) ||
         !menu_tiles_press_valid(list, path, tiles_drag_index) ||
         tiles.start + hit >= list->size)
      return;
   tiles_drop_index = tiles.start + hit;
   folder = list->list[tiles_drop_index].path;
   if (!folder || !*folder)
      return;
   tiles_drop_parent = list->list[tiles_drop_index].type == FILE_TYPE_PARENT_DIRECTORY;
   if (!menu_tiles_folder_target(tiles_drop_dir, sizeof(tiles_drop_dir),
            path, list->list[tiles_drop_index].type, folder))
      return;
   if (!tiles_marks.count)
   {
      menu_tiles_clear_set(&tiles_single_drop);
      tiles_single_drop.first = menu_tiles_pick(path, tiles_press_name, true);
      if (!tiles_single_drop.first)
         return;
      tiles_single_drop.count = 1;
   }
   strlcpy(tiles.paste_name, folder, sizeof(tiles.paste_name));
   tiles_dirty = true;
   /* Keep the destination in view if the source scrolled away. */
   menu_tiles_select(tiles_drag_index >= tiles.start && tiles_drag_index - tiles.start < tiles.count
         ? tiles_drag_index : tiles_drop_index);
   panel->actions = 0;
   panel->item[panel->actions++] = MSG_TILES_COPY_TO;
#ifdef MENU_TILES_NATIVE_MOVE
   if (menu_tiles_can_move(tiles_marks.count ? &tiles_marks : &tiles_single_drop))
      panel->item[panel->actions++] = MSG_TILES_MOVE_TO;
#endif
   panel->item[panel->actions++] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
   panel->open = true;
   panel->focus = 0;
   tiles_sort_start = menu_driver_get_current_time();
}

bool menu_tiles_select_ready(void)
{
   return tiles_select_start && menu_driver_get_current_time() - tiles_select_start
         >= MENU_TILES_ACTION_HOLD_US;
}

/* A short Select opens Information on release. Consume a completed
 * hold even if a refresh replaced the tile while Select was down. */
bool menu_tiles_hold_select(bool down)
{
   menu_rows_t *list;
   const char *path;
   bool ready = !down && menu_tiles_select_ready();
   tiles_select_start = 0;
   if ((!down && !ready) || !tiles.grid || tiles.sort.open || tiles.header_focus ||
         tiles_press != -1 || !menu_tiles_context(&list, &path))
      return ready;
   if (down)
   {
      tiles_flick.distance = 0;
      if (menu_tiles_record_item(list, path, menu_state_get_ptr()->selection_ptr))
         tiles_select_start = menu_driver_get_current_time();
      return false;
   }
   if (menu_tiles_item_valid(list, path))
      menu_tiles_open_actions(path);
   return true;
}

static void menu_tiles_path_message(enum msg_hash_enums id)
{
   const char *msg = msg_hash_to_str(id);
   runloop_msg_queue_push(msg, strlen(msg), 1, 120, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, id == MSG_TILES_PATH_COPIED ||
         id == MSG_TILES_PATHS_COPIED || id == MSG_TILES_FILENAMES_COPIED ||
         id == MSG_TILES_READY_COPY || id == MSG_TILES_READY_MOVE ||
         id == MSG_TILES_READY_COPIES || id == MSG_TILES_READY_MOVES ||
         id == MSG_TILES_FILE_COPIED || id == MSG_TILES_FILE_MOVED
         ? MESSAGE_QUEUE_CATEGORY_INFO : MESSAGE_QUEUE_CATEGORY_ERROR);
}

/* Keep the internal file clipboard and marks independent of the text
 * offered to other applications. Each entry occupies exactly one line. */
static bool menu_tiles_copy_selected_text(bool names_only)
{
   const struct menu_tile_pick *item;
   size_t size = 0;
   char *text, *out;
   for (item = tiles_marks.first; item; item = item->next)
   {
      const char *value = names_only ? item->name : item->path;
      size_t len = strlen(value);
      if (len >= SIZE_MAX - size || strpbrk(value, "\r\n"))
         return false;
      size += len + 1;
   }
   if (!size || !(text = (char*)malloc(size)))
      return false;
   out = text;
   for (item = tiles_marks.first; item; item = item->next)
   {
      const char *value = names_only ? item->name : item->path;
      size_t len = strlen(value);
      memcpy(out, value, len);
      out += len;
      *out++ = item->next ? '\n' : '\0';
   }
   if (frontend_clipboard_take_text(text))
      return true;
   free(text);
   return false;
}

static bool menu_tiles_copy_path(const char *dir)
{
   char *target = (char*)malloc(PATH_MAX_LENGTH);
   if (!target)
      return false;
   if (strlen(dir) >= PATH_MAX_LENGTH)
      *target = 0;
   else if (tiles_press_type == FILE_TYPE_PARENT_DIRECTORY)
      fill_pathname_parent_dir(target, dir, PATH_MAX_LENGTH);
   else if (fill_pathname_join(target, dir, tiles_press_name,
            PATH_MAX_LENGTH) >= PATH_MAX_LENGTH)
      *target = 0;
   if (path_is_absolute(target) && frontend_clipboard_take_text(target))
      return true;
   free(target);
   return false;
}

/* A pasted file is a selection request, never a request to run content.
 * Bind the name to the destination stack entry across directory previews. */
static bool menu_tiles_paste_path(void)
{
   struct menu_state *st = menu_state_get_ptr();
   uintptr_t origin = tiles_path;
   menu_rows_t *list, *stack;
   const char *path, *label;
   char *name = NULL;
   char *target = frontend_clipboard_get_file();
   int flags;
   if (!target)
   {
      target = (char*)malloc(PATH_MAX_LENGTH);
      if (!target || !menu_driver_read_clipboard_path(target))
         goto fail;
   }
   /* Clipboard backends can pump events. Reacquire the browser. */
   if (!menu_tiles_context(&list, &path) || origin != (uintptr_t)path ||
         !menu_tiles_item_valid(list, path) || !path_is_absolute(target) ||
         strlen(target) >= PATH_MAX_LENGTH)
      goto fail;
   flags = path_stat(target);
   if (!(flags & RETRO_VFS_STAT_IS_VALID))
      goto fail;
   if (!(flags & RETRO_VFS_STAT_IS_DIRECTORY))
   {
      name = strdup(path_basename_nocompression(target));
      if (!name || !*name)
         goto fail;
      path_basedir(target);
   }
   stack = MENU_LIST_GET(st->entries.list, 0);
   label = stack->list[stack->size-1].label;
   if (generic_action_ok_displaylist_push(NULL, target, label, FILE_TYPE_DIRECTORY,
            st->selection_ptr, 0, ACTION_OK_DL_CONTENT_LIST) != 0)
      goto fail;
   if (name)
   {
      stack = MENU_LIST_GET(st->entries.list, 0);
      menu_tiles_forget_sort_name();
      tiles_sort_name = name;
      tiles_paste_dir = (uintptr_t)stack->list[stack->size-1].path;
   }
   free(target);
   return true;

fail:
   free(target);
   free(name);
   return false;
}

static int menu_tiles_item_action(enum menu_action action)
{
   menu_tile_sort_t *panel = &tiles.sort;
   menu_rows_t *list;
   const char *path;
   struct menu_row_view entry;
   char action_label[MENU_LABEL_MAX_LENGTH];
   char action_path[NAME_MAX_LENGTH];
   size_t index = menu_state_get_ptr()->selection_ptr;
   unsigned count = panel->actions;
   tiles_press = -1;
   if (action == MENU_ACTION_UP)
      panel->focus = (panel->focus + count-1) % count;
   else if (action == MENU_ACTION_DOWN)
      panel->focus = (panel->focus+1) % count;
   else if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK ||
         action == MENU_ACTION_SELECT)
   {
      panel->open = false;
      panel->actions = 0;
      if (action == MENU_ACTION_CANCEL || panel->focus == count-1 ||
            !menu_tiles_context(&list, &path) || !menu_tiles_panel_valid(list, path))
         return 0;
      if (panel->item[panel->focus] == MSG_TILES_SELECT_CLIPBOARD ||
            panel->item[panel->focus] == MSG_TILES_SELECT_ALL_FILES ||
            panel->item[panel->focus] == MSG_TILES_INVERT_SELECTION)
      {
         menu_tiles_bulk_select(list, path, panel->item[panel->focus]);
         return 0;
      }
      if (menu_tiles_transfer_action(panel->item[panel->focus], path))
         return 0;
      if (panel->item[panel->focus] == MSG_TILES_COPY_SELECTED_PATHS ||
            panel->item[panel->focus] == MSG_TILES_COPY_SELECTED_FILENAMES)
      {
         bool names_only = panel->item[panel->focus] == MSG_TILES_COPY_SELECTED_FILENAMES;
         menu_tiles_path_message(menu_tiles_copy_selected_text(names_only)
               ? (names_only ? MSG_TILES_FILENAMES_COPIED : MSG_TILES_PATHS_COPIED)
               : MSG_TILES_COPY_FAILED);
         return 0;
      }
      if (panel->item[panel->focus] == MSG_TILES_COPY_PATH)
      {
         menu_tiles_path_message(menu_tiles_copy_path(path)
               ? MSG_TILES_PATH_COPIED : MSG_TILES_COPY_FAILED);
         return 0;
      }
      if (panel->item[panel->focus] == MSG_TILES_PASTE_PATH)
      {
         if (!menu_tiles_paste_path())
            menu_tiles_path_message(MSG_TILES_PASTE_FAILED);
         return 0;
      }
      MENU_ENTRY_INITIALIZE(entry);
      entry.path_buffer = action_path;
      entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
      menu_entry_get(&entry, 0, index, NULL, true);
      menu_entry_keep_label(&entry, action_label);
      return menu_entry_action(&entry, index, panel->focus ? MENU_ACTION_INFO : MENU_ACTION_OK);
   }
   return 0;
}

bool menu_tiles_sort_action(enum menu_action action)
{
   menu_tile_sort_t *sort = &tiles.sort;
   menu_rows_t *list;
   const char *path;
   settings_t *settings;
   struct menu_state *st;
   if (action != MENU_ACTION_NOOP)
      tiles_flick.distance = 0;
   if (sort->open && sort->actions)
   {
      menu_tiles_item_action(action);
      return true;
   }
   /* New navigation during a deferred sort takes priority. */
   if (tiles_sort_name && action != MENU_ACTION_NOOP)
      menu_tiles_forget_sort_name();
   if (!tiles.available || !sort->available ||
         (!sort->open && action != MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY
                      && action != MENU_ACTION_CYCLE_THUMBNAIL_SECONDARY))
      return false;
   if (!menu_tiles_context(&list,&path) || (uintptr_t)path != tiles_path
         || !menu_tiles_can_sort(list, path))
      return false;
   tiles_press = -1;
   if (!sort->open)
   {
      tiles.header_focus = 0;
      sort->open = true;
      tiles_density_start = 0;
      sort->focus = sort->key;
      tiles_sort_start = menu_driver_get_current_time();
      return true;
   }
   switch (action)
   {
      case MENU_ACTION_UP:
         sort->focus = sort->focus ? sort->focus-1 : MENU_TILES_SORT_ROWS+tiles.grid-1u;
         return true;
      case MENU_ACTION_DOWN:
         sort->focus = (sort->focus+1) % (MENU_TILES_SORT_ROWS+tiles.grid);
         return true;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         if (sort->focus != MENU_TILES_SORT_ROWS)
            return true;
         break;
      case MENU_ACTION_CANCEL:
         sort->open = false;
         return true;
      case MENU_ACTION_SELECT:
      case MENU_ACTION_OK:
         break;
      default:
         return true;
   }
   if (tiles.grid && sort->focus == MENU_TILES_SORT_ROWS)
   {
      unsigned delta = action == MENU_ACTION_LEFT ? MENU_TILE_DENSITY_LAST-1 : 1;
      menu_tiles_set_density((sort->density + delta) % MENU_TILE_DENSITY_LAST);
      return true;
   }
   settings = config_get_ptr();
   /* Keep the toggle visible while the directory is reordered. */
   sort->open = sort->focus == MENU_BROWSER_SORT_LAST &&
         settings->bools.menu_materialui_switch_icons &&
         string_is_equal(menu_state_get_ptr()->driver_ctx->ident, "glui");
   if (sort->focus == MENU_BROWSER_SORT_LAST)
      settings->bools.menu_file_browser_descending = !sort->descending;
   else if (sort->focus != sort->key)
      settings->uints.menu_file_browser_sort = sort->focus;
   else
      return true;
   settings->flags |= SETTINGS_FLG_MODIFIED;
   st = menu_state_get_ptr();
   st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
   tiles_column_offset = 0;
   if (st->selection_ptr < list->size)
   {
      const struct menu_row *item = &list->list[st->selection_ptr];
      if (item->path && item->type != FILE_TYPE_PARENT_DIRECTORY)
      {
         tiles_sort_name = strdup(item->path);
         tiles_sort_type = item->type;
      }
   }
   return true;
}

static int menu_tiles_header_action(struct menu_state *st, const char *path, int hit);

bool menu_tiles_action(enum menu_action action)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *list;
   const char *path;
   size_t i = st->selection_ptr, step = tiles.columns;
   if (!tiles.available || action == MENU_ACTION_NOOP
         || (!tiles.grid && action != MENU_ACTION_START && !tiles.header_focus
            && action != MENU_ACTION_RIGHT)
         || !menu_tiles_context(&list, &path) || i >= list->size)
      return false;
   tiles_flick.distance = tiles.pull = 0;
   if (action == MENU_ACTION_SCROLL_UP || action == MENU_ACTION_SCROLL_DOWN ||
         action == MENU_ACTION_UP || action == MENU_ACTION_DOWN ||
         action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      tiles.offset = 0;
   tiles_header_mouse = false;
   /* MaterialUI places Sort and View to the right of the file list.
    * Keep the file selected while the D-pad moves between them. */
   if (!tiles.grid)
   {
      int focus = tiles.header_focus;
      tiles.header_focus = 0;
      if (action != MENU_ACTION_START)
      {
         if (!st->driver_ctx || !string_is_equal(st->driver_ctx->ident, "glui")
               || (uintptr_t)path != tiles_path || tiles.sort.open)
            return false;
         if (action == MENU_ACTION_RIGHT)
         {
            tiles.header_focus = !focus && tiles.sort.available
                  ? MENU_TILES_SORT_BUTTON : -2;
            return true;
         }
         if (!focus)
            return false;
         if (action == MENU_ACTION_LEFT && focus == -2 && tiles.sort.available)
            tiles.header_focus = MENU_TILES_SORT_BUTTON;
         else if (action == MENU_ACTION_OK)
            menu_tiles_header_action(st, path, focus);
         else if (action != MENU_ACTION_LEFT && action != MENU_ACTION_CANCEL
               && action != MENU_ACTION_UP && action != MENU_ACTION_DOWN)
            return false;
         return true;
      }
   }
   if (tiles_marks.count && action == MENU_ACTION_CANCEL)
   {
      menu_tiles_clear_marks();
      return true;
   }
   if (tiles_marks.count && !tiles.header_focus && action == MENU_ACTION_OK)
   {
      if (menu_tiles_record_item(list, path, i))
         menu_tiles_toggle_mark(path);
      return true;
   }
   /* Up from the first row transfers focus without moving selection.
    * Traverse only controls present in this layout, in screen order. */
   if (tiles.grid && tiles.header_focus)
   {
      int focus = tiles.header_focus;
      tiles.header_focus = 0;
      if (action == MENU_ACTION_DOWN || action == MENU_ACTION_CANCEL)
         return true;
      if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT)
      {
         int buttons[TILE_BUTTONS], n = 0, j;
         buttons[n++] = -3;
         if (tiles.search_depth)
            buttons[n++] = MENU_TILES_CLEAR_BUTTON;
         for (j = 0; j+1 < tile_bar.count; j++)
            buttons[n++] = TILE_PATH_HIT-j;
         if (tiles.search_button)
            buttons[n++] = MENU_TILES_SEARCH_BUTTON;
         if (tiles.sort.available)
            buttons[n++] = MENU_TILES_SORT_BUTTON;
         buttons[n++] = -2;
         for (j = 0; j < n && buttons[j] != focus; j++)
            ;
         tiles.header_focus = buttons[(j + (action == MENU_ACTION_LEFT ? n-1 : 1)) % n];
         return true;
      }
      if (action == MENU_ACTION_UP)
      {
         tiles.header_focus = focus;
         return true;
      }
      if (action == MENU_ACTION_OK)
      {
         if ((uintptr_t)path == tiles_path)
         {
            /* The ellipsis only pages the trail. Keep the D-pad on it
             * so Right reaches the newly revealed ancestor. */
            if (focus == TILE_PATH_HIT && tile_bar.count > 1 && !tile_bar.part[0].end)
               tiles.header_focus = focus;
            menu_tiles_header_action(st, path, focus);
         }
         return true;
      }
   }
   if (action == MENU_ACTION_START)
   {
      settings_t *settings = config_get_ptr();
      settings->uints.menu_file_browser_view =
            settings->uints.menu_file_browser_view == MENU_FILE_BROWSER_VIEW_TILES
            ? MENU_FILE_BROWSER_VIEW_LIST : MENU_FILE_BROWSER_VIEW_TILES;
      settings->flags |= SETTINGS_FLG_MODIFIED;
      if (settings->uints.menu_materialui_transition_animation != MATERIALUI_TRANSITION_ANIM_NONE
            && string_is_equal(st->driver_ctx->ident, "glui"))
      {
         tiles_switch_start = menu_driver_get_current_time();
         tiles_switch_path = (uintptr_t)path;
      }
      tiles_press = -1;
      return true;
   }
   if (!tiles.grid) return false;
   /* Remember the missing columns when Down lands on a short final
    * row. Repeated Down at the edge must not lose the return column. */
   if (action != MENU_ACTION_DOWN && action != MENU_ACTION_UP)
      tiles_column_offset = 0;
   switch (action)
   {
      case MENU_ACTION_LEFT: if (i) i--; break;
      case MENU_ACTION_RIGHT: if (i+1 < list->size) i++; break;
      case MENU_ACTION_UP:
         if (i < step)
         {
            tiles.header_focus = i ? -2 : -3;
            return true;
         }
         i = i - step + (i == list->size - 1 ? tiles_column_offset : 0);
         tiles_column_offset = 0;
         break;
      case MENU_ACTION_DOWN:
         if (i / step < (list->size-1) / step)
         {
            size_t next = MIN(i + step, list->size-1);
            tiles_column_offset = i + step - next;
            i = next;
         }
         break;
      case MENU_ACTION_SCROLL_UP:
         tiles_first_row = tiles_first_row > tiles.rows ? tiles_first_row - tiles.rows : 0;
         i = i > step*tiles.rows ? i-step*tiles.rows : 0;
         break;
      case MENU_ACTION_SCROLL_DOWN:
         tiles_first_row = MIN(tiles_first_row + tiles.rows, menu_tiles_last_start(&tiles));
         i = MIN(i+step*tiles.rows, list->size-1);
         break;
      default: return false;
   }
   /* Only directional input moves the highlight. Keep logical selection
    * immediate and use cell units so drawing and hit testing stay separate. */
   if (i != st->selection_ptr)
   {
      size_t from = st->selection_ptr;
      tiles_focus.start = 0;
      if (action != MENU_ACTION_SCROLL_UP && action != MENU_ACTION_SCROLL_DOWN
            && from == tiles.selected && (from / step == i / step || from % step == i % step)
            && config_get_ptr()->uints.menu_materialui_transition_animation != MATERIALUI_TRANSITION_ANIM_NONE
            && string_is_equal(st->driver_ctx->ident, "glui"))
      {
         tiles_focus.dx = (int)(from % step) - (int)(i % step);
         tiles_focus.dy = (int)(from / step) - (int)(i / step);
         /* Reverse from the displayed position on quick direction changes. */
         if (tiles_focus.dx * tiles.focus_dx < 0)
            tiles_focus.dx += tiles.focus_dx;
         if (tiles_focus.dy * tiles.focus_dy < 0)
            tiles_focus.dy += tiles.focus_dy;
         tiles_focus.target = i;
         tiles_focus.start = menu_driver_get_current_time();
      }
   }
   menu_tiles_select(i);
   return true;
}

static int menu_tiles_jump(struct menu_state *st, const char *path, int index)
{
   menu_rows_t *stack = MENU_LIST_GET(st->entries.list,0);
   const char *label = stack->list[stack->size-1].label;
   size_t i, end = tile_bar.part[index].end;
   char target[PATH_MAX_LENGTH];
   if (!end)
   {
      tile_bar_skip = tile_bar_next;
      tile_bar.width = -1;
      return 0;
   }
   if (end >= sizeof(target) || end >= strlen(path))
      return 0;
   memcpy(target,path,end);
   target[end] = '\0';
   /* Reuse the saved cursor for visited directories. Pop intermediate
    * levels silently and refresh only the final destination. */
   for (i = stack->size-1; i > 1; i--)
   {
      const struct menu_row *item = &stack->list[i-1];
      size_t len;
      if (!item->path || !string_is_equal(item->label,label))
         break;
      len = strlen(item->path);
      while (len > end && PATH_CHAR_IS_SLASH(item->path[len-1]))
         len--;
      if (len == end && !memcmp(item->path,target,end))
      {
         while (stack->size > i)
            menu_entries_pop_stack(&st->selection_ptr,0,stack->size == i+1);
         return 0;
      }
   }
   return generic_action_ok_displaylist_push(NULL,target,label,FILE_TYPE_DIRECTORY,
         st->selection_ptr,0,ACTION_OK_DL_CONTENT_LIST);
}

/* Share the visible header actions between pointer and D-pad input. */
static int menu_tiles_header_action(struct menu_state *st, const char *path, int hit)
{
   struct menu_row_view entry;
   char action_label[MENU_LABEL_MAX_LENGTH];
   char action_path[NAME_MAX_LENGTH];
   if (hit <= TILE_PATH_HIT)
   {
      int index = TILE_PATH_HIT-hit;
      return index+1 < tile_bar.count ? menu_tiles_jump(st, path, index) : 0;
   }
   if (hit == MENU_TILES_SORT_BUTTON)
   {
      menu_tiles_sort_action(MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY);
      return 0;
   }
   if (hit == -2)
   {
      menu_tiles_action(MENU_ACTION_START);
      return 0;
   }
   if (hit == MENU_TILES_SEARCH_BUTTON)
      return menu_input_dialog_start_search() ? 0 : -1;
   if (hit == MENU_TILES_CLEAR_BUTTON)
   {
      const menu_search_terms_t *terms = menu_entries_search_get_terms();
      if ((uintptr_t)path != tiles_path || !terms || !terms->size
            || terms->size != tiles.search_depth)
         return 0;
   }
   else if (hit != -3)
      return 0;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = action_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, st->selection_ptr, NULL, true);
   menu_entry_keep_label(&entry, action_label);
   return menu_entry_action(&entry, st->selection_ptr, MENU_ACTION_CANCEL);
}

/* Include the distance travelled before crossing the drag threshold. */
static void menu_tiles_drag(int y)
{
   retro_time_t now = menu_driver_get_current_time();
   retro_time_t elapsed = now - tiles_flick.last_move;
   int delta = tiles_y - y;
   if (!delta || !tiles.height)
      return;
   tiles_y = y;
   tiles_scrolled = true;
   tiles.header_focus = 0;
   if (elapsed > 0 && elapsed < MENU_TILES_FLICK_TIMEOUT_US)
   {
      float speed = (float)delta * 1000000.0f / elapsed;
      /* Blend only the last two samples. Recursively averaging the
       * velocity can launch a glide after the finger has slowed down. */
      /* A single pixel of lift jitter can oppose a sustained flick.
       * Keep the signed sample so a second correction still brakes it. */
      tiles_flick.sustained = tiles_flick.velocity != 0.0f &&
            (tiles_flick.last_speed * speed > 0 ||
             (tiles_flick.sustained && abs(delta) == 1));
      tiles_flick.velocity = tiles_flick.sustained
            ? 0.6f * speed + 0.4f * tiles_flick.last_speed : speed;
      tiles_flick.last_speed = speed;
   }
   else
   {
      tiles_flick.sustained = false;
      tiles_flick.velocity = 0;
   }
   tiles_flick.last_move = now;
   if (menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN &&
         menu_tiles_last_start(&tiles))
   {
      int limit = (VIDEO_SCALE_H(tiles.dims) - tiles.header) / 4;
      int64_t target;
      /* Resist outward motion only. On reversal, unwind the visible
       * stretch one pixel per pixel, including across the boundary. */
      if ((delta > 0 && tiles_edge.raw < 0) || (delta < 0 && tiles_edge.raw > 0))
      {
         delta += tiles.pull;
         if ((tiles.pull < 0 && delta < 0) || (tiles.pull > 0 && delta > 0))
         {
            tiles.pull = delta;
            tiles_edge.raw = (int)(delta / MENU_TILES_RESISTANCE);
            tiles_flick.velocity = 0;
            return;
         }
         tiles_edge.raw = 0;
      }
      target = menu_tiles_content_position() + tiles_edge.raw + delta;
      if (!menu_tiles_scroll_pixels(tiles_edge.raw + delta))
         tiles_flick.velocity = 0;
      /* Accumulate outward motion before rounding to whole pixels. */
      tiles_edge.raw = (int)(target - menu_tiles_content_position());
      tiles.pull = (int)(tiles_edge.raw * MENU_TILES_RESISTANCE);
      tiles.pull = MAX(-limit, MIN(limit, tiles.pull));
   }
   else if (!menu_tiles_scroll_pixels(delta))
      tiles_flick.velocity = 0;
}

static void menu_tiles_remember_open(const char *path, int x, int y,
      enum menu_tile_open_kind kind)
{
   tiles_last_open.path   = (uintptr_t)path;
   tiles_last_open.device = menu_state_get_ptr()->input_state.pointer.type;
   tiles_last_open.x      = x;
   tiles_last_open.y      = y;
   tiles_last_open.until  = menu_driver_get_current_time() + 250000;
   tiles_last_open.kind = kind;
}

static bool menu_tiles_handle_pointer(int x, int y, unsigned dims, bool down,
      enum menu_input_pointer_gesture gesture, int *result, bool moving)
{
   struct menu_state *st = menu_state_get_ptr();
   int hit, pressed = tiles_press;
   bool caught = false;
   menu_rows_t *list;
   const char *path;
   struct menu_row_view entry;
   char action_label[MENU_LABEL_MAX_LENGTH];
   char action_path[NAME_MAX_LENGTH];
   if (!tiles.available || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || !menu_tiles_context(&list, &path))
      return false;
   /* Pointer dispatch precedes layout. A resize on the release frame
    * can leave old cells under new coordinates. Compare the UI layer,
    * since a software menu's pointer framebuffer may not resize. */
   tiles_new_press_dims = 0;
   if (tiles.grid && tiles.dims != video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU))
   {
      /* A release belongs to the old layout. A fresh press belongs
       * to the new one, whose cells are built later this frame. */
      if (down)
         tiles_new_press_dims = video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);
      tiles_press = -1;
      *result = 0;
      return true;
   }
   x = x * VIDEO_SCALE_W(tiles.dims) / VIDEO_SCALE_W(dims);
   y = y * VIDEO_SCALE_H(tiles.dims) / VIDEO_SCALE_H(dims);
   hit = menu_tiles_hit(x, y);
   if (down)
   {
      tiles_select_start = 0;
      /* A press on a moving cell brakes the grid. It may start a
       * new drag, but releasing it cannot open the cell underneath. */
      caught = moving && hit >= -1 &&
            y >= (int)tiles.header &&
            st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN;
      if (caught)
         hit = -1;
      if (hit != -1 || st->input_state.pointer.type != MENU_POINTER_TOUCHSCREEN)
         tiles.pull = 0;
      tiles_edge.raw = (int)(tiles.pull / MENU_TILES_RESISTANCE);
      tiles_edge.start = 0;
      tiles_flick.distance = 0;
      tiles_flick.velocity = 0;
      tiles_flick.sustained = false;
      tiles_flick.last_move = menu_driver_get_current_time();
   }
   /* A double click or tap on a folder should only open it once.
    * Treat the second press as empty space so it can still scroll. */
   if (down && tiles_last_open.until)
   {
      int radius = (int)tiles.header / 2;
      if (st->input_state.pointer.type == tiles_last_open.device &&
            menu_driver_get_current_time() < tiles_last_open.until &&
            abs(x - tiles_last_open.x) <= radius && abs(y - tiles_last_open.y) <= radius)
      {
         /* A repeat after a panel closes or the view changes can
          * activate the control underneath. Consume both halves of that press. */
         if (((tiles_last_open.kind == TILE_SWITCH_VIEW && !tiles.grid) ||
               (tiles_last_open.kind == TILE_CLOSE_SORT && tiles.grid && !tiles.sort.open)) &&
               (uintptr_t)path == tiles_last_open.path)
            hit = MENU_TILES_CONTROL_REPEAT;
         else if (tiles_last_open.kind == TILE_OPEN_FOLDER && tiles.grid && hit >= 0 &&
               (uintptr_t)path != tiles_last_open.path)
            hit = -1;
      }
      tiles_last_open.until = 0;
   }
   if (down)
      tiles.header_focus = 0;
   if (down && tiles_sort_name)
      menu_tiles_forget_sort_name();
   if (!down && pressed >= 0 && tiles.dragging_file)
   {
      tiles_press = -1;
      tiles.dragging_file = false;
      menu_tiles_drop(list, path, hit);
      *result = 0;
      return true;
   }
   tiles_press = down ? hit : -1;
   if ((down ? hit : pressed) == MENU_TILES_CONTROL_REPEAT)
   {
      *result = 0;
      return true;
   }
   if (down)
   {
      tiles_press_x = x;
      tiles.dragging_file = false;
      tiles_file_armed = false;
      /* A caught grid already owns the touch. Follow fine adjustments
       * immediately without waiting for another tap-to-drag threshold. */
      tiles_sideways = false;
      tiles_scrolled = caught;
      tiles_drag_active = caught || st->input_state.pointer.type != MENU_POINTER_TOUCHSCREEN;
   }
   else if (tiles.grid && (pressed >= 0 || pressed == MENU_TILES_EMPTY_PRESS)
         && (tiles_scrolled || (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
            || abs(y-tiles_y) > (int)tiles.height/2))
   {
      retro_time_t now = menu_driver_get_current_time();
      *result = 0;
      if (tiles_drag_active && !tiles_scrolled && abs(y-tiles_y) >= abs(x-tiles_press_x))
         menu_tiles_drag(y);
      /* Some drivers report the press coordinates on release. Use the
       * final tracked motion, never an artificial jump back to origin. */
      /* A small correction alone must not launch another flick. */
      if (tiles_drag_active && tiles_scrolled &&
            (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED) &&
            st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN &&
            now - tiles_flick.last_move < MENU_TILES_FLICK_TIMEOUT_US &&
            /* Auto and manual density change row height. Use the short
             * edge so the same motion launches a glide after rotation. */
            fabsf(tiles_flick.velocity) >
                  0.4f * MIN(VIDEO_SCALE_W(tiles.dims), VIDEO_SCALE_H(tiles.dims)) &&
            /* A drag can accelerate after the swipe timeout. Require
             * two recent moves in one direction or a matching swipe. */
            (tiles_flick.sustained ||
             (tiles_flick.velocity > 0 && gesture == MENU_INPUT_GESTURE_SWIPE_UP) ||
             (tiles_flick.velocity < 0 && gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)))
      {
         int limit = 4 * (int)tiles.height;
         tiles_flick.distance = (int)MAX(-limit, MIN(limit, tiles_flick.velocity * 0.18f));
         tiles_flick.moved = 0;
         tiles_flick.start = now;
      }
      return true;
   }
   /* Long presses show actions for entries only. A hold over a
    * header or sort control must not navigate or change settings. */
   if (tiles.grid && !down && pressed < 0 && gesture == MENU_INPUT_GESTURE_LONG_PRESS)
   {
      *result = 0;
      return true;
   }
   if (tiles.grid && (down ? hit : pressed) == MENU_TILES_SCROLLBAR)
   {
      *result = 0;
      if (down)
      {
         tiles_scrolled = tiles_drag_active;
         menu_tiles_drag_thumb(y, true);
      }
      else if (!tiles_drag_active &&
            st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN &&
            !(st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
         menu_tiles_drag_thumb(tiles_y, false);
      return true;
   }
   if (hit <= TILE_PATH_HIT || (!down && pressed <= TILE_PATH_HIT))
   {
      *result = 0;
      if (!down && hit == pressed && (uintptr_t)path == tiles_path &&
            !(st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
         *result = menu_tiles_jump(st,path,TILE_PATH_HIT-hit);
      return true;
   }
   if (tiles.sort.open || hit == MENU_TILES_SORT_BUTTON ||
         (!down && pressed == MENU_TILES_SORT_BUTTON))
   {
      *result = 0;
      if (down || pressed != hit || (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
         return true;
      if (!tiles.sort.open)
         return menu_tiles_sort_action(MENU_ACTION_CYCLE_THUMBNAIL_PRIMARY);
      if (tiles.sort.actions)
      {
         if (hit <= MENU_TILES_SORT_FIRST)
            tiles.sort.focus = MENU_TILES_SORT_FIRST-hit;
         menu_tiles_remember_open(path, x, y, tiles.sort.focus == 0 &&
               tiles.sort.item[0] == MSG_OZONE_CONFIRM_OPEN &&
               hit <= MENU_TILES_SORT_FIRST ? TILE_OPEN_FOLDER : TILE_CLOSE_SORT);
         *result = menu_tiles_item_action(hit <= MENU_TILES_SORT_FIRST
               ? MENU_ACTION_OK : MENU_ACTION_CANCEL);
         return true;
      }
      if (hit == MENU_TILES_DENSITY_LABEL)
         return true;
      if (tiles.grid && hit <= MENU_TILES_DENSITY_FIRST &&
            hit > MENU_TILES_DENSITY_FIRST - MENU_TILE_DENSITY_LAST)
      {
         unsigned segment = MENU_TILES_DENSITY_FIRST-hit;
         menu_tiles_set_density(segment ? segment - 1 : MENU_TILE_DENSITY_AUTO);
         return true;
      }
      if (hit <= MENU_TILES_SORT_FIRST)
      {
         tiles.sort.focus = MENU_TILES_SORT_FIRST-hit;
         menu_tiles_sort_action(MENU_ACTION_OK);
      }
      else
         tiles.sort.open = false;
      if (tiles.grid && !tiles.sort.open)
         menu_tiles_remember_open(path, x, y, TILE_CLOSE_SORT);
      return true;
   }
   if (!tiles.grid && hit != -2 && (down || pressed != -2)) return false;
   *result = 0;
   if (down)
   {
      /* A refresh can replace a row without changing the folder or
       * list size. Copy the full name before the list releases it. */
      if (hit >= 0 && !menu_tiles_record_item(list, path, tiles.start + hit))
         tiles_press = MENU_TILES_EMPTY_PRESS;
      /* Empty cells can start a scroll, but never activate an entry. */
      if (tiles.grid && hit == -1 && y >= (int)tiles.header)
         tiles_press = MENU_TILES_EMPTY_PRESS;
      tiles_y = y;
      return true;
   }
   /* A drag may finish inside the same wide tile it started on. */
   if (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
      return true;
   if (pressed != hit || hit == -1) return true;
   if (hit == -2)
   {
      bool changed = menu_tiles_action(MENU_ACTION_START);
      if (changed && tiles.grid)
         menu_tiles_remember_open(path, x, y, TILE_SWITCH_VIEW);
      return changed;
   }
   if (hit < 0)
   {
      *result = menu_tiles_header_action(st, path, hit);
      return true;
   }
   {
      size_t index = tiles.start + hit;
      if (!menu_tiles_press_valid(list, path, index))
         return true;
      menu_tiles_select(index);
      if (gesture == MENU_INPUT_GESTURE_LONG_PRESS)
      {
         if (st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN)
            menu_tiles_open_actions(path);
         return true;
      }
      if (tiles_marks.count)
      {
         menu_tiles_toggle_mark(path);
         return true;
      }
      if (tiles_press_type == FILE_TYPE_DIRECTORY ||
            tiles_press_type == FILE_TYPE_PARENT_DIRECTORY)
      {
         menu_tiles_remember_open(path, x, y, TILE_OPEN_FOLDER);
      }
   }
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = action_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, st->selection_ptr, NULL, true);
   menu_entry_keep_label(&entry, action_label);
   *result = menu_entry_action(&entry, st->selection_ptr, MENU_ACTION_OK);
   return true;
}

/* The mouse cancel edge belongs to a tile only when the pointer hits
 * one. Dismiss an open panel before Back can leave its directory. */
bool menu_tiles_right_click(unsigned pos, unsigned dims)
{
   menu_rows_t *list;
   const char *path;
   int x = VIDEO_POS_X(pos), y = VIDEO_POS_Y(pos);
   int hit;
   if (!menu_tiles_grid_active())
      return false;
   if (tiles.sort.open)
      return menu_tiles_sort_action(MENU_ACTION_CANCEL);
   if (tiles_press != -1 ||
         (unsigned)x >= VIDEO_SCALE_W(dims) || (unsigned)y >= VIDEO_SCALE_H(dims) ||
         !menu_tiles_context(&list, &path))
      return false;
   if (tiles.dims != video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU))
      return true;
   hit = menu_tiles_hit(x * VIDEO_SCALE_W(tiles.dims) / VIDEO_SCALE_W(dims),
         y * VIDEO_SCALE_H(tiles.dims) / VIDEO_SCALE_H(dims));
   if (hit < 0)
      return false;
   if (menu_tiles_record_item(list, path, tiles.start + hit))
   {
      tiles_select_start = 0;
      tiles_flick.distance = 0;
      tiles.header_focus = 0;
      menu_tiles_forget_sort_name();
      menu_tiles_select(tiles.start + hit);
      menu_tiles_open_actions(path);
   }
   return true;
}

bool menu_tiles_pointer(int x, int y, unsigned dims, bool down,
      enum menu_input_pointer_gesture gesture, int *result)
{
   if (menu_quick_active())
      return quick_pointer(x,y,dims,down,gesture,result);
   return menu_tiles_handle_pointer(x, y, dims, down, gesture, result,
         tiles_flick.distance || tiles.pull);
}

static void menu_tiles_set_range(void)
{
   unsigned count;
   tiles_first_row = MIN(tiles_first_row, menu_tiles_last_start(&tiles));
   if (tiles_first_row == menu_tiles_last_start(&tiles))
      tiles.offset = 0;
   tiles.start = tiles_first_row * tiles.columns;
   count = (unsigned)MIN(tiles.total - tiles.start,
         (tiles.rows + (tiles.offset != 0)) * tiles.columns);
   if (count != tiles.count)
      tiles_dirty = true;
   tiles.count = count;
}

bool menu_tiles_update(struct menu_media_controls *media, unsigned dims, bool fullscreen, bool blocked,
      gfx_thumbnail_t *primary, gfx_thumbnail_t *secondary)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *list;
   const char *path;
   unsigned w = VIDEO_SCALE_W(dims), h = VIDEO_SCALE_H(dims);
   unsigned i, header, unit, capacity, requests = 0;
   unsigned folders[2], folder_count = 0;
   bool attempted = false;
   int pinch_target = tiles_pinch_target;
   unsigned new_press_dims = tiles_new_press_dims;
   bool new_pair = tiles_pending_pinch.dims == dims && dims;
   /* Reflow stops motion before we can hit-test a deferred press.
    * Keep its braking intent without carrying over the old offsets. */
   bool was_moving = tiles_flick.distance || tiles.pull;
   unsigned old_rows = tiles.rows, old_height = tiles.height;
   unsigned old_row = 0;
   uintptr_t previous_path = tiles.grid ? tiles_path : tiles_return_path;
   size_t start;
   settings_t *settings;
   int restored_offset = 0;
   bool changed, restore, resized, same_grid, grid, reuse_posters;
   const menu_search_terms_t *search;
   unsigned search_depth;
   bool search_button, keep_press, remote;
   tiles_pinch_target = -1;
   tiles_new_press_dims = 0;
   tiles_pending_pinch.dims = 0;
   /* Rotation also cancels the entire touch, including replacements. */
   if (!st->input_state.select_inhibit &&
         !(st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED))
      tiles_wait_for_lift = false;
   else if (tiles.grid && tiles.dims != dims && !new_press_dims && !new_pair &&
         st->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN)
      tiles_wait_for_lift = true;
   /* A nested settings picker can use Tiles. At the viewer's original
    * depth the driver must run settings_iterate() to restore the viewer
    * before its browser can take over the frame. */
   blocked = blocked || fullscreen || (media->settings_open &&
         (!MENU_LIST_GET(st->entries.list, 0) || MENU_LIST_GET_STACK_SIZE(st->entries.list, 0)
          <= media->settings_depth));
   if (quick_update(st, dims, blocked, false))
   {
#if defined(HAVE_OZONE) || defined(HAVE_XMB) || defined(HAVE_MATERIALUI)
      /* Only direct video defers these. Finish before drawing this frame. */
      if (media->pending_quick && quick_icons_dirty)
      {
         quick_icons_dirty = false;
         menu_quick_icons_visible(media->pending_quick);
      }
#endif
      if (tiles.available)
         menu_tiles_reset_browser();
      /* Let the driver update pointer state for its own dialog. */
      return !menu_quick_backdrop();
   }
   if (blocked || w < 160 || h < 120 || !menu_tiles_context(&list, &path))
   {
      tiles_switch_start = 0;
      tiles_last_open.until = 0;
      if (tiles.available || (tiles_initialized && !fullscreen))
      {
         uintptr_t resume = blocked && tiles.grid ? tiles_path : 0;
         if (fullscreen && tiles.grid && menu_tiles_context(&list, &path)
               && (uintptr_t)path == tiles_path && !strstr(path, "://"))
            menu_tiles_release_page(list, path);
         else if (blocked)
            menu_tiles_release_page(NULL, NULL);
         else
            menu_tiles_reset_browser();
         tiles_return_path = resume;
      }
      if (!blocked)
         tiles_return_path = 0;
      return false;
   }
#if defined(HAVE_OZONE) || defined(HAVE_XMB)
   /* Prepare once, after Quick Menu and inactive frames have returned,
    * before publishing the first file browser page. */
   if (media->pending_tiles)
   {
      menu_tile_icons_build(media->pending_tiles, false);
      media->pending_tiles = NULL;
   }
#endif
   if (tiles_path != (uintptr_t)path)
      menu_tiles_clear_marks();
   if (!tiles.sort.actions && tiles_single_drop.count)
      menu_tiles_clear_set(&tiles_single_drop);
   if (tiles_sort_name)
   {
      if ((tiles_paste_dir ? tiles_paste_dir : tiles_path) != (uintptr_t)path)
         menu_tiles_forget_sort_name();
      else if (list->browser_sortable && !(st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH))
      {
         size_t index;
         for (index = 0; index < list->size; index++)
            if ((tiles_paste_dir || list->list[index].type == tiles_sort_type) &&
                  string_is_equal(list->list[index].path, tiles_sort_name))
               break;
         if (tiles_paste_dir && index == list->size)
            menu_tiles_path_message(MSG_TILES_PASTE_FAILED);
         menu_tiles_forget_sort_name();
         menu_tiles_select(index < list->size ? index : MIN(st->selection_ptr,list->size-1));
      }
   }
   /* Fade in the new layout without keeping the outgoing page alive. */
   tiles.switch_alpha = 0.0f;
   if (tiles_switch_start)
   {
      retro_time_t elapsed = menu_driver_get_current_time() - tiles_switch_start;
      if (elapsed < 0 || elapsed >= MENU_TILES_FADE_US || tiles_switch_path != (uintptr_t)path)
         tiles_switch_start = 0;
      else
      {
         float remaining = 1.0f - (float)elapsed / MENU_TILES_FADE_US;
         tiles.switch_alpha = 0.8f * remaining * remaining;
      }
   }
   restore = tiles_return_path == (uintptr_t)path
         && dims == tiles.dims && tiles.total == list->size;
   reuse_posters = restore && !tiles.available && tiles_initialized;
   tiles_return_path = 0;
   header = MAX(32, MIN(w/(h >= w ? 8 : 6), h/13));
   unit = header;
   settings = config_get_ptr();
   grid = settings->uints.menu_file_browser_view == MENU_FILE_BROWSER_VIEW_TILES;
   tiles.sort.available = grid ? menu_tiles_can_sort(list, path) : list->browser_sortable;
   search = menu_entries_search_get_terms();
   search_depth = search ? (unsigned)search->size : 0;
   search_button = grid && tiles.sort.available && !settings->bools.menu_disable_search_button;
   if (search_depth && w < 6*header)
      search_button = false;
   if (tiles.sort.actions)
   {
      if (!grid || dims != tiles.dims || !menu_tiles_panel_valid(list, path))
      {
         tiles.sort.actions = 0;
         tiles.sort.open = false;
         tiles_press = -1;
      }
   }
   else if (!tiles.sort.available || tiles_path != (uintptr_t)path || grid != tiles.grid)
      tiles.sort.open = false;
   /* Only the scrim and focus inset change. Rows stay at their final
    * positions so pointer and controller input work throughout opening. */
   tiles.sort.opening = 0.0f;
   if (tiles.sort.open && tiles_sort_start)
   {
      retro_time_t elapsed = menu_driver_get_current_time() - tiles_sort_start;
      if (elapsed < 0 || elapsed >= MENU_TILES_FADE_US
            || settings->uints.menu_materialui_transition_animation == MATERIALUI_TRANSITION_ANIM_NONE
            || !string_is_equal(st->driver_ctx->ident, "glui"))
         tiles_sort_start = 0;
      else
      {
         float remaining = 1.0f - (float)elapsed / MENU_TILES_FADE_US;
         tiles.sort.opening = remaining * remaining;
      }
   }
   tiles.sort.key = settings->uints.menu_file_browser_sort;
   if (tiles.sort.key >= MENU_BROWSER_SORT_LAST)
      tiles.sort.key = MENU_BROWSER_SORT_NAME;
   tiles.sort.descending = settings->bools.menu_file_browser_descending;
   if (grid)
   {
      /* Scale only the cells. Keep header hit targets independent of density. */
      tiles.sort.density = settings->uints.menu_file_browser_tile_density;
      if (tiles.sort.density >= MENU_TILE_DENSITY_LAST)
         tiles.sort.density = MENU_TILE_DENSITY_STANDARD;
      tiles.sort.density_position = (float)menu_tiles_density_segment(tiles.sort.density);
      if (tiles_density_start)
      {
         retro_time_t elapsed = menu_driver_get_current_time() - tiles_density_start;
         if (!tiles.sort.open || elapsed < 0 || elapsed >= 120000
               || settings->uints.menu_materialui_transition_animation == MATERIALUI_TRANSITION_ANIM_NONE
               || !string_is_equal(st->driver_ctx->ident, "glui"))
            tiles_density_start = 0;
         else
         {
            float remaining = 1.0f - (float)elapsed / 120000.0f;
            tiles.sort.density_position += (tiles_density_from - tiles.sort.density_position)
                  * remaining * remaining;
         }
      }
      switch (tiles.sort.density == MENU_TILE_DENSITY_AUTO
            ? menu_tiles_auto_density(dims, header) : tiles.sort.density)
      {
         case MENU_TILE_DENSITY_COMPACT:
            unit = MAX(32, header * 4 / 5);
            break;
         case MENU_TILE_DENSITY_LARGE:
            unit = MIN(header * 4 / 3, w / 4);
            break;
      }
   }
   /* Replacing rows invalidates cell hits, but a press on an unchanged
    * header or its sort panel can still finish on the same control. */
   keep_press = tiles.grid && tiles.dims == dims && tiles_path == (uintptr_t)path &&
         tiles.search_depth == search_depth && tiles.search_button == search_button &&
         tiles_press < -1 && tiles_press != MENU_TILES_EMPTY_PRESS &&
         tiles_press != MENU_TILES_SCROLLBAR;
   changed = !tiles.grid || dims != tiles.dims || unit != tiles.unit || tiles_path != (uintptr_t)path
         || tiles.search_depth != search_depth || tiles.search_button != search_button
         || tiles.browser_status != list->browser_status
         || tiles.total != list->size;
   if ((grid && changed) || grid != tiles.grid || dims != tiles.dims
         || tiles_path != (uintptr_t)path || tiles.search_depth != search_depth
         || (tiles.header_focus == MENU_TILES_SORT_BUTTON && !tiles.sort.available))
      tiles.header_focus = 0;
   if (changed || !grid)
   {
      if (tiles_pinch_span)
         tiles_pinch_span = -1;
   }
   tiles.browser_status = list->browser_status;
   tiles.search_depth = search_depth;
   tiles.search_button = search_button;
   same_grid = tiles.grid && tiles_path == (uintptr_t)path && tiles.total == list->size;
   resized = same_grid && (dims != tiles.dims || unit != tiles.unit) &&
         tiles.selected == st->selection_ptr;
   if (dims != tiles.dims)
   {
      tiles_last_open.until = 0;
      tiles.dragging_file = false;
      tiles_press = -1;
   }
   if (resized)
      old_row = (unsigned)((tiles.selected - tiles.start) / tiles.columns);
   /* List can enter or leave a folder while the grid is suspended. */
   if (tiles_path != (uintptr_t)path && !restore)
   {
      menu_rows_t *stack = MENU_LIST_GET(st->entries.list, 0);
      size_t depth = stack->size - 1;
      struct menu_tile_position *pos = &tiles_history[depth % MENU_TILES_HISTORY];
      if (previous_path && depth && (uintptr_t)stack->list[depth-1].path == previous_path)
      {
         struct menu_tile_position *parent = &tiles_history[(depth-1) % MENU_TILES_HISTORY];
         parent->path = previous_path;
         parent->first_row = tiles_first_row;
         parent->offset = tiles.offset;
         parent->total = tiles.total;
         parent->dims = tiles.dims;
      }
      if (pos->path == (uintptr_t)path && pos->dims == dims && pos->total == list->size)
      {
         tiles_first_row = pos->first_row;
         restored_offset = pos->offset;
         tiles.total = pos->total;
         restore = true;
      }
      pos->path = 0;
   }
   tiles.available = true;
   tiles.dims = dims;
   tiles.header = header;
   tiles.grid = grid;
   {
      menu_rows_t *stack = MENU_LIST_GET(st->entries.list,0);
      tiles.marked_count = tiles_marks.count;
      menu_tiles_path_layout(path, tiles.sort.available && !tiles.marked_count && !search_depth &&
            (grid || string_is_equal(st->driver_ctx->ident,"glui")) &&
            !menu_browser_archive_label(stack->list[stack->size-1].label));
   }
   if (!tiles.grid)
   {
      /* Retain the grid's first row across a visit to List. The normal
       * visibility checks below still follow a changed selection. */
      if (tiles_initialized)
      {
         menu_tiles_release_page(NULL, NULL);
         tiles.available = true;
      }
      if (!changed || restore)
         tiles_return_path = (uintptr_t)path;
      tiles_path = (uintptr_t)path;
      menu_tiles_update_buttons(st, dims, settings);
      menu_tiles_publish();
      return false;
   }
   tiles.unit = unit;
   tiles.columns = MAX(1, MIN(4, w/(unit*5)));
   /* In portrait, put the name below the art so the alternate view
    * still offers two columns without squeezing the metadata. */
   tiles.stacked = tiles.columns == 1 && w >= 7*unit && h >= w;
   if (tiles.stacked)
      tiles.columns = 2;
   tiles.rows = MAX(1, MIN(MENU_TILES_MAX_ROWS, (h-header)/((tiles.stacked ? 4 : 2)*unit)));
   tiles.height = (h-header)/tiles.rows;
   if (tiles.browser_status && tiles.rows == 1 && tiles.columns == 1
         && tiles.height >= 2*header)
      tiles.height -= header;
   tiles.total = list->size;
   /* Keep the same fraction of the first row above the viewport.
    * Round to the nearest pixel without skipping the entire row. */
   if (resized && old_height)
      tiles.offset = (int)MIN(tiles.height - 1,
            ((int64_t)tiles.offset * tiles.height + old_height / 2) / old_height);
   else if (changed)
      tiles.offset = restored_offset < (int)tiles.height ? restored_offset : 0;
   tiles.bar_width = MIN((int)header/4, MAX(3, string_is_equal(st->driver_ctx->ident, "glui")
         && tiles_list_bar_width ? tiles_list_bar_width : (int)header / 14));
   tiles.bar_margin = string_is_equal(st->driver_ctx->ident, "glui") && tiles_list_bar_margin
         ? MIN(tiles_list_bar_margin, (int)header/2) : (int)header/4;
   /* Cancelling a drag stops momentum, but the visible stretch still
    * needs to ease back just as it does on a normal release. */
   if (st->input_state.select_inhibit)
   {
      tiles_press = -1;
      tiles_flick.distance = 0;
   }
   if (changed || tiles.sort.open)
      tiles_flick.distance = tiles.pull = 0;
   else if (tiles.pull && tiles_press == -1)
      menu_tiles_return_edge();
   else if (tiles_flick.distance)
      menu_tiles_coast();
   if (tiles_press != -1)
   {
      unsigned pd = st->driver_ctx->set_texture && !menu_tiles_touch_active()
         ? disp_get_ptr()->framebuf_dims : dims;
      unsigned pos = st->input_state.pointer.pos;
      /* Offscreen coordinates (often -1, -1) are not drag distances.
       * The driver also drops releases outside the menu bounds. */
      if (!(st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED) ||
            (unsigned)VIDEO_POS_X(pos) >= VIDEO_SCALE_W(pd) ||
            (unsigned)VIDEO_POS_Y(pos) >= VIDEO_SCALE_H(pd))
         tiles_press = -1;
      else if (!changed && (tiles_press >= 0 || tiles_press == MENU_TILES_EMPTY_PRESS ||
               tiles_press == MENU_TILES_SCROLLBAR))
      {
         int y = VIDEO_POS_Y(pos) * (int)h / (int)VIDEO_SCALE_H(pd);
         int x = VIDEO_POS_X(pos) * (int)w / (int)VIDEO_SCALE_W(pd);
         bool dragged = (st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED) != 0;
         /* A touch must be stationary through the hold threshold.
          * Crossing it midway through a scroll must never pick up a file. */
         if (tiles_press >= 0 && !tiles_scrolled && menu_tiles_file_type(tiles_press_type) &&
               menu_tiles_can_transfer(path) &&
               (!tiles_marks.count || *menu_tiles_mark(tiles_press_name)))
         {
            if (!dragged && st->input_state.pointer.press_duration >= MENU_INPUT_PRESS_TIME_LONG)
               tiles_file_armed = true;
            if (dragged && (tiles_file_armed || st->input_state.pointer.type == MENU_POINTER_MOUSE))
            {
               if (!tiles.dragging_file)
               {
                  tiles_drag_index = tiles.start + tiles_press;
                  if (tiles_marks.count > 1)
                     snprintf(tiles.drag_name, sizeof(tiles.drag_name),
                           msg_hash_to_str(MSG_TILES_SELECTED), tiles_marks.count);
                  else
                     strlcpy(tiles.drag_name, tiles_press_name, sizeof(tiles.drag_name));
                  tiles_dirty = true;
                  tiles_drag_edge = 0;
                  tiles.dragging_file = true;
               }
               tiles.drag_x = x;
               tiles.drag_y = y;
               menu_tiles_drag_scroll(x, y);
            }
         }
         /* Sideways motion cancels the tap. On the grid, keep tracking
          * from the turn so a later vertical drag starts without a jump.
          * An inward swipe from the scrollbar stays cancelled. */
         if (!tiles.dragging_file && !tiles_drag_active && dragged)
         {
            int dx = abs(x - tiles_press_x);
            int dy = abs(y - tiles_y);
            /* Let a slow turn accumulate through small lateral jitter. */
            int threshold = tiles_sideways ? (int)tiles.header / 8 : 0;
            if (dx > dy && dx >= threshold)
            {
               if (tiles_press == MENU_TILES_SCROLLBAR)
                  tiles_press = -1;
               else
               {
                  tiles_press = MENU_TILES_EMPTY_PRESS;
                  tiles_sideways = true;
                  tiles_press_x = x;
                  tiles_y = y;
                  tiles_flick.last_move = menu_driver_get_current_time();
               }
            }
            else if (dy >= threshold)
               tiles_drag_active = true;
         }
         if (!tiles.dragging_file && tiles_drag_active)
         {
            if (tiles_press == MENU_TILES_SCROLLBAR)
            {
               tiles_scrolled = true;
               menu_tiles_drag_thumb(y, false);
            }
            else if (dragged || tiles_scrolled)
            {
               menu_tiles_drag(y);
               if (tiles_scrolled)
                  tiles_press = MENU_TILES_EMPTY_PRESS;
            }
         }
      }
   }
   /* Keep the selection at the same relative height across reflow. */
   if (resized)
   {
      size_t row = tiles.selected / tiles.columns;
      unsigned offset = old_rows > 1
            ? (old_row * (tiles.rows - 1) + (old_rows - 1) / 2) / (old_rows - 1)
            : 0;
      tiles_first_row = row > offset ? row - offset : 0;
      /* A spread can remove several rows and columns. If the tile
       * between the fingers would disappear, bring its row into view
       * before resolving the selected preview. */
      if (pinch_target >= 0 && (unsigned)pinch_target < tiles.count)
      {
         size_t target = tiles.start + pinch_target;
         size_t target_row = target / tiles.columns;
         /* If both fit with partial rows, share the viewport rather
          * than moving gamepad focus for a one-row difference. */
         if (target_row == row + tiles.rows || row == target_row + tiles.rows)
         {
            tiles_first_row = MIN(row, target_row);
            tiles.offset = tiles.height / 2;
         }
         else if (target_row < tiles_first_row || target_row >= tiles_first_row + tiles.rows)
         {
            tiles_first_row = target_row < tiles_first_row
                  ? target_row : target_row + 1 - tiles.rows;
            tiles.offset = 0;
            if (row < tiles_first_row || row >= tiles_first_row + tiles.rows)
               menu_tiles_select(target);
         }
      }
      restore = true;
   }
   /* Hit-test against the new geometry before preparing previews.
    * A mouse track press can immediately change the visible range. */
   if (same_grid && new_press_dims == dims && !st->input_state.select_inhibit &&
         (st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED))
   {
      unsigned pos = st->input_state.pointer.pos;
      unsigned pd = st->driver_ctx->set_texture && !menu_tiles_touch_active()
         ? disp_get_ptr()->framebuf_dims : dims;
      int result = 0;
      /* A selection change prevents restoring the old row, but the
       * new press still belongs to this folder's incoming layout. */
      if (!resized)
      {
         tiles_first_row = MIN(st->selection_ptr, list->size-1) / tiles.columns;
         restore = true;
      }
      menu_tiles_set_range();
      menu_tiles_handle_pointer(VIDEO_POS_X(pos), VIDEO_POS_Y(pos), pd, true,
            MENU_INPUT_GESTURE_NONE, &result, was_moving);
      keep_press = true;
   }
   tiles.selected = MIN(st->selection_ptr, list->size-1);
   /* Grid mode skips the normal viewer teardown. Drop the old
    * controls and file queue while the tile keeps its decoder. */
   if (media->fullscreen && !media->settings_open)
   {
      gfx_thumbnail_leave_spread(primary);
      gfx_thumbnail_leave_spread(secondary);
      menu_media_controls_cancel(media);
   }
   /* Grid mode bypasses the driver's normal preview update. Keep the
    * open stream ticking even while its poster is still queued. */
   remote = string_starts_with_case_insensitive(path, "http://")
         || string_starts_with_case_insensitive(path, "https://");
   tiles.live = NULL;
   for (i = 0; i < 2; i++)
   {
      gfx_thumbnail_t *thumb = i ? secondary : primary;
      const char *name = list->list[tiles.selected].path;
      char full[PATH_MAX_LENGTH];
      if (!thumb || (!thumb->document && !thumb->http_movie
               && !(thumb->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)))
         continue;
      if (remote ? !menu_driver_http_movie_selected(thumb)
            : (!name || !*name || fill_pathname_join(full, path, name, sizeof(full)) >= sizeof(full)
               || !gfx_thumbnail_has_file(thumb, full)))
      {
         /* A picker over the viewer leaves its movie playing */
         if (media->settings_open && !thumb->document)
            gfx_thumbnail_animate(thumb, menu_driver_get_current_time());
         else if (!thumb->document)
            gfx_thumbnail_reset(thumb);
         continue;
      }
      /* The PDF viewer already holds the last rendered page or spread. */
      if (!thumb->document)
         gfx_thumbnail_animate(thumb, menu_driver_get_current_time());
      if (!(thumb->flags & GFX_THUMB_FLAG_MEDIA_ENDED))
         tiles.live = thumb;
   }
   capacity = (tiles.rows + 1) * tiles.columns;
   if ((changed && !restore) || tiles.selected / tiles.columns < tiles_first_row)
      tiles_first_row = tiles.selected / tiles.columns;
   else if (tiles.selected / tiles.columns >= tiles_first_row + tiles.rows + (tiles.offset != 0))
      tiles_first_row = tiles.selected / tiles.columns + 1 - tiles.rows;
   start = tiles.start;
   menu_tiles_set_range();
   if (new_pair && same_grid)
      menu_tiles_pinch(tiles_pending_pinch.first, tiles_pending_pinch.second, dims);
   tiles.scrolling = tiles.pull || tiles_flick.distance || (tiles_press == MENU_TILES_EMPTY_PRESS && tiles_scrolled);
   if (changed || start != tiles.start)
   {
      tiles_folder_ready = menu_driver_get_current_time() + 250000;
      tiles_dirty = true;
      if (!keep_press && (changed || (!tiles_scrolled && !tiles.dragging_file)))
         tiles_press = -1;
      tiles.feedback[TILE_ENTRY] = 0;
      tiles_focus.start = 0;
   }
   tiles.focus_dx = tiles.focus_dy = 0;
   if (tiles_focus.start)
   {
      retro_time_t elapsed = menu_driver_get_current_time() - tiles_focus.start;
      if (elapsed < 0 || elapsed >= 120000 || tiles.selected != tiles_focus.target
            || tiles_press != -1 || tiles.sort.open
            || settings->uints.menu_materialui_transition_animation == MATERIALUI_TRANSITION_ANIM_NONE)
         tiles_focus.start = 0;
      else
      {
         float remaining = 1.0f - (float)elapsed / 120000.0f;
         tiles.focus_dx = tiles_focus.dx * remaining * remaining;
         tiles.focus_dy = tiles_focus.dy * remaining * remaining;
      }
   }
   start = tiles.start;
   tiles_path = (uintptr_t)path;
   if (!tiles_initialized)
   {
      for (i = 0; i < MENU_TILES_MAX; i++)
         gfx_thumbnail_init_blank(&tiles_art[i]);
      tiles_initialized = true;
   }
   if (changed)
   {
      menu_rows_t *stack = MENU_LIST_GET(st->entries.list, 0);
      tiles_in_archive = menu_browser_archive_label(stack->list[stack->size-1].label);
      tiles_column_offset = 0;
      if (search_depth)
         strlcpy(tiles.title,search->terms[search_depth-1],sizeof(tiles.title));
      else
         strlcpy(tiles.title, *path_basename(path) ? path_basename(path) : path, sizeof(tiles.title));
      for (i = 0; i < MENU_TILES_MAX; i++)
      {
         size_t index = tiles.items[i].index;
         /* Keep pending callbacks and textures in place only when the
          * same entry still owns this slot after reflow. */
         if (index >= start && index - start < tiles.count && index % capacity == i
               && (resized || (reuse_posters && menu_tiles_same_poster(i, list, path, true))))
            continue;
         gfx_thumbnail_reset(&tiles_art[i]);
         tiles.items[i].index = SIZE_MAX;
      }
   }
   if (tiles.folder_previews != settings->bools.menu_file_browser_folder_previews)
   {
      tiles.folder_previews = settings->bools.menu_file_browser_folder_previews;
      tiles_dirty = true;
      /* Invalidate folder callbacks without disturbing file previews or focus. */
      for (i = 0; i < MENU_TILES_MAX; i++)
         if (tiles.items[i].folder && tiles.items[i].index != SIZE_MAX)
         {
            gfx_thumbnail_reset(&tiles_art[i]);
            tiles.items[i].index = SIZE_MAX;
         }
   }
   if (tiles_press < 0)
      tiles.dragging_file = false;
   /* Keep outstanding decodes bounded, including video tasks whose
    * transfer remains resident until the first frame is ready. */
   for (i = 0; i < tiles.count; i++)
      if (retro_atomic_load_acquire_int(&tiles_art[menu_tile_slot(&tiles, i)].status)
            == GFX_THUMBNAIL_STATUS_PENDING)
         requests++;
   for (i = 0; i < tiles.count; i++)
   {
      unsigned slot = menu_tile_slot(&tiles, i);
      menu_tile_t *tile = &tiles.items[slot];
      const char *name = list->list[start+i].path;
      unsigned type = list->list[start+i].type;
      if (!name) name = "";
      if (tile->index != start+i || strncmp(tile->name, name, sizeof(tile->name)-1))
      {
         enum image_type_enum format;
         bool cover = !remote && (type == FILE_TYPE_MUSIC || type == FILE_TYPE_PLAIN)
               && task_image_art_path(name);
         tiles_dirty = true;
         if (tile->index != SIZE_MAX)
            gfx_thumbnail_reset(&tiles_art[slot]);
         tile->index = start+i;
         tile->type = type;
         strlcpy(tile->name, name, sizeof(tile->name));
         tile->playback_checked = false;
         tile->duration_us = 0;
         tile->bytes = 0;
         tile->parent = type == FILE_TYPE_PARENT_DIRECTORY;
         tile->music = type == FILE_TYPE_MUSIC || cover;
         tile->archive = type == FILE_TYPE_CARCHIVE ||
               (type == FILE_TYPE_PLAIN && path_extension_is_compressed(path_get_extension(name)));
         tile->folder = type == FILE_TYPE_DIRECTORY || tile->parent;
         format = tile->folder ? IMAGE_TYPE_NONE : image_texture_get_type(name);
         tile->movie = type == FILE_TYPE_MOVIE || image_type_is_movie(format);
         tile->image = !tile->movie && (type == FILE_TYPE_IMAGEVIEWER
                     || type == FILE_TYPE_IMAGE || format != IMAGE_TYPE_NONE);
         /* Only image members use the archive-aware still loader. */
         tile->poster = tiles_in_archive
               ? (type == FILE_TYPE_IMAGEVIEWER || type == FILE_TYPE_IMAGE)
               : (cover || tile->image || tile->movie
                  || (tile->folder && !tile->parent && *name && name[0] != '.'));
      }
      if (tiles_dirty)
         tile->marked = tiles_marks.count && !tile->folder && *menu_tiles_mark(name);
      /* HTTP rows have display names and encoded hrefs, not local
       * paths. Only an explicitly opened stream supplies a live tile. */
      if (remote)
         continue;
      if (!tiles_in_archive && (tile->movie || tile->image))
      {
         gfx_thumbnail_t *art = &tiles_art[slot];
         bool selected = start + i == tiles.selected;
         bool automatic = settings->bools.menu_file_browser_tile_autoplay;
         bool play = (automatic || selected) && !(selected && tiles.live);
         if (!play && (art->flags & GFX_THUMB_FLAG_ANIM_ACTIVE))
         {
            if (!gfx_thumbnail_stop_poster(art))
            {
               gfx_thumbnail_reset(art);
               tile->poster = true;
            }
            tile->playback_checked = false;
         }
         /* Stagger player opens after scrolling. A fullscreen stream
          * returning to the selected tile already has its own player. */
         if (play && !tile->playback_checked && !attempted
               && menu_driver_get_current_time() >= tiles_folder_ready
               && retro_atomic_load_acquire_int(&art->status) == GFX_THUMBNAIL_STATUS_AVAILABLE)
         {
            char full[PATH_MAX_LENGTH];
            if (fill_pathname_join(full, path, name, sizeof(full)) < sizeof(full))
               gfx_thumbnail_play_poster(art, full, automatic);
            tile->playback_checked = true;
            attempted = true;
         }
         if (art->flags & GFX_THUMB_FLAG_ANIM_ACTIVE)
            gfx_thumbnail_animate(art, menu_driver_get_current_time());
      }
      if (tile->poster && !tile->folder && requests < 2)
      {
         char full[PATH_MAX_LENGTH];
         size_t len = tiles_in_archive
               ? fill_pathname_join_delim(full, path, name, '#', sizeof(full))
               : fill_pathname_join(full, path, name, sizeof(full));
         tile->poster = false;
         if (len < sizeof(full) - 1)
         {
            /* The same bounded image task can extract embedded art.
             * Keep the audio file size out of the video metadata row. */
            gfx_thumbnail_request_poster(full, &tiles_art[slot], 192,
                  &tile->duration_us, tile->music ? NULL : &tile->bytes);
            requests++;
         }
      }
      if (gfx_thumbnail_reset_if_orphaned(&tiles_art[slot]))
         tile->poster = true;
      if (tiles.folder_previews && tile->folder && tile->poster && folder_count < 2)
         folders[folder_count++] = i;
      /* Poster tasks fill these fields after the initial publication.
       * Only the producer writes the pending snapshot. */
      if (tile->bytes != tiles_pending.items[slot].bytes
            || tile->duration_us != tiles_pending.items[slot].duration_us)
         tiles_dirty = true;
   }
   /* Files first. Do not start folder scans while scrolling. */
   if (folder_count && requests < 2 && menu_driver_get_current_time() >= tiles_folder_ready)
   {
      for (i = 0; i < folder_count && requests < 2; i++)
      {
         unsigned slot = menu_tile_slot(&tiles,folders[i]);
         const char *name = list->list[start+folders[i]].path;
         char full[PATH_MAX_LENGTH];
         tiles.items[slot].poster = false;
         if (!name || strlen(path) + strlen(name) + 2 > sizeof(full))
            continue;
         fill_pathname_join(full,path,name,sizeof(full));
         gfx_thumbnail_request_poster(full,&tiles_art[slot],192,NULL,NULL);
         requests++;
      }
   }
   tiles.bar_drag = tiles_press == MENU_TILES_SCROLLBAR;
   menu_tiles_update_buttons(st, dims, settings);
   menu_tiles_publish();
   return true;
}

static void menu_tile_quad(video_frame_info_t *info, int x, int y, int w, int h,
      unsigned rgb, float alpha, uintptr_t *texture)
{
   float color[16];
   int i;
   for (i = 0; i < 16; i += 4)
   {
      color[i]   = (rgb >> 16) / 255.0f;
      color[i+1] = ((rgb >> 8) & 255) / 255.0f;
      color[i+2] = (rgb & 255) / 255.0f;
      color[i+3] = alpha;
   }
   gfx_display_draw_quad(disp_get_ptr(), info->userdata, info->dims,
         x, y, VIDEO_SCALE_PACK(w,h), info->dims, color, texture);
}

static void menu_tile_rect(video_frame_info_t *info, int x, int y, int w, int h, unsigned rgb)
{
   menu_tile_quad(info,x,y,w,h,rgb,1.0f,NULL);
}

void menu_tiles_draw_transition(video_frame_info_t *info, unsigned background)
{
   if (tiles_view.available && tiles_view.switch_alpha > 0.0f
         && tiles_view.dims == info->dims)
      menu_tile_quad(info,0,0,VIDEO_SCALE_W(info->dims),VIDEO_SCALE_H(info->dims),
            background,tiles_view.switch_alpha,NULL);
}

static void menu_tiles_viewport(video_frame_info_t *info, bool begin)
{
   gfx_display_t *disp = disp_get_ptr();
   video_driver_state_t *video = video_state_get_ptr();
   if (!begin)
      gfx_display_blend_end(disp->dispctx, info->userdata);
   if (video->current_video && video->current_video->set_viewport)
      video->current_video->set_viewport(video->data, info->dims, begin, !begin);
   if (begin)
      gfx_display_blend_begin(disp->dispctx, info->userdata);
}

typedef struct menu_tile_icons
{
   unsigned tab, folder, archive, zipper, music, image_ink, image, file, file_ink, video;
} menu_tile_icons_t;

static const menu_tile_icons_t menu_tile_dark_ink = {
   0x794500, 0xAC6900, 0xA74519, 0xFFFFFF, 0x6844A0, 0xFFFFFF, 0x266682, 0x526B78, 0xFFFFFF, 0x00695C
};
static const menu_tile_icons_t menu_tile_light_ink = {
   0xD89D26, 0xFFD570, 0xFFB478, 0x57331F, 0xC4B5FD, 0x183E58, 0x93D5F5, 0x8FAABA, 0x304655, 0x7BDBCA
};

const menu_tiles_theme_t menu_tiles_default_theme = {
   0x181A1E, 0x252A31, 0x284C60, 0x31383E, 0x79E1DB, 0x79E1DB,
   0x304655, 0x226E76, 0xFFFFFF,
   0xFFFFFFFF, 0xBFD5E6FF, 0xFFFFFFFF, 0xFFFFFFFF, 0xBFD5E6FF, 0xBFD5E6FF,
   NULL, NULL, NULL, 0, 0, 0, 0, 0, 0, {0, 0}, {0, 0}, 0, 0, 0, 0, NULL, NULL, {NULL}
};

/* The list button is drawn later in the same render pass. */
static unsigned tiles_button_fg;
/* Render-thread resources for the List overlay later in this frame. */
static const menu_tiles_theme_t *tiles_theme;
static float tiles_sort_progress = -1.0f;
static const font_data_t *tiles_font;
static uintptr_t tiles_cursor;
static float tiles_cursor_size;
static void menu_tiles_draw_sort(video_frame_info_t *info);
static int tiles_list_search_x = -1;
static void menu_tiles_draw_action_tip(video_frame_info_t *info, int x, int y, int u);

static void menu_tiles_surface(video_frame_info_t *info, int x, int y,
      int w, int h, int radius, unsigned rgb)
{
   if (tiles_theme->draw_highlight && radius > 0)
   {
      gfx_display_t *disp = disp_get_ptr();
      /* The viewport owns blending for tiles and the list overlay.
       * Breadcrumbs may also draw outside that group. */
      bool own_blend = !disp->blend_on;
      if (own_blend)
         gfx_display_blend_begin(disp->dispctx, info->userdata);
      tiles_theme->draw_highlight(tiles_theme->userdata,info,x,y,w,h,radius,rgb);
      if (own_blend)
         gfx_display_blend_end(disp->dispctx, info->userdata);
   }
   else
      menu_tile_rect(info,x,y,w,h,rgb);
}

static unsigned menu_tiles_mix_color(unsigned base, unsigned end, unsigned level)
{
   unsigned shift, rgb = 0;
   for (shift = 0; shift < 24; shift += 8)
      rgb |= ((((base >> shift) & 255) * (100-level) +
               ((end >> shift) & 255) * level + 50) / 100) << shift;
   return rgb;
}

static unsigned menu_tiles_button_color(enum menu_tile_button button)
{
   unsigned level = tiles_view.feedback[button];
   unsigned base = button == TILE_BACK ? tiles_theme->header : tiles_theme->button;
   unsigned end = button == TILE_BACK ? tiles_theme->button : tiles_theme->button_hover;
   if (!level) return base;
   if (level == 100) return end;
   if (level > 100)
   {
      base = end;
      end = tiles_theme->button_icon;
      level = (level - 100) / 8;
   }
   return menu_tiles_mix_color(base, end, level);
}

static void menu_tiles_button_surface(video_frame_info_t *info, int x, int y,
      int u, int id, unsigned bg)
{
   int inset = 2;
   int radius = u / 3;
   if (tiles_view.grid && tiles_theme->draw_highlight && tiles_view.header_focus == id)
   {
      int ring = MAX(1, u / 24);
      menu_tiles_surface(info, x + inset, y + inset, u - 2 * inset,
            u - 2 * inset, radius, tiles_button_fg);
      inset += ring;
      radius = MAX(1, radius - ring);
   }
   menu_tiles_surface(info, x + inset, y + inset, u - 2 * inset, u - 2 * inset, radius, bg);
}

static void menu_tiles_draw_search(video_frame_info_t *info, int x, int u)
{
   uintptr_t icon = tiles_theme->search_icon;
   unsigned bg = menu_tiles_button_color(TILE_SEARCH);
   menu_tiles_button_surface(info,x,0,u,MENU_TILES_SEARCH_BUTTON,bg);
   if (icon)
      menu_tile_quad(info,x,0,u,u,tiles_button_fg,1.0f,&icon);
   else
   {
      /* Small pixel magnifier for drivers without a search texture. */
      int d = MAX(1,u/16), i;
      int left = x+(u-10*d)/2, top = (u-10*d)/2;
      for (i = 0; i < 2; i++)
      {
         menu_tile_rect(info,left+2*d,top+i*6*d,3*d,d,tiles_button_fg);
         menu_tile_rect(info,left+i*6*d,top+2*d,d,3*d,tiles_button_fg);
         menu_tile_rect(info,left+d,top+(1+4*i)*d,d,d,tiles_button_fg);
         menu_tile_rect(info,left+5*d,top+(1+4*i)*d,d,d,tiles_button_fg);
      }
      for (i = 6; i < 10; i++)
         menu_tile_rect(info,left+i*d,top+i*d,d,d,tiles_button_fg);
   }
   if (tiles_view.search_depth)
      menu_tile_rect(info,x+u/3,u-u/6,u/3,MAX(1,u/16),tiles_button_fg);
}

static void menu_tiles_draw_button(video_frame_info_t *info)
{
   int u = tiles_view.header, x = VIDEO_SCALE_W(info->dims) - (tiles_view.grid ? u : 2*u);
   int i, d = u/5;
   int y = tiles_view.grid ? 0 : (int)VIDEO_SCALE_H(info->dims)-2*u;
   uintptr_t view = tiles_theme->view_icon[tiles_view.grid];
   if (tiles_view.grid && tiles_view.search_button)
      menu_tiles_draw_search(info,x-2*u,u);
   if (tiles_view.sort.available)
   {
      uintptr_t sort = tiles_theme->sort_icon[tiles_view.sort.descending];
      unsigned bg = menu_tiles_button_color(TILE_SORT);
      menu_tiles_button_surface(info,x-u,y,u,MENU_TILES_SORT_BUTTON,bg);
      if (sort)
         menu_tile_quad(info,x-u+u/4,y+u/4,u/2,u/2,tiles_button_fg,1.0f,&sort);
      else
         for (i = 0; i < 3; i++)
            menu_tile_rect(info,x-u+u/4,y+u/4+i*d,
                  u/2-(tiles_view.sort.descending ? 2-i : i)*u/6,MAX(2,d/2),tiles_button_fg);
   }
   menu_tiles_button_surface(info,x,y,u,-2,menu_tiles_button_color(TILE_VIEW));
   if (view)
      menu_tile_quad(info,x+u/4,y+u/4,u/2,u/2,tiles_button_fg,1.0f,&view);
   else
   {
      for (i = 0; i < (tiles_view.grid ? 3 : 4); i++)
      {
         if (tiles_view.grid)
            menu_tile_rect(info, x+u/4, u/4+i*d, u/2, MAX(2,d/2), tiles_button_fg);
         else
            menu_tile_rect(info, x+u/4+(i%2)*(u/2-d), y+u/4+(i/2)*(u/2-d), d,d,tiles_button_fg);
      }
   }
   if (tiles_view.sort.open && tiles_font && tiles_font->size > 0)
      menu_tiles_draw_sort(info);
   menu_tiles_draw_action_tip(info,x,y,u);
}

static void menu_tiles_draw_cursor(video_frame_info_t *info,
      uintptr_t cursor, float cursor_size)
{
   int w = VIDEO_SCALE_W(info->dims), h = VIDEO_SCALE_H(info->dims);
   int u = tiles_view.header;
   if (info->menu_mouse_enable && (info->fullscreen || info->input_driver_grab_mouse_state)
         && (unsigned)tiles_view.mouse_x < (unsigned)w
         && (unsigned)tiles_view.mouse_y < (unsigned)h)
   {
      int x = tiles_view.mouse_x, y = tiles_view.mouse_y;
      if (cursor && cursor_size >= 1.0f)
      {
         static float white[16] = {1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1};
         gfx_display_draw_cursor(disp_get_ptr(),info->userdata,info->dims,
               true,white,cursor_size,cursor,x,y);
      }
      else
      {
         int r = MAX(5, u/5);
         int b = MAX(1, r/7);
         menu_tile_rect(info,x-r-b,y-2*b,2*(r+b),4*b,0);
         menu_tile_rect(info,x-2*b,y-r-b,4*b,2*(r+b),0);
         menu_tile_rect(info,x-r,y-b,2*r,2*b,0xFFFFFF);
         menu_tile_rect(info,x-b,y-r,2*b,2*r,0xFFFFFF);
      }
   }
}

void menu_tiles_button(video_frame_info_t *info)
{
   if (!tiles_view.available || tiles_view.grid || !retro_atomic_load_acquire_int(&tiles_active)
         || tiles_view.dims != info->dims || !disp_get_ptr()->dispctx)
      return;
   menu_tiles_viewport(info, true);
   menu_tiles_draw_button(info);
   if (tiles_view.header_focus)
   {
      int u = tiles_view.header;
      int x = VIDEO_SCALE_W(info->dims) -
            (tiles_view.header_focus == MENU_TILES_SORT_BUTTON ? 3 : 2) * u;
      int y = VIDEO_SCALE_H(info->dims) - u;
      int line = MAX(2, u / 16);
      menu_tile_rect(info, x + u / 8, y - line, u * 3 / 4, line,
            tiles_theme->button_icon);
   }
   /* List drivers draw their pointer before this overlay. */
   if (tiles_view.sort.open || tiles_view.hover == MENU_TILES_SORT_BUTTON
         || tiles_view.hover == -2)
      menu_tiles_draw_cursor(info,tiles_cursor,tiles_cursor_size);
   menu_tiles_viewport(info, false);
}

/* Measure in the driver's font and split only at UTF-8 boundaries. */
size_t menu_tile_fit(const font_data_t *font, const char *text,
      size_t n, int space, float scale)
{
   size_t lo = 0, hi = n;
   while (lo < hi)
   {
      size_t mid = (lo + hi + 1) / 2;
      size_t end = mid;
      while (end && ((unsigned char)text[end] & 0xC0) == 0x80) end--;
      if (!end || font_driver_get_message_width((void*)font,text,end,scale) <= space)
         lo = mid;
      else
         hi = mid-1;
   }
   while (lo && ((unsigned char)text[lo] & 0xC0) == 0x80) lo--;
   return lo;
}

static void menu_tile_clip(const font_data_t *font, char *name, size_t capacity,
      int width, float scale)
{
   size_t n = strlen(name);
   if (font_driver_get_message_width((void*)font,name,n,scale) > width)
   {
      int space = width - font_driver_get_message_width((void*)font,"...",3,scale);
      n = menu_tile_fit(font,name,MIN(n,capacity-4),space,scale);
      memcpy(name+n, "...", 4);
   }
}

/* Only the render thread reads or updates these tooltip layouts. */
typedef struct menu_tile_tip
{
   int part, x, y, width, rows, line, pad;
   retro_time_t ready;
   char text[sizeof(tile_bar_view.part[0].name)+16];
} menu_tile_tip_t;

static menu_tile_tip_t tile_tip, file_tip;

static void menu_tiles_layout_tip(video_frame_info_t *info,
      const font_data_t *font, float scale, menu_tile_tip_t *tip,
      const char *src, int left, int top, int height, int pad)
{
   char *dst = tip->text;
   int w = VIDEO_SCALE_W(info->dims), h = VIDEO_SCALE_H(info->dims);
   int space = w-4*pad;
   tip->ready = info->frame_time + 400000;
   tip->pad = pad;
   tip->line = MAX(1,height*2/3);
   tip->y = top;
   tip->width = 0;
   while (*src && tip->rows < 16 &&
         tip->y+(tip->rows+1)*tip->line+3*pad <= h)
   {
      size_t n = menu_tile_fit(font,src,strlen(src),space,scale);
      int measured;
      if (!n)
         break;
      if (src[n] && (tip->rows == 15 ||
            tip->y+(tip->rows+2)*tip->line+3*pad > h))
      {
         strlcpy(dst,src,sizeof(tip->text)-(dst-tip->text));
         menu_tile_clip(font,dst,sizeof(tip->text)-(dst-tip->text),space,scale);
      }
      else
      {
         memcpy(dst,src,n);
         dst[n] = '\0';
      }
      measured = font_driver_get_message_width((void*)font,dst,strlen(dst),scale);
      tip->width = MAX(tip->width,measured);
      tip->rows++;
      src += n;
      dst += n+1;
   }
   tip->x = MAX(pad,MIN(left,w-tip->width-3*pad));
}

static void menu_tiles_draw_tip(video_frame_info_t *info,
      const font_data_t *font, float scale, unsigned color,
      const menu_tile_tip_t *tip)
{
   const char *text = tip->text;
   int row;
   if (!tip->rows || info->frame_time < tip->ready)
      return;
   menu_tiles_surface(info,tip->x,tip->y,tip->width+2*tip->pad,
         tip->rows*tip->line+2*tip->pad,tip->pad,color >> 8);
   for (row = 0; row < tip->rows; row++)
   {
      gfx_display_draw_text(font,text,tip->x+tip->pad,
            tip->y+tip->pad+row*tip->line+tip->line*3/4,
            info->dims,(tiles_theme->header << 8) | 255,TEXT_ALIGN_LEFT,
            scale,false,0.0f,false);
      text += strlen(text)+1;
   }
}

static void menu_tiles_draw_action_tip(video_frame_info_t *info, int x, int y, int u)
{
   static menu_tile_tip_t tip;
   static unsigned last_dims;
   static int last_x, last_y, last_unit;
   static const font_data_t *last_font;
   enum msg_hash_enums label;
   int pad = u/6;
   float scale;
   bool above = !tiles_view.grid;
   if (!tiles_theme->draw_highlight || tiles_view.sort.open ||
         !tiles_font || tiles_font->size <= 0 || !u)
      goto hide;
   if (tiles_view.hover == -2)
      label = tiles_view.grid ? MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_VIEW_LIST
                              : MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_VIEW_TILES;
   else if (tiles_view.hover == MENU_TILES_SORT_BUTTON && tiles_view.sort.available)
   {
      static const enum msg_hash_enums keys[] = {
         MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_NAME,
         MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_DATE,
         MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_SIZE,
         MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_TYPE
      };
      label = tiles_view.grid ? MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_SORT_MODE
                              : keys[tiles_view.sort.key];
      x -= u;
   }
   else if (tiles_view.grid && tiles_view.search_button &&
         tiles_view.hover == MENU_TILES_SEARCH_BUTTON)
   {
      label = MENU_ENUM_LABEL_VALUE_SEARCH;
      x -= 2*u;
   }
   else if (!tiles_view.grid && tiles_list_search_x >= 0)
   {
      label = MENU_ENUM_LABEL_VALUE_SEARCH;
      x = tiles_list_search_x;
      y = tile_bar_view.y+tile_bar_view.height-u;
      above = false;
   }
   else
      goto hide;
   scale = 0.39f*u/tiles_font->size;
   if (tip.part != (int)label || last_dims != info->dims ||
         last_unit != u || last_x != x || last_y != y || last_font != tiles_font)
   {
      int w = VIDEO_SCALE_W(info->dims);
      last_dims = info->dims;
      last_x = x;
      last_y = y;
      last_unit = u;
      last_font = tiles_font;
      tip.part = (int)label;
      tip.rows = 0;
      menu_tiles_layout_tip(info,tiles_font,scale,&tip,msg_hash_to_str(label),
            x,above ? pad : y+u+pad,u,pad);
      tip.x = MAX(pad,MIN(x+(u-tip.width)/2-pad,w-tip.width-3*pad));
      if (above)
         tip.y = MAX(pad,y-tip.rows*tip.line-3*pad);
   }
   menu_tiles_draw_tip(info,tiles_font,scale,tiles_theme->header_text,&tip);
   return;
hide:
   tip.part = -1;
}

/* Render-thread only. Offsets refer to the current snapshot's UTF-8
 * names and are discarded whenever a new page or font arrives. */
bool menu_tiles_draw_path(const font_data_t *font, video_frame_info_t *info,
      int baseline, float scale, unsigned color, int search_hover_x)
{
   unsigned dims = info->dims;
   const tile_path_bar_t *bar = &tile_bar_view;
   static char text[TILE_PATH_MAX][sizeof(bar->part[0].name)+3];
   static int chip_width[TILE_PATH_MAX];
   static const font_data_t *last_font;
   static float last_scale;
   int i, tip = -1, pad = bar->height/6;
   bool measure = tile_bar_measure || font != last_font || scale != last_scale;
   tiles_list_search_x = search_hover_x;
   if (!tiles_view.available || !tiles_view.sort.available || tiles_view.dims != dims
         || bar->count < 2 || !font)
   {
      tile_tip.rows = 0;
      tile_tip.part = -1;
      return false;
   }
   for (i = 0; i < bar->count; i++)
   {
      bool current = i+1 == bar->count;
      bool hover = tiles_view.hover == TILE_PATH_HIT-i;
      int left = bar->part[i].left;
      int width = bar->part[i].width;
      unsigned level = current ? 0 : tiles_view.feedback[TILE_CRUMB+i];
      if (measure)
      {
         strlcpy(text[i],bar->part[i].name,sizeof(text[i]));
         menu_tile_clip(font,text[i],sizeof(text[i]),width-(current ? pad : 3*pad),scale);
         if (!current)
         {
            int measured = font_driver_get_message_width((void*)font,text[i],strlen(text[i]),scale);
            chip_width[i] = MIN(width-2*pad,measured+2*pad);
         }
      }
      if (!tiles_view.sort.open && tiles_theme->draw_highlight &&
          tiles_view.mouse_y >= bar->y && tiles_view.mouse_y < bar->y+bar->height &&
          tiles_view.mouse_x >= left && tiles_view.mouse_x < left+(current ? width : chip_width[i]) &&
          strcmp(text[i],bar->part[i].name))
         tip = i;
      if (level && tiles_theme->draw_highlight)
      {
         int height = bar->height-2*pad;
         unsigned fill = menu_tiles_mix_color(tiles_theme->header,color >> 8,level/10);
         menu_tiles_surface(info,left,bar->y+pad,chip_width[i],height,
               MIN(height,chip_width[i])/2,fill);
      }
      gfx_display_draw_text(font,text[i],left+pad,baseline,dims,
            current || hover || level ? color : (color & 0xFFFFFF00) | 0xC0,
            TEXT_ALIGN_LEFT,scale,false,0.0f,false);
      if (!current)
      {
         bool skipped = bar->skipped && i+2 == bar->count;
         uintptr_t icon = tiles_theme->chevron_icon;
         if (icon && !skipped)
         {
            int size = bar->height/2;
            menu_tile_quad(info,left+width-pad-size/2,bar->y+(bar->height-size)/2,
                  size,size,color >> 8,0.60f,&icon);
         }
         else
            gfx_display_draw_text(font,skipped ? "..." : ">",left+width-2*pad,
                  baseline,dims,(color & 0xFFFFFF00) | 0x99,TEXT_ALIGN_LEFT,scale,false,0.0f,false);
      }
   }
   if (measure || tip != tile_tip.part)
   {
      tile_tip.part = tip;
      tile_tip.rows = 0;
      if (tip >= 0)
         menu_tiles_layout_tip(info,font,scale,&tile_tip,bar->part[tip].name,
               bar->part[tip].left,bar->y+bar->height+pad,bar->height,pad);
   }
   if (!tiles_view.grid)
      menu_tiles_draw_tip(info,font,scale,color,&tile_tip);
   tile_bar_measure = false;
   last_font = font;
   last_scale = scale;
   return true;
}

static void menu_tiles_draw_density(video_frame_info_t *info,
      const menu_sort_box_t *box, unsigned panel, float scale)
{
   static const enum msg_hash_enums labels[] = {
      MENU_ENUM_LABEL_VALUE_AUTO,
      MENU_ENUM_LABEL_VALUE_MENU_TILE_DENSITY_COMPACT,
      MENU_ENUM_LABEL_VALUE_MENU_TILE_DENSITY_STANDARD,
      MENU_ENUM_LABEL_VALUE_MENU_TILE_DENSITY_LARGE
   };
   const menu_tiles_theme_t *t = tiles_theme;
   int r = box->row, pad = r/4, x = box->x+pad, y = box->y+box->rows*r;
   int width = box->width-2*pad, h = (r-pad/2) & ~1;
   bool focus = tiles_view.sort.focus == MENU_TILES_SORT_ROWS;
   int border = focus ? MAX(2,r/20) : MAX(1,r/32);
   int radius = MAX(1,h/2-1);
   unsigned outline = focus ? t->accent : menu_tiles_mix_color(panel,t->text >> 8,40);
   float position = tiles_view.sort.density_position;
   bool moving = position != (float)menu_tiles_density_segment(tiles_view.sort.density);
   int i;
   menu_tiles_surface(info,x,y,width,h,radius,outline);
   menu_tiles_surface(info,x+border,y+border,width-2*border,h-2*border,radius-border,panel);
   if (moving)
   {
      /* Slide behind the fixed labels. Round only the edge nearest
       * an end cap so the fill stays inside the control's outline. */
      int left = MAX(border,(int)(width*position/MENU_TILE_DENSITY_LAST));
      int right = MIN(width-border,(int)(width*(position+1)/MENU_TILE_DENSITY_LAST));
      int edge = radius - MIN(left,width-right);
      int mid = x+(left+right)/2;
      if (edge > 0)
      {
         menu_tiles_surface(info,x+left,y+border,right-left,h-2*border,edge,t->selection);
         if (left < width-right) left += edge;
         else right -= edge;
      }
      menu_tile_rect(info,x+left,y+border,right-left,h-2*border,t->selection);
      menu_tile_rect(info,mid-pad,y+h-border-MAX(2,r/10),2*pad,MAX(1,r/24),t->selected_text >> 8);
   }
   scale *= MIN(0.9f,width/(8.0f*r));
   for (i = 0; i < MENU_TILE_DENSITY_LAST; i++)
   {
      int left = x+width*i/MENU_TILE_DENSITY_LAST;
      int right = x+width*(i+1)/MENU_TILE_DENSITY_LAST;
      bool active = i == (int)(position+0.5f);
      bool hover = tiles_view.hover == MENU_TILES_DENSITY_FIRST-i;
      unsigned ink = active ? t->selected_text : t->text;
      char label[256];
      float label_scale = scale;
      int measured;
      if (!moving && (active || hover))
      {
         unsigned fill = active ? t->selection : menu_tiles_mix_color(panel,t->text >> 8,8);
         int l = left + (i == 0 ? border : 0);
         int end = right - (i == MENU_TILE_DENSITY_LAST-1 ? border : 0);
         if (i == 0 || i == MENU_TILE_DENSITY_LAST-1)
         {
            menu_tiles_surface(info,l,y+border,end-l,h-2*border,radius-border,fill);
            if (i == 0) l = end-radius;
            else end = l+radius;
         }
         menu_tile_rect(info,l,y+border,end-l,h-2*border,fill);
      }
      if (i)
         menu_tile_rect(info,left,y+border,MAX(1,r/32),h-2*border,outline);
      if (active && !moving)
         menu_tile_rect(info,(left+right)/2-pad,y+h-border-MAX(2,r/10),2*pad,MAX(1,r/24),ink >> 8);
      strlcpy(label,msg_hash_to_str(labels[i]),sizeof(label));
      measured = font_driver_get_message_width((void*)tiles_font,label,strlen(label),scale);
      if (measured > right-left-pad)
         label_scale *= MAX(0.75f, (float)(right-left-pad) / measured);
      menu_tile_clip(tiles_font,label,sizeof(label),right-left-pad,label_scale);
      gfx_display_draw_text(tiles_font,label,(left+right)/2,y+h/2+r/8,info->dims,
            ink,TEXT_ALIGN_CENTER,label_scale,false,0.0f,false);
   }
}

static void menu_tiles_draw_sort(video_frame_info_t *info)
{
   static const enum msg_hash_enums labels[] = {
      MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_SORT,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_NAME,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_DATE,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_SIZE,
      MENU_ENUM_LABEL_VALUE_MENU_BROWSER_SORT_TYPE,
      MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_DESCENDING,
      MENU_ENUM_LABEL_VALUE_MENU_FILE_BROWSER_TILE_DENSITY
   };
   const menu_tiles_theme_t *t = tiles_theme;
   menu_sort_box_t box = menu_tiles_sort_box(&tiles_view);
   int i, r = box.row, p = r/4;
   int height = (box.rows+1)*r;
   float scale = 0.39f*r/tiles_font->size;
   float opening = tiles_view.sort.opening;
   unsigned panel = t->draw_highlight
         ? menu_tiles_mix_color(t->background,t->text >> 8,5) : t->background;
   menu_tile_quad(info,0,0,VIDEO_SCALE_W(info->dims),VIDEO_SCALE_H(info->dims),
         0,0.22f*(1.0f-opening),NULL);
   menu_tiles_surface(info,box.x,box.y,box.width,height,r/2,panel);
   if (!tiles_view.sort.actions)
      menu_tile_quad(info,box.x+p,box.y+MENU_TILES_SORT_ROWS*r,box.width-2*p,1,
            t->text >> 8,0.18f,NULL);
   for (i = 0; i <= (tiles_view.sort.actions ? box.rows : MENU_TILES_SORT_ROWS + tiles_view.grid); i++)
   {
      int y = box.y+i*r;
      int label_width = box.width-r-p*2;
      unsigned ink = i || t->draw_highlight ? t->text : t->hint;
      float label_scale = !i && t->draw_highlight ? scale*1.1f : scale;
      char label[256];
      if (i && (tiles_view.sort.actions || i <= MENU_TILES_SORT_ROWS))
      {
         unsigned index = i-1;
         bool focus = index == tiles_view.sort.focus;
         bool hover = tiles_view.hover == MENU_TILES_SORT_FIRST-(i-1);
         bool checked = !tiles_view.sort.actions && (index == MENU_BROWSER_SORT_LAST
               ? tiles_view.sort.descending : index == tiles_view.sort.key);
         if (focus || hover)
         {
            int inset = p/2 + (int)(opening*p);
            unsigned fill = focus ? t->selection : t->hover;
            if (t->draw_highlight && !focus)
               fill = menu_tiles_mix_color(panel,t->text >> 8,8);
            menu_tiles_surface(info,box.x+inset,y+2,box.width-2*inset,r-4,(r-4)/2,fill);
            ink = focus ? t->selected_text : t->text;
         }
         if (!tiles_view.sort.actions && index == MENU_BROWSER_SORT_LAST && t->draw_switch && r >= 20)
         {
            unsigned size = r*4/5;
            label_width -= p + p/2;
            t->draw_switch(t->userdata,info,box.x+box.width-r-p/2,
                  y+(r-(int)size)/2,size,checked,&tiles_sort_progress);
         }
         else if (checked && t->check_icon)
         {
            uintptr_t check = t->check_icon;
            menu_tile_quad(info,box.x+box.width-r-p/2,y,r,r,ink >> 8,1.0f,&check);
         }
         else if (checked)
         {
            int x = box.x+box.width-r*3/4;
            int d = MAX(1,r/16), j;
            for (j = 0; j < 8; j++)
               menu_tile_rect(info,x+j*d,y+r/2+(2-abs(j-2))*d,d,2*d,ink >> 8);
         }
      }
      if (tiles_view.sort.actions)
      {
         if (!i)
         {
            unsigned slot = menu_tile_slot(&tiles_view, tiles_view.selected-tiles_view.start);
            if (tiles_view.marked_count)
               snprintf(label, sizeof(label), msg_hash_to_str(MSG_TILES_SELECTED),
                     tiles_view.marked_count);
            else
               strlcpy(label, tiles_view.sort.item[0] == MSG_TILES_COPY_TO
                     ? tiles_view.drag_name : tiles_view.items[slot].name, sizeof(label));
         }
         else
         {
            enum msg_hash_enums id = tiles_view.sort.item[i-1];
            strlcpy(label,msg_hash_to_str(id),sizeof(label));
            if (id == MSG_TILES_MOVE_FILE || id == MSG_TILES_PASTE_FILE ||
                  id == MSG_TILES_MOVE_INTO || id == MSG_TILES_PASTE_INTO ||
                  id == MSG_TILES_COPY_TO || id == MSG_TILES_MOVE_TO)
            {
               strlcat(label,"  ",sizeof(label));
               strlcat(label,tiles_view.paste_name,sizeof(label));
            }
         }
      }
      else
         strlcpy(label,msg_hash_to_str(labels[i]),sizeof(label));
      menu_tile_clip(tiles_font,label,sizeof(label),label_width,label_scale);
      gfx_display_draw_text(tiles_font,label,box.x+p*2,y+r*2/3,info->dims,
            ink,TEXT_ALIGN_LEFT,label_scale,false,0.0f,false);
   }
   if (tiles_view.grid && !tiles_view.sort.actions)
      menu_tiles_draw_density(info,&box,panel,scale);
}

typedef struct menu_tile_lines
{
   char detail[80];
   uint16_t split, tail, keep;
   bool wrapped, clipped;
} menu_tile_lines_t;

static void menu_tile_measure(menu_tile_lines_t *lines, const menu_tile_t *tile,
      const font_data_t *font, int width, float scale)
{
   const char *name = tile->name;
   size_t len = strlen(name);
   size_t split, cut;
   memset(lines, 0, sizeof(*lines));
   if (tile->bytes && width > 0)
   {
      char duration[24] = {0};
      if (tile->duration_us > 0)
         menu_media_controls_time(duration,sizeof(duration),tile->duration_us,tile->duration_us);
      snprintf(lines->detail,sizeof(lines->detail),"%s%s%.1f %s",duration,*duration ? "   " : "",
            tile->bytes >= 1048576 ? tile->bytes/1048576.0 : tile->bytes/1024.0,
            tile->bytes >= 1048576 ? "MB" : "KB");
      menu_tile_clip(font,lines->detail,sizeof(lines->detail),width,scale*0.82f);
   }
   lines->wrapped = font_driver_get_message_width((void*)font,name,len,scale) > width;
   if (!lines->wrapped)
      return;
   split = menu_tile_fit(font,name,len,width,scale);
   cut = split;
   /* Prefer a nearby separator. Keep the extension together. */
   while (cut > split/3 && !strchr(" _-",name[cut-1])) cut--;
   if (cut > split/3 && (cut > split/2 ||
         font_driver_get_message_width((void*)font,name+cut,len-cut,scale) <= width))
      split = cut;
   else if (!tile->folder)
   {
      const char *dot = strrchr(name,'.');
      if (dot && (size_t)(dot-name) > split/2 && dot <= name+split)
         split = dot-name;
   }
   lines->split = (uint16_t)split;
   while (name[split] == ' ') split++;
   lines->tail = (uint16_t)split;
   name += split;
   len -= split;
   lines->clipped = font_driver_get_message_width((void*)font,name,len,scale) > width;
   if (lines->clipped)
   {
      int space = width - font_driver_get_message_width((void*)font,"...",3,scale);
      lines->keep = (uint16_t)menu_tile_fit(font,name,len,space,scale);
   }
}

/* Keep the first line anchored. Measure the next page only when due.
 * The render thread owns one cache for the active tile. */
static const char *menu_tile_reveal(const font_data_t *font, const char *name,
      size_t keep, int width, float scale, retro_time_t now, retro_time_t *next)
{
   static char page[sizeof(tiles_view.items[0].name)+3];
   static size_t offset;
   size_t len, fit;
   bool ellipsis = true;
   if (*next && now < *next)
      return page;
   if (!*next || !name[offset])
      offset = 0;
   name += offset;
   len = strlen(name);
   fit = keep;
   if (offset)
   {
      fit = menu_tile_fit(font,name,len,width,scale);
      if (fit < len)
      {
         int dots = font_driver_get_message_width((void*)font,"...",3,scale);
         size_t shorter = menu_tile_fit(font,name,len,width-dots,scale);
         if (shorter)
            fit = shorter;
         else
            ellipsis = false;
      }
   }
   if (fit < len)
   {
      size_t cut = fit;
      while (cut > fit/2 && !strchr(" _-",name[cut-1]))
         cut--;
      if (cut > fit/2)
         fit = cut;
   }
   memcpy(page,name,fit);
   page[fit] = '\0';
   if (ellipsis && fit < len)
      memcpy(page+fit,"...",4);
   *next = now + (offset ? 2000000 : 1400000);
   while (name[fit] == ' ')
      fit++;
   offset += fit;
   return page;
}

static void menu_tiles_highlight(video_frame_info_t *info, int x, int y,
      int cw, int rh, unsigned fill, bool selected)
{
   const menu_tiles_theme_t *theme = tiles_theme;
   int radius = theme->draw_highlight ? MIN((int)tiles_view.header/4, (MIN(cw,rh)-6)/3) : 0;
   /* A preceding thumbnail can end blending. Restore it for the
    * transparent corners of the rounded selection and hover masks. */
   menu_tiles_surface(info,x+3,y+3,cw-6,rh-6,radius,fill);
   if (selected)
      menu_tile_rect(info,x+3,y+3+radius,3,rh-6-2*radius,theme->accent);
}

static retro_time_t tiles_reveal_at;

#include "menu_quick_draw.inc"

bool menu_tiles_begin_frame(void)
{
   tiles_list_search_x = -1;
#ifdef HAVE_OVERLAY
   /* A canvas may have opened since the last Quick Menu update. */
   if (menu_overlay_canvas_visible())
      return false;
#endif
   if (!retro_atomic_load_acquire_int(&tiles_active))
   {
      tiles_reveal_at = 0;
      tiles_view.available = false;
      tiles_sort_progress = -1.0f;
      tiles_view.grid = false;
      return retro_atomic_load_acquire_int(&quick_visible) != 0;
   }
   return true;
}

bool menu_tiles_draw_frame(video_frame_info_t *info, const font_data_t *font,
      uintptr_t cursor, float cursor_size, const menu_tiles_theme_t *theme)
{
   static menu_tile_lines_t lines[MENU_TILES_MAX];
   static size_t reveal_index;
   static int last_hover = -1;
   static bool use_hover;
   static const font_data_t *last_font;
   static float last_scale, last_header_scale;
   static bool measure;
   unsigned i;
   int w = VIDEO_SCALE_W(info->dims), h = VIDEO_SCALE_H(info->dims);
   int u, cw, rh, pad;
   int hovered_file = -1;
   int origin_y;
   bool moving;
   float scale, header_scale;
   static char position[64], title[sizeof(tiles_view.title)+3];
   static char status[256];
   static size_t last_selected, last_total;
   static int last_unit;
   if (retro_atomic_load_acquire_int(&quick_visible))
      return quick_draw(info, font, theme);
   if (retro_atomic_cas_int(&tiles_lock, 0, 1))
   {
      if (tiles_pending.grid)
      {
         if (tiles_pending_dirty || !tiles_view.grid)
         {
            tiles_view = tiles_pending;
            tiles_pending_dirty = false;
            measure = true;
         }
         else
            menu_tiles_copy_input(&tiles_view, &tiles_pending);
      }
      else
      {
         tiles_view.available = tiles_pending.available;
         tiles_view.grid = false;
         tiles_view.header = tiles_pending.header;
         menu_tiles_copy_input(&tiles_view, &tiles_pending);
         tiles_view.dims = tiles_pending.dims;
      }
      tiles_view.switch_alpha = tiles_pending.switch_alpha;
      if (tiles_view.sort.available != tiles_pending.sort.available)
         measure = true;
      tiles_view.sort = tiles_pending.sort;
      if (tile_bar_pending_dirty)
      {
         tile_bar_view = tile_bar_pending;
         tile_bar_measure = true;
         tile_bar_pending_dirty = false;
      }
      retro_atomic_store_release_int(&tiles_lock, 0);
   }
   if (!theme)
      theme = &menu_tiles_default_theme;
   tiles_theme = theme;
   if (!tiles_view.sort.open || !theme->draw_switch)
      tiles_sort_progress = -1.0f;
   tiles_font = font;
   tiles_cursor = cursor;
   tiles_cursor_size = cursor_size;
   tiles_button_fg = theme->button_icon;
   if (!tiles_view.grid || tiles_view.dims != info->dims || !font || font->size <= 0
         || !disp_get_ptr()->dispctx)
   {
      tiles_reveal_at = 0;
      return false;
   }
   u = tiles_view.header;
   cw = w / tiles_view.columns;
   rh = tiles_view.height;
   origin_y = u - tiles_view.offset - tiles_view.pull;
   pad = u/4;
   header_scale = u * ((h >= w && w >= 7*u && w < 10*u) ? 0.35f : 0.39f) / font->size;
   scale = tiles_view.unit * (tiles_view.stacked ? 0.35f : 0.39f) / font->size;
   if (last_font != font || last_scale != scale || last_header_scale != header_scale)
      measure = true;
   /* Controller navigation takes precedence over a parked mouse. */
   if (tiles_view.hover != last_hover)
      use_hover = tiles_view.hover >= 0;
   else if (last_selected != tiles_view.selected)
      use_hover = false;
   last_hover = tiles_view.hover;
   if (measure || reveal_index != (use_hover
            ? tiles_view.start + tiles_view.hover : tiles_view.selected))
   {
      reveal_index = use_hover ? tiles_view.start + tiles_view.hover : tiles_view.selected;
      tiles_reveal_at = 0;
   }
   menu_tiles_viewport(info, true);
   menu_tile_rect(info,0,0,w,h,theme->background);
   if (measure)
   {
      if (tiles_view.marked_count)
         snprintf(title, sizeof(title), msg_hash_to_str(MSG_TILES_SELECTED),
               tiles_view.marked_count);
      else
         strlcpy(title,tiles_view.title,sizeof(title));
      menu_tile_clip(font,title,sizeof(title),menu_tiles_title_width(&tiles_view),header_scale);
      if (tiles_view.browser_status)
      {
         int left = tiles_view.rows == 1 && tiles_view.columns > 1 ? cw : 0;
         strlcpy(status, msg_hash_to_str((enum msg_hash_enums)tiles_view.browser_status),
               sizeof(status));
         if (w-left > 2*pad)
            menu_tile_clip(font,status,sizeof(status),w-left-2*pad,header_scale);
      }
   }
   if (last_selected != tiles_view.selected || last_total != tiles_view.total
         || last_unit != u || last_font != font || last_header_scale != header_scale)
   {
      snprintf(position,sizeof(position),"%u/%u",(unsigned)tiles_view.selected+1,
            (unsigned)tiles_view.total);
      menu_tile_clip(font,position,sizeof(position),2*u-pad,header_scale*0.8f);
      last_selected = tiles_view.selected;
      last_total = tiles_view.total;
      last_unit = u;
   }
   /* Parent Directory remains a normal tile. Keep status text outside
    * its hit target, even on a short, single-row display. */
   if (tiles_view.browser_status && tiles_view.total == 1)
   {
      int left = tiles_view.rows == 1 && tiles_view.columns > 1 ? cw : 0;
      int top  = left ? u : u+rh;
      if (w-left > 2*pad && h-top >= u/2)
         gfx_display_draw_text(font,status,(left+w)/2,(top+h)/2+u/8,
               info->dims,theme->hint,TEXT_ALIGN_CENTER,header_scale,false,0.0f,false);
   }
   pad = tiles_view.unit/4;
   /* Draw before either cell's contents so moving left or up cannot
    * cover the previous tile's icon or label. */
   moving = tiles_view.focus_dx != 0 || tiles_view.focus_dy != 0;
   if (moving)
   {
      unsigned target = (unsigned)(tiles_view.selected - tiles_view.start);
      int x = (int)((target % tiles_view.columns + tiles_view.focus_dx)*cw + 0.5f);
      int y = (int)((target / tiles_view.columns + tiles_view.focus_dy)*rh + 0.5f);
      if ((unsigned)tiles_view.hover < tiles_view.count && (unsigned)tiles_view.hover != target)
      {
         unsigned hover = (unsigned)tiles_view.hover;
         menu_tiles_highlight(info,hover%tiles_view.columns*cw,origin_y+(int)(hover/tiles_view.columns)*rh,
               cw,rh,theme->hover,false);
      }
      menu_tiles_highlight(info,x,origin_y+y,cw,rh,theme->selection,true);
   }
   for (i = 0; i < tiles_view.count; i++)
   {
      unsigned slot = menu_tile_slot(&tiles_view, i);
      const menu_tile_t *tile = &tiles_view.items[slot];
      int x = i%tiles_view.columns*cw, y = origin_y+(int)(i/tiles_view.columns)*rh;
      bool stacked = tiles_view.stacked;
      int unit = tiles_view.unit;
      int size = stacked ? MIN(rh-2*unit-pad,cw-2*pad) : MIN(rh-2*pad, unit*3/2);
      int top = y + (stacked ? pad : (rh-size)/2);
      int tx = x + (stacked ? pad : size+2*pad);
      int tw = cw - (stacked ? 2*pad : size+3*pad);
      int badge = tile->marked ? MIN(u, stacked ? size : tw/3) : 0;
      /* The logical selection follows visible rows. Do not flash a
       * new highlight under the finger each time a row enters. */
      bool scrolling = tiles_view.scrolling || tiles_view.bar_drag;
      bool selected = !scrolling && tiles_view.start+i == tiles_view.selected;
      unsigned press = !scrolling && i == tiles_view.pressed_entry ? tiles_view.feedback[TILE_ENTRY] : 0;
      unsigned text_color = selected ? theme->selected_text : theme->text;
      unsigned surface = selected ? theme->selection :
            (int)i == tiles_view.hover ? theme->hover : theme->background;
      uintptr_t texture = 0;
      bool live = tiles_view.start+i == tiles_view.selected && tiles_view.live &&
            retro_atomic_load_acquire_int(&tiles_view.live->status) == GFX_THUMBNAIL_STATUS_AVAILABLE;
      gfx_thumbnail_t *art = live ? tiles_view.live : &tiles_art[slot];
      bool preview = (tile->image || tile->movie || tile->music) &&
            retro_atomic_load_acquire_int(&art->status) == GFX_THUMBNAIL_STATUS_AVAILABLE;
      bool folder_preview = tiles_view.folder_previews && tile->folder && !tile->parent &&
            retro_atomic_load_acquire_int(&tiles_art[slot].status) == GFX_THUMBNAIL_STATUS_AVAILABLE;
      const menu_tile_icons_t *icons = (3 * (surface >> 16) +
            6 * ((surface >> 8) & 255) + (surface & 255) >= 1500)
            ? &menu_tile_dark_ink : &menu_tile_light_ink;
      if (!moving && (selected || (int)i == tiles_view.hover || press))
      {
         unsigned fill = press ? menu_tiles_mix_color(surface, text_color >> 8, press*12/200)
                               : surface;
         menu_tiles_highlight(info,x,y,cw,rh,fill,selected);
      }
      x += stacked ? (cw-size)/2 : pad;
      if (!preview && theme->icon_texture)
         texture = theme->icon_texture(theme->userdata,
               tile->parent ? FILE_TYPE_PARENT_DIRECTORY :
               tile->folder ? FILE_TYPE_DIRECTORY :
               tile->archive ? FILE_TYPE_CARCHIVE :
               tile->music ? FILE_TYPE_MUSIC :
               tile->movie ? FILE_TYPE_MOVIE :
               tile->image ? FILE_TYPE_IMAGE : FILE_TYPE_PLAIN);
      if (preview)
         gfx_thumbnail_draw_rounded(info->userdata,info->dims,art,stacked ? tx : x,top,
               VIDEO_SCALE_PACK(stacked ? tw : size,size),theme->draw_highlight ? unit/5 : 0);
      else if (texture)
      {
         unsigned rgb = tile->parent ? theme->accent :
               tile->folder ? icons->folder : tile->archive ? icons->archive :
               tile->music ? icons->music : tile->movie ? icons->video :
               tile->image ? icons->image : icons->file;
         int inset = 0;
         /* Reuse the rounded mask as a single tinted quad. Keep the
          * full folder silhouette behind any embedded preview. */
         if (theme->icon_backplate && !folder_preview && size >= 32)
         {
            uintptr_t mask = theme->icon_backplate;
            inset = size/6;
            menu_tile_quad(info,x,top,size,size,rgb,0.14f,&mask);
         }
         menu_tile_quad(info,x+inset,top+inset,size-2*inset,size-2*inset,rgb,1.0f,&texture);
         if (tile->archive && theme->zipper_icon)
         {
            uintptr_t zipper = theme->zipper_icon;
            menu_tile_quad(info,x+size/4,top,size-2*(size/4),size,
                  icons->zipper,1.0f,&zipper);
         }
         else if (tile->image && theme->landscape_icon)
         {
            uintptr_t landscape = theme->landscape_icon;
            menu_tile_quad(info,x,top,size,size,icons->image_ink,1.0f,&landscape);
         }
      }
      else if (tile->parent)
      {
         /* A stepped up arrow shares the grid's batched rectangles. */
         int d = MAX(1, size/12);
         int centre = x + size/2;
         int y0 = top + (size-9*d)/2;
         int j;
         for (j = 0; j < 5; j++)
            menu_tile_rect(info,centre-j*d-d/2,y0+j*d,(2*j+1)*d,d,theme->accent);
         menu_tile_rect(info,centre-d-d/2,y0+5*d,3*d,4*d,theme->accent);
      }
      else if (tile->folder)
      {
         menu_tile_rect(info,x,top+size/8,size*2/5,size/5,icons->tab);
         menu_tile_rect(info,x,top+size/4,size,size*5/8,icons->folder);
      }
      else if (tile->archive)
      {
         int d = MAX(1, size/14);
         int centre = x + size/2;
         int y0 = top + (size-12*d)/2;
         int j;
         menu_tile_rect(info,centre-5*d,y0,10*d,12*d,icons->archive);
         for (j = 0; j < 6; j++)
            menu_tile_rect(info,centre-2*d+(j&1)*d,y0+j*d,3*d,d,icons->zipper);
         menu_tile_rect(info,centre-2*d,y0+6*d,4*d,4*d,icons->zipper);
         menu_tile_rect(info,centre-d,y0+7*d,2*d,2*d,icons->archive);
      }
      else if (tile->music)
      {
         /* Beamed notes use the same batched rectangles as folders. */
         int d = MAX(1, size/14);
         int left = x + (size-11*d)/2;
         int y0 = top + (size-11*d)/2;
         unsigned ink = icons->music;
         menu_tile_rect(info,left+3*d,y0,8*d,2*d,ink);
         menu_tile_rect(info,left+3*d,y0+2*d,2*d,6*d,ink);
         menu_tile_rect(info,left+9*d,y0+2*d,2*d,5*d,ink);
         menu_tile_rect(info,left,y0+8*d,5*d,3*d,ink);
         menu_tile_rect(info,left+6*d,y0+7*d,5*d,3*d,ink);
      }
      else if (tile->image)
      {
         /* A landscape identifies images even when no preview is available. */
         int d = MAX(1, size/14);
         int left = x + (size-14*d)/2;
         int y0 = top + (size-11*d)/2;
         unsigned ink = icons->image_ink;
         menu_tile_rect(info,left,y0,14*d,11*d,icons->image);
         menu_tile_rect(info,left+2*d,y0+2*d,2*d,2*d,ink);
         menu_tile_rect(info,left+8*d,y0+5*d,2*d,d,ink);
         menu_tile_rect(info,left+7*d,y0+6*d,4*d,d,ink);
         menu_tile_rect(info,left+4*d,y0+6*d,d,d,ink);
         menu_tile_rect(info,left+3*d,y0+7*d,9*d,d,ink);
         menu_tile_rect(info,left+2*d,y0+8*d,11*d,d,ink);
      }
      else
      {
         menu_tile_rect(info,x+size/5,top+size/10,size*3/5,size*4/5,icons->file);
         menu_tile_rect(info,x+size/3,top+size/3,size/3,2,icons->file_ink);
         menu_tile_rect(info,x+size/3,top+size/2,size/3,2,icons->file_ink);
      }
      if (folder_preview)
         gfx_thumbnail_draw(info->userdata,info->dims,&tiles_art[slot],
               x+size/5,top+size/3,VIDEO_SCALE_PACK(size*3/5,size*5/12),
               GFX_THUMBNAIL_ALIGN_CENTRE,1,1,NULL);
      if (!live && tile->movie && preview && theme->play_icon &&
            (theme->play_backplate || theme->icon_backplate))
      {
         /* Anchor to the fitted poster, including portrait and letterboxed
          * videos. Keep the badge inside the shorter fitted dimension. */
         uintptr_t mask = theme->play_backplate ? theme->play_backplate : theme->icon_backplate;
         uintptr_t play = theme->play_icon;
         int width = stacked ? tw : size;
         int left = stacked ? tx : x;
         int diameter, margin;
         float pw, ph;
         int bx, by;
         gfx_thumbnail_get_draw_dimensions(&tiles_art[slot],
               VIDEO_SCALE_PACK(width,size),1.0f,&pw,&ph);
         diameter = MIN(unit/2, (int)MIN(pw,ph)*2/3);
         if (diameter >= 8)
         {
            margin = MAX(1, diameter/10);
            bx = left + (width+(int)pw)/2 - diameter - margin;
            by = top + (size+(int)ph)/2 - diameter - margin;
            bx = MAX(left,bx);
            by = MAX(top,by);
            menu_tile_quad(info,bx,by,diameter,diameter,0x101418,0.90f,&mask);
            menu_tile_quad(info,bx,by,diameter,diameter,0xFFFFFF,1.0f,&play);
         }
      }
      else if (!live && tile->movie && !texture)
      {
         /* Mark videos even while a poster is pending or unavailable. */
         int d = MAX(1, MIN(size/3, unit/2)/10);
         int bx = (stacked ? tx+tw : x+size) - 10*d;
         int by = top + size*5/6 - 9*d;
         menu_tile_rect(info,bx,by,10*d,9*d,0x79E1DB);
         if (theme->play_icon && !theme->icon_backplate)
         {
            uintptr_t play = theme->play_icon;
            menu_tile_quad(info,bx,by,10*d,9*d,0x181A1E,1.0f,&play);
         }
         else
         {
            int j;
            for (j = 0; j < 4; j++)
               menu_tile_rect(info,bx+(3+j)*d,by+(1+j)*d,d,(7-2*j)*d,0x181A1E);
         }
      }
      {
         int baseline = stacked ? top+size+3*pad
            : y+rh/2+unit/7 - (tile->bytes ? pad : 0);
         enum text_alignment align = stacked ? TEXT_ALIGN_CENTER : TEXT_ALIGN_LEFT;
         char text[sizeof(tile->name)+3];
         const char *name = tile->name;
         const menu_tile_lines_t *line = &lines[slot];
         if (stacked)
            tx += tw/2;
         else if (badge > 0)
            tw -= badge + badge/6;
         if (measure)
            menu_tile_measure(&lines[slot],tile,font,tw,scale);
         if (line->wrapped)
         {
            memcpy(text,name,line->split);
            text[line->split] = '\0';
            gfx_display_draw_text(font,text,tx,stacked ? baseline : baseline-pad,info->dims,
                  text_color,align,scale,false,0.0f,false);
            baseline += stacked ? 2*pad : pad;
            name += line->tail;
            if (line->clipped)
            {
               memcpy(text,name,line->keep);
               memcpy(text+line->keep,"...",4);
               if (use_hover && (int)i == tiles_view.hover && theme->draw_highlight &&
                     !tiles_view.sort.open && !press && !moving)
                  hovered_file = (int)i;
               name = !scrolling && hovered_file != (int)i && tiles_view.start+i == reveal_index && line->keep
                     ? menu_tile_reveal(font,name,line->keep,tw,scale,
                           info->frame_time,&tiles_reveal_at) : text;
            }
         }
         if (tw > 0)
            gfx_display_draw_text(font,name,tx,baseline,info->dims,
                  text_color,align,scale,false,0.0f,false);
         if (tile->bytes && tw > 0)
            gfx_display_draw_text(font,line->detail,tx,baseline+2*pad,info->dims,
                  selected ? theme->selected_hint : theme->hint,align,scale*0.82f,false,0.0f,false);
      }
      if (badge > 0)
      {
         int left = (i % tiles_view.columns + 1) * cw - badge - badge/6;
         int top_mark = y + badge/6;
         uintptr_t check = theme->check_icon;
         unsigned ink = theme->selected_text >> 8;
         menu_tiles_surface(info, left, top_mark, badge, badge, badge/2, theme->selection);
         if (check)
         {
            /* The procedural mask includes transparent margins. */
            int bleed = badge/8;
            menu_tile_quad(info, left-bleed, top_mark-bleed, badge+2*bleed,
                  badge+2*bleed, ink, 1.0f, &check);
         }
         else
         {
            /* Trace both diagonals at display resolution without a texture. */
            int j, stroke = MAX(1, badge/8);
            for (j = 0; j < badge*2/3; j++)
               menu_tile_rect(info, left+badge/6+j,
                     top_mark+badge*2/3-abs(j-badge/5), 1, stroke, ink);
         }
      }
   }
   /* Paint the fixed header last so partially visible tiles stay behind
    * it even on drivers without a hardware scissor. */
   pad = u/4;
   menu_tile_rect(info,0,0,w,u,theme->header);
   {
      unsigned level = tiles_view.feedback[TILE_BACK];
      unsigned ink = theme->header_text;
      if (theme->draw_highlight)
      {
         bool focused = tiles_view.header_focus == -3;
         if (level || focused)
         {
            int side = MAX(1, u * 5 / 6);
            int inset = (u - side) / 2;
            unsigned opacity = level <= 100 ? (8 * level + 50) / 100
                  : 8 + (4 * (level - 100) + 50) / 100;
            if (focused)
            {
               int ring = MAX(1, u / 24);
               menu_tiles_surface(info, inset - ring, inset - ring,
                     side + 2 * ring, side + 2 * ring, side / 2 + ring, ink >> 8);
               opacity = 12;
            }
            menu_tiles_surface(info, inset, inset, side, side, side / 2,
                  menu_tiles_mix_color(theme->header, ink >> 8, opacity));
         }
      }
      else if (level)
      {
         menu_tile_rect(info,0,0,u,u,menu_tiles_button_color(TILE_BACK));
         if (level >= 50)
            ink = (theme->button_icon << 8) | 255;
      }
      if (theme->back_icon)
      {
         uintptr_t back = theme->back_icon;
         menu_tile_quad(info,0,0,u,u,ink >> 8,1.0f,&back);
      }
      else
         gfx_display_draw_text(font,"<",pad,u*7/10,info->dims,
               ink,TEXT_ALIGN_LEFT,header_scale,false,0.0f,false);
   }
   {
      bool trail = menu_tiles_draw_path(font,info,u*7/10,header_scale,theme->header_text,-1);
      if (tiles_view.search_depth)
      {
         uintptr_t icon = theme->clear_icon;
         unsigned bg = menu_tiles_button_color(TILE_CLEAR);
         menu_tiles_button_surface(info,u,0,u,MENU_TILES_CLEAR_BUTTON,bg);
         if (icon)
            menu_tile_quad(info,u+u/6,u/6,u*2/3,u*2/3,tiles_button_fg,1.0f,&icon);
         else
            gfx_display_draw_text(font,"X",u+u/2,u*7/10,info->dims,
                  (tiles_button_fg << 8) | 255,TEXT_ALIGN_CENTER,header_scale,false,0.0f,false);
      }
      if (!trail && menu_tiles_title_width(&tiles_view) > 0)
         gfx_display_draw_text(font,title,tiles_view.search_depth ? 2*u+u/6 : u,
               u*7/10,info->dims,theme->header_text,TEXT_ALIGN_LEFT,header_scale,false,0.0f,false);
      if (w >= 10*u && !tiles_view.browser_status)
         gfx_display_draw_text(font,position,w-(3+tiles_view.sort.available+tiles_view.search_button)*u,u*7/10,
               info->dims,theme->counter,TEXT_ALIGN_LEFT,header_scale*0.8f,false,0.0f,false);
   }
   if (measure || file_tip.part != hovered_file || (hovered_file >= 0 && tiles_view.scrolling))
   {
      file_tip.part = hovered_file;
      file_tip.rows = 0;
      if (hovered_file >= 0)
      {
         unsigned slot = menu_tile_slot(&tiles_view,hovered_file);
         int left = hovered_file%tiles_view.columns*cw;
         int top = origin_y+hovered_file/(int)tiles_view.columns*rh;
         int gap = tiles_view.unit/6;
         int below = top+rh+gap;
         menu_tiles_layout_tip(info,font,scale,&file_tip,
               tiles_view.items[slot].name,left,u+gap,tiles_view.unit,gap);
         if (below+file_tip.rows*file_tip.line+3*gap <= h)
            file_tip.y = below;
         else
            file_tip.y = MAX(u+gap,top-file_tip.rows*file_tip.line-3*gap);
      }
   }
   measure = false;
   last_font = font;
   last_scale = scale;
   last_header_scale = header_scale;
   if (tiles_view.total > tiles_view.rows * tiles_view.columns)
   {
      int height, travel;
      int top = menu_tiles_thumb(&tiles_view, &height, &travel);
      int width = tiles_view.bar_width;
      if (theme->draw_scrollbar)
         theme->draw_scrollbar(theme->userdata, info, w, top, width, height,
               tiles_view.bar_drag, tiles_view.scrolling);
      else
      {
         int side = tiles_view.bar_drag ? width + width/2 :
               tiles_view.scrolling ? width : MAX(1, width*2/3);
         menu_tiles_surface(info,w-side,top,side,height,side/2,
               tiles_view.bar_drag ? theme->accent : theme->scrollbar);
      }
   }
   menu_tiles_draw_transition(info,theme->background);
   menu_tiles_draw_tip(info,font,header_scale,theme->header_text,&tile_tip);
   if (tiles_view.dragging_file)
   {
      int inset = u/6;
      int width, left, top;
      char name[256];
      strlcpy(name, tiles_view.drag_name, sizeof(name));
      menu_tile_clip(font, name, sizeof(name), w-4*inset, header_scale);
      width = font_driver_get_message_width((void*)font, name, strlen(name), header_scale) + 2*inset;
      left = MAX(inset, MIN(w-width-inset, tiles_view.drag_x-width/2));
      top = MAX(inset, tiles_view.drag_y-u-inset);
      menu_tiles_surface(info, left, top, width, u, inset, theme->header_text >> 8);
      gfx_display_draw_text(font, name, left+inset, top+u*7/10, info->dims,
            (theme->header << 8) | 255, TEXT_ALIGN_LEFT, header_scale, false, 0.0f, false);
   }
   else
      menu_tiles_draw_tip(info,font,scale,theme->header_text,&file_tip);
   menu_tiles_draw_button(info);
   if (tiles_view.header_focus && (!theme->draw_highlight
         || tiles_view.header_focus <= TILE_PATH_HIT))
   {
      int id = tiles_view.header_focus;
      int left = 0, width = u, line = MAX(2,u/16);
      if (id <= TILE_PATH_HIT)
      {
         int part = TILE_PATH_HIT-id;
         if (part+1 < tile_bar_view.count)
         {
            left = tile_bar_view.part[part].left;
            width = tile_bar_view.part[part].width;
         }
      }
      else if (id == MENU_TILES_CLEAR_BUTTON) left = u;
      else if (id == MENU_TILES_SEARCH_BUTTON) left = w-3*u;
      else if (id == MENU_TILES_SORT_BUTTON) left = w-2*u;
      else if (id == -2) left = w-u;
      menu_tile_rect(info,left+width/8,u-line,width*3/4,line,theme->header_text >> 8);
   }
   menu_tiles_draw_cursor(info,cursor,cursor_size);
   menu_tiles_viewport(info, false);
   return true;
}
