#ifdef HAVE_OVERLAY
#include "../ozone_net_layout.h"
#endif

/* Included by ozone.c. The launcher owns no playlist or navigation stack. */
static const struct
{
   unsigned shape;
   enum msg_hash_enums label;
   unsigned color;
} ozone_home_style[OZ_HOME_COUNT] = {
   { OZONE_TAB_TEXTURE_MAIN_MENU, MENU_ENUM_LABEL_VALUE_HISTORY_TAB, 0x6886DB },
   { OZONE_SHAPE_PLAY, MENU_ENUM_LABEL_VALUE_RESUME_CONTENT, 0x21AA91 },
   { OZONE_SHAPE_FOLDER, MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_LIST, 0x368DE8 },
   { OZONE_TAB_TEXTURE_CONTENTLESS_CORES, MENU_ENUM_LABEL_VALUE_CORE_LIST, 0x765BDC },
   { OZONE_TAB_TEXTURE_SCAN_CONTENT, MENU_ENUM_LABEL_VALUE_ADD_TAB, 0x28A98B },
   { OZONE_SHAPE_PLAYLIST, MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB, 0xEE8C36 },
   { OZONE_TAB_TEXTURE_FAVORITES, MENU_ENUM_LABEL_VALUE_FAVORITES_TAB, 0xE2A220 },
   { OZONE_TAB_TEXTURE_HISTORY, MENU_ENUM_LABEL_VALUE_HISTORY_TAB, 0x348FAC },
#ifdef HAVE_NETWORKING
#if defined(HAVE_PYROWAVE) || defined(HAVE_FFMPEG) || defined(HAVE_RECORD_MEDIACODEC)
   { OZONE_TAB_TEXTURE_NETWORK, MSG_OZONE_NETPLAY_STREAMING, 0x9766E4 },
#else
   { OZONE_TAB_TEXTURE_NETWORK, MENU_ENUM_LABEL_VALUE_NETPLAY_TAB, 0x9766E4 },
#endif
#else
   { 0, MSG_UNKNOWN, 0 },
#endif
   { OZONE_SHAPE_RELOAD, MENU_ENUM_LABEL_VALUE_ONLINE_UPDATER, 0x30AE79 },
   { OZONE_TAB_TEXTURE_SETTINGS, MENU_ENUM_LABEL_VALUE_SETTINGS_TAB, 0x8693A6 },
   { OZONE_SHAPE_SHUTDOWN, MENU_ENUM_LABEL_VALUE_QUIT_RETROARCH, 0xED5860 },
   { OZONE_TAB_TEXTURE_MAIN_MENU, MENU_ENUM_LABEL_VALUE_OZONE_CLASSIC_MENU, 0x5395BA },
   { OZONE_SHAPE_HOME_CIRCLE, MSG_UNKNOWN, 0 },
   { OZONE_SHAPE_HOUSE, MENU_ENUM_LABEL_VALUE_OZONE_LAYOUT_HOME, 0 },
   { OZONE_SHAPE_GRID_BUTTON, MENU_ENUM_LABEL_VALUE_OZONE_SHOW_MORE, 0 },
   { OZONE_SHAPE_PLAYLIST, MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB, 0x368DE8 },
   { OZONE_SHAPE_CARD, MSG_UNKNOWN, 0 },
   { OZONE_SHAPE_GRID_FILTER, MENU_ENUM_LABEL_VALUE_FILTER, 0 },
   { OZONE_SHAPE_GRID_SORT, MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_SORT, 0 },
   { OZONE_SHAPE_RENAME, MENU_ENUM_LABEL_VALUE_OZONE_EDIT_HOME, 0x53B7B0 },
   { OZONE_SHAPE_HOME_ROUNDED, MSG_UNKNOWN, 0 },
   { OZONE_SHAPE_OVERLAY, MSG_OZONE_OVERLAY_HOME, 0x28B8A4 },
   { OZONE_SHAPE_VIDEO_VIEWS, MSG_OZONE_VIDEO_VIEWS, 0x397ACB },
   { OZONE_SHAPE_VIEW_FULL, MENU_ENUM_LABEL_VALUE_VIDEO_SCREEN_PAGE_FULLSCREEN, 0x47A2FF },
   { OZONE_SHAPE_VIEW_MENU, MSG_OZONE_VIEW_MENU, 0x28C8A1 },
   { OZONE_SHAPE_VIEW_QUEUE, MSG_OZONE_VIEW_QUEUE, 0xAE89FF },
   { OZONE_SHAPE_VIEW_GAME, MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_SPLIT_GAME, 0xFFAB42 },
   { OZONE_SHAPE_VIEW_SWAP, MENU_ENUM_LABEL_VALUE_MEDIA_PLAYER_SWAP_PANES, 0x50CAD9 },
   { OZONE_SHAPE_VIEW_PREVIOUS, MENU_ENUM_LABEL_VALUE_MEDIA_TIP_PREVIOUS, 0x28C8A1 },
   { OZONE_SHAPE_VIEW_NEXT, MENU_ENUM_LABEL_VALUE_MEDIA_TIP_NEXT, 0x28C8A1 },
   { OZONE_SHAPE_VIEW_STEREO, MENU_ENUM_LABEL_VALUE_VIDEO_STEREO_SETTINGS, 0xAE89FF },
   { OZONE_SHAPE_MIXER, MSG_UNKNOWN, 0xF5A44A },
   { OZONE_SHAPE_PAUSE, MSG_OZONE_VIEW_PAUSE, 0xED7086 },
   { OZONE_SHAPE_CHECK, MSG_UNKNOWN, 0 },
   { OZONE_TAB_TEXTURE_IMAGE, MENU_ENUM_LABEL_VALUE_IMAGES_TAB, 0x28C8A1 }
};

/* The owning slot alone uploads and frees the mask. */
static unsigned ozone_home_icon_slot(unsigned id)
{
   if (id == OZ_HOME_MENU)
      return OZ_HOME_RECENT;
   if (id == OZ_HOME_COLLECTION)
      return OZ_HOME_LIBRARY;
   return id;
}

/* Bake three poses once. Frame zero preserves the original still for
 * reduced motion and while the other uploads are pending. */
static void ozone_home_scene_pixels(uint32_t *pixels, unsigned scene, unsigned frame)
{
   static const int glow[] = {0, 25, -25};
   unsigned seed = 43 + 37 * scene;
   int x, y;
   for (y = 0; y < 82; y++)
   {
      uint32_t *row = pixels + y * 128;
      for (x = 0; x < 128; x++)
      {
         int dx = x - (scene & 1 ? 83 : 45);
         int dy = y - 41;
         int ridge = 52 + abs((x + 11 * (int)scene) % 52 - 26) / 2;
         int near_y = 63 + abs((x + 19 * (int)scene) % 64 - 32) / 3;
         unsigned a;
         seed = seed * 1664525u + 1013904223u;
         a = 10 + y;
         if ((seed >> 24) < 3 && y < 48)
         {
            unsigned phase = (seed >> 16) % ARRAY_SIZE(glow);
            a = 205 + glow[(phase + frame) % ARRAY_SIZE(glow)] - glow[phase];
         }
         if (dx * dx + dy * dy < 420 && (dy < 0 || dy % 5 < 3))
            a = 255;
         if (scene & 2)
            ridge = 46 + (int)((37u * (x / 8 + scene)) % 21);
         if (y >= ridge)
            a = scene & 2 && x % 4 == 1 && y % 5 < 2 ? 150 : 38;
         if (y >= near_y)
            a = 12;
         if (y > 73 && y % 3 && abs(dx) < 9 + (int)(seed >> 27))
            a = 125;
         row[x] = (a << 24) | 0xffffffu;
      }
   }
   for (x = 82 * 128; x < 128 * 128; x++)
      pixels[x] = 0xffffffu;
}

/* Build one coverage map per landscape. Values 0..2 encode star
 * phases, below the darkest sky (9). Opaque scenery hides stars. */
#define OZONE_HOME_DETAIL_PIXELS (164 * 256)
static void ozone_home_detailed_map(uint8_t *map, unsigned scene)
{
   unsigned seed = 43 + 37 * scene;
   int sun = scene & 1 ? 166 : 90;
   int x, y;
   for (x = 0; x < 256; x++)
   {
      int dx = x - sun;
      int u = x + 23 * (int)scene;
      int peak = 89 + abs(u % 103 - 51) / 2 + abs(u % 17 - 8) / 2;
      int ridge = 109 + abs((u + 31) % 119 - 59) / 3 + abs(u % 29 - 14) / 3;
      int shore = 133 + abs((u + 16) % 97 - 48) / 4;
      int tree = 5 + (u / 7 * 13 % 9) - abs(u % 7 - 3) * 3;
      int tower = 97 + (int)((u / 11 * 37u) % 32);
      int roof = tower - (u % 11 == 5 ? 7 : u % 11 < 3 ? 0 : 3);
      for (y = 0; y < 164; y++)
      {
         int dy = y - 81;
         int r2 = dx * dx + dy * dy;
         unsigned a = 9 + y / 2;
         seed = seed * 1664525u + 1013904223u;
         if (y >= 147)
         {
            int distance = abs(dx + (y * 13 % 9) - 4);
            a = 17 + (164 - y);
            if (y % 3 && distance < 13 + (int)(seed >> 26))
               a = 180 - distance * 2 + (int)(seed & 15);
            else if ((seed >> 26) == 0)
               a += 18;
         }
         else if (y >= shore || y >= shore - tree)
            a = 13;
         else if ((scene & 2) && y >= roof)
            a = y > tower && u % 11 < 9 && u % 3 && y % 4 < 2
                  && (seed >> 30) ? 148 : 34;
         else if (!(scene & 2) && y >= ridge)
            a = y < ridge + 2 ? 65 : 38;
         else if (y >= peak)
            a = y < peak + 2 ? 103 : 69;
         else if (r2 < 1681 && (dy < 0 || dy % 8 < 7 - dy / 10))
            a = 255;
         else if (y < 87 && (seed >> 24) < 2)
            a = (seed >> 16) % OZONE_HOME_SCENE_FRAMES;
         else if (r2 < 6400)
         {
            unsigned halo = (6400 - r2) / 64;
            a += halo * halo / 105;
         }
         map[y * 256 + x] = (uint8_t)a;
      }
   }
}

static unsigned ozone_home_star_glow(unsigned phase, unsigned frame)
{
   static const unsigned glow[OZONE_HOME_SCENE_FRAMES] = {185, 245, 145};
   return glow[(phase + frame) % OZONE_HOME_SCENE_FRAMES];
}

/* The threaded mask loader accepts coverage directly and expands it
 * in place if necessary. Match menu_icon_reduce_mask's box averages
 * before queuing so the fallback allocation fits the final size. */
static void ozone_home_detail_coverage(uint8_t *dst, const uint8_t *map,
      unsigned frame, unsigned side)
{
   uint8_t palette[256];
   unsigned i, x, y;
   for (i = 0; i < OZONE_HOME_SCENE_FRAMES; i++)
      palette[i] = (uint8_t)ozone_home_star_glow(i, frame);
   for (; i < ARRAY_SIZE(palette); i++)
      palette[i] = (uint8_t)i;

   i = 0;
   if (side == 256)
   {
      for (; i < OZONE_HOME_DETAIL_PIXELS; i++)
         dst[i] = palette[map[i]];
   }
   else if (side == 128)
   {
      for (y = 0; y < 164; y += 2)
         for (x = 0; x < 256; x += 2)
         {
            const uint8_t *p = map + y * 256 + x;
            unsigned sum = palette[p[0]] + palette[p[1]]
                  + palette[p[256]] + palette[p[257]];
            dst[i++] = (uint8_t)((sum + 2) >> 2);
         }
   }
   else
   {
      for (y = 0; y < 164; y += 4)
         for (x = 0; x < 256; x += 4)
         {
            unsigned j, sum = 0;
            for (j = 0; j < 4; j++)
            {
               const uint8_t *p = map + (y + j) * 256 + x;
               sum += palette[p[0]] + palette[p[1]] + palette[p[2]] + palette[p[3]];
            }
            dst[i++] = (uint8_t)((sum + 8) >> 4);
         }
   }
   memset(dst + i, 0, side * side - i);
}

static void ozone_home_detailed_pixels(uint32_t *pixels,
      const uint8_t *map, unsigned frame)
{
   uint32_t palette[256];
   unsigned i;
   for (i = 0; i < OZONE_HOME_SCENE_FRAMES; i++)
      palette[i] = (ozone_home_star_glow(i, frame) << 24) | 0xffffffu;
   for (; i < ARRAY_SIZE(palette); i++)
      palette[i] = (i << 24) | 0xffffffu;
   for (i = 0; i < OZONE_HOME_DETAIL_PIXELS; i++)
      pixels[i] = palette[map[i]];
   for (; i < 256 * 256; i++)
      pixels[i] = 0xffffffu;
}

/* Small, reusable pixel landscapes for titles with no local art.
 * A white coverage map lets the renderer vary ink per game. */
static void ozone_home_scenes(ozone_home_t *h, unsigned needed)
{
   unsigned scene, frame;
   bool detailed = h->detailed_landscapes;
   bool rgba = gfx_surface_wants_rgba();
   unsigned frames = h->still_landscapes ? 1 : OZONE_HOME_SCENE_FRAMES;
   unsigned side = detailed ? 256 : 128;
   unsigned limit = menu_icon_limit(0);
   unsigned queued_side = detailed && (limit == 64 || limit == 128) ? limit : side;
   menu_icon_batch_t *batch = NULL;
   uint32_t *scratch = NULL;
   uint8_t *map = detailed ? (uint8_t*)malloc(OZONE_HOME_DETAIL_PIXELS) : NULL;
   if (detailed && !map)
      return;

   /* Queued uploads already own a canvas. Only reserve batch storage
    * for direct uploads, and allocate serial scratch on first use. */
   if (!video_driver_thread_wrapper_active())
      batch = menu_icon_batch_begin(side * side, false, true);
   for (scene = 0; scene < ARRAY_SIZE(h->scenes); scene++)
   {
      if (!(needed & (1u << scene)))
         continue;
      if (map)
         ozone_home_detailed_map(map, scene);
      for (frame = 0; frame < frames; frame++)
      {
         struct texture_image image = {0};
         gfx_surface_t *surface = gfx_surface_still(&h->scenes[scene][frame], TEXTURE_FILTER_NEAREST);
         uint32_t *owned, *pixels;
         if (!surface)
            goto cleanup;
         if (surface->handle || surface->inflight)
            continue;
         owned = ozone_queued_pixels(surface, queued_side);
         if (!owned && !batch && !scratch)
         {
            scratch = (uint32_t*)malloc(side * side * sizeof(*scratch));
            if (!scratch)
               goto cleanup;
         }
         pixels = owned ? owned : menu_icon_batch_pixels(batch, scratch);
         if (owned && detailed)
         {
            ozone_home_detail_coverage((uint8_t*)owned, map, frame, queued_side);
            image.width = image.height = queued_side;
            image.pixels = owned;
            image.supports_rgba = rgba;
            if (!gfx_surface_take_coverage(surface, &image))
               image_texture_free(&image);
            continue;
         }
         if (detailed)
            ozone_home_detailed_pixels(pixels, map, frame);
         else
            ozone_home_scene_pixels(pixels, scene, frame);
         image.width = image.height = side;
         image.pixels = pixels;
         image.supports_rgba = rgba;
         if (owned)
         {
            surface->menu_mask = 1;
            ozone_submit_owned(surface, &image, 0);
         }
         else
            menu_icon_batch_submit(batch, surface, &image, limit);
      }
      h->scene_mask |= 1u << scene;
   }
cleanup:
   free(map);
   menu_icon_batch_end(batch);
   free(scratch);
}

static int ozone_home_tab(const ozone_handle_t *ozone, unsigned tab)
{
   unsigned i;
   for (i = 0; i <= ozone->system_tab_end; i++)
      if (ozone->tabs[i] == tab)
         return (int)i;
   return -1;
}


static void ozone_home_add(ozone_home_t *h, bool lower, enum ozone_home_id id,
      int index, const char *label)
{
   ozone_home_item_t *item;
   if (index < 0 || (lower ? h->shortcuts >= ARRAY_SIZE(h->dock)
                           : h->count >= ARRAY_SIZE(h->tiles)))
      return;
   item = lower ? &h->dock[h->shortcuts++] : &h->tiles[h->count++];
   item->id = id;
   item->index = (unsigned)index;
   item->seed = 0;
   if (label)
   {
      const unsigned char *ch = (const unsigned char*)label;
      while (*ch)
         item->seed = 33 * item->seed + *ch++;
   }
   strlcpy(item->label, string_is_empty(label)
         ? msg_hash_to_str(ozone_home_style[id].label) : label, sizeof(item->label));
}

static void ozone_home_clear_covers(ozone_home_t *h)
{
   unsigned i;
   if (!h->covers)
      return;
   gfx_thumbnail_cancel_pending_requests();
   for (i = 0; i < OZONE_HOME_PAGE; i++)
      gfx_thumbnail_reset(&h->covers[i]);
   free(h->covers);
   h->covers = NULL;
}

/* One resumable reader, one metadata view, and an exclusive end offset
 * per source (History first). No library scan runs on the carousel. */
typedef struct ozone_home_catalog
{
   playlist_t *view, *source;
   playlist_parse_t *reader;
   playlist_dedup_t *seen;
   unsigned *ends;
   unsigned tab, tabs;
   size_t next;
   bool done;
} ozone_home_catalog_t;

static void ozone_home_catalog_stop(ozone_home_catalog_t *c)
{
   playlist_parse_abort(c->reader);
   playlist_free(c->source);
   playlist_dedup_free(c->seen);
   c->reader = NULL;
   c->source = NULL;
   c->seen = NULL;
   c->done = true;
}

static void ozone_home_clear_catalog(ozone_home_t *h)
{
   ozone_home_catalog_t *c = h->catalog;
   ozone_home_clear_covers(h);
   free(h->browser.order);
   free(h->browser.choices);
   h->browser.order = NULL;
   h->browser.choices = NULL;
   h->browser.choice_count = h->browser.filter = 0;
   h->browser.reading = h->browser.dirty = false;
   if (c)
   {
      ozone_home_catalog_stop(c);
      playlist_free(c->view);
      free(c->ends);
      free(c);
      h->catalog = NULL;
   }
}

static void ozone_home_clear_view(ozone_home_t *h)
{
   ozone_home_clear_catalog(h);
   free(h->browser.sources);
   memset(&h->browser, 0, sizeof(h->browser));
}

/* The parent owns the mixed catalog and its filter/sort indexes while
 * the child reads just one playlist, including games also in History. */
static void ozone_home_leave_collection(ozone_home_t *h)
{
   ozone_home_clear_view(h);
   h->browser = h->parent;
   h->catalog = h->parent_catalog;
   memset(&h->parent, 0, sizeof(h->parent));
   h->parent_catalog = NULL;
   h->page_start = h->collection - 1;
   h->collection = h->tile = 0;
   h->active = false;
}

static void ozone_home_clear(ozone_home_t *h)
{
   /* Returning from the native manager rebuilds the playlist tiles. */
   bool lists = h->grid && h->browser.lists;
   if (h->return_depth)
      h->grid = false;
   h->return_count = h->return_depth = 0;
   h->grid_game_running = false;
   h->context.count = 0;
   h->context.editing = false;
   h->dock_press_time = 0;
   if (h->collection)
      ozone_home_leave_collection(h);
   ozone_home_clear_view(h);
   h->browser.lists = lists;
}

/* The grid owns its catalog. Release GPU resources across a game
 * switch, but retain the selection and filters until Quick Menu closes. */
static void ozone_home_suspend(ozone_home_t *h)
{
   if (h->return_depth && !h->return_count)
      ozone_home_clear_covers(h);
   else
      ozone_home_clear(h);
}

static bool ozone_catalog_budget(void *data)
{
   return cpu_features_get_time_usec() < *(retro_time_t*)data;
}

/* A single playlist has a native order. Multiple selected playlists
 * share one alphabetical view. Leave the saved sort choice untouched. */
static unsigned ozone_grid_effective_sort(const ozone_grid_t *b)
{
   return !b->sort && b->selected > 1 ? 1 : b->sort;
}

static playlist_t *ozone_home_catalog_step(ozone_handle_t *ozone,
      const settings_t *settings, playlist_t *history)
{
   ozone_home_t *h = &ozone->home;
   ozone_home_catalog_t *c = h->catalog;
   retro_time_t deadline;
   if (!c)
   {
      /* History is reordered on launch. Keep its original display order
       * even when there are no other playlists to merge. */
      if (!ozone->horizontal_list.size && !history)
         return NULL;
      c = (ozone_home_catalog_t*)calloc(1, sizeof(*c));
      if (!c)
         return history;
      h->catalog = c;
      c->tab = h->collection;
      c->tabs = h->collection ? h->collection : (unsigned)ozone->horizontal_list.size;
      c->ends = (unsigned*)calloc(c->tabs + 1, sizeof(*c->ends));
      c->view = playlist_view_new();
      if (!h->collection)
         c->seen = playlist_dedup_init();
      if (!c->ends || !c->view || (!h->collection && !c->seen))
      {
         ozone_home_catalog_stop(c);
         playlist_free(c->view);
         c->view = NULL;
      }
   }
   if (c->done)
      return c->view ? c->view : history;
   deadline = cpu_features_get_time_usec() + 1500;
   do
   {
      const char *name = NULL;
      playlist_t *source = history;
      /* Rebuild from the selected files before deduplication. History
       * may otherwise hide the only copy of a game in a checked list. */
      if (h->browser.selected && (!c->tab || c->tab > h->browser.source_count
               || !h->browser.sources[c->tab - 1]))
         source = NULL;
      else if (c->tab)
      {
         if (c->tab > ozone->horizontal_list.size)
            goto finish;
         name = ozone->horizontal_list.list[c->tab - 1].path;
         if (!c->source && !string_is_empty(name)
               && string_is_equal_noncase(path_get_extension(name), "lpl"))
         {
            if (!c->reader)
            {
               playlist_config_t cfg = {0};
               cfg.capacity = COLLECTION_SIZE;
               cfg.old_format = settings->bools.playlist_use_old_format;
               cfg.compress = settings->bools.playlist_compression;
               cfg.fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
               playlist_config_set_base_content_directory(&cfg,
                     settings->bools.playlist_portable_paths
                     ? settings->paths.directory_menu_content : NULL);
               fill_pathname_join(cfg.path, settings->paths.directory_playlist,
                     name, sizeof(cfg.path));
               c->reader = playlist_parse_begin(&cfg);
            }
            if (c->reader)
            {
               if (!playlist_parse_step(c->reader, ozone_catalog_budget, &deadline))
                  return c->view;
               c->source = playlist_parse_end(c->reader);
               c->reader = NULL;
            }
         }
         source = c->source;
      }
      while (source && c->next < playlist_size(source))
      {
         const struct playlist_entry *e = NULL;
         bool duplicate;
         playlist_get_index(source, c->next++, &e);
         duplicate = !e || string_is_empty(e->path)
               || (!h->collection && playlist_dedup_check_add(c->seen, c->view, e->path, true));
         /* Preserve native History indexes, including duplicate paths. */
         if (e && (!duplicate || !c->tab))
         {
            struct playlist_entry copy = *e;
            if (string_is_empty(e->core_path) || string_is_equal(e->core_path, "DETECT"))
            {
               copy.core_path = (char*)playlist_get_default_core_path(source);
               copy.core_name = (char*)playlist_get_default_core_name(source);
            }
            if (!playlist_view_append(c->view, &copy, name))
               goto finish;
         }
         c->ends[c->tab] = (unsigned)playlist_size(c->view);
         if (!(c->next % 32) && !ozone_catalog_budget(&deadline))
            return c->view;
      }
      c->ends[c->tab] = (unsigned)playlist_size(c->view);
      playlist_free(c->source);
      c->source = NULL;
      c->next = 0;
      if (++c->tab > c->tabs)
         goto finish;
   } while (ozone_catalog_budget(&deadline));
   return c->view;
finish:
   h->browser.dirty = *h->browser.query || ozone_grid_effective_sort(&h->browser) != 0;
   ozone_home_catalog_stop(c);
   return c->view;
}

static bool ozone_home_root(const ozone_handle_t *ozone)
{
   return ozone->depth == 1 && !ozone->categories_selection_ptr
         && !(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && !menu_entries_search_get_terms() && !menu_settings_search_active();
}

/* Only explicit Home controls may switch out of the classic list. */
static bool ozone_home_link_visible(const ozone_handle_t *ozone)
{
   return !config_get_ptr()->uints.menu_ozone_main_menu_layout
         && ozone->depth == 1 && !ozone->more_open
         && ((ozone->home.classic && !ozone->categories_selection_ptr)
            || (!ozone->show_sidebar && ozone->categories_selection_ptr)
            || (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
         && !(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS))
         && !menu_entries_search_get_terms() && !menu_settings_search_active();
}

static bool ozone_home_start_available(const ozone_handle_t *ozone)
{
   return !ozone->categories_selection_ptr
         && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
         && ozone_home_link_visible(ozone);
}

static void ozone_home_return(ozone_handle_t *ozone)
{
   ozone->home.classic = false;
   if (ozone->categories_selection_ptr)
      ozone_sidebar_goto(ozone, 0);
   ozone->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
}

/* The position in this table is the saved key, independent of which
 * features this build includes. Digits follow the adaptive defaults,
 * upper/lower case letters explicitly show/hide a shortcut. */
static const enum ozone_home_id ozone_home_shortcut_ids[OZONE_HOME_SHORTCUTS] = {
   OZ_HOME_LOAD, OZ_HOME_LIBRARY, OZ_HOME_HISTORY, OZ_HOME_FAVORITES,
   OZ_HOME_NETPLAY, OZ_HOME_UPDATE, OZ_HOME_SETTINGS, OZ_HOME_MENU, OZ_HOME_QUIT,
   OZ_HOME_OVERLAYS, OZ_HOME_VIDEO_VIEWS
};

static void ozone_home_apply_dock(ozone_home_t *h, bool kiosk)
{
   unsigned i;
   h->shortcuts = 0;
   for (i = 0; i < OZONE_HOME_SHORTCUTS; i++)
   {
      const ozone_home_shortcut_t *s = &h->shortcuts_order[i];
      if (s->visible)
      {
         ozone_home_add(h, true, s->id, s->index < 0 ? INT_MAX : s->index, NULL);
         h->dock[h->shortcuts - 1].shape = menu_home_button_shape(
               config_get_ptr()->uints.ozone_home_button_shapes, menu_home_slot(s->key));
      }
   }
   if (!kiosk)
   {
      ozone_home_add(h, true, OZ_HOME_EDIT, 0, NULL);
      h->dock[h->shortcuts - 1].shape = MENU_HOME_CIRCLE;
   }
   h->button = MIN(h->button, h->shortcuts - 1);
}

static void ozone_home_build_dock(ozone_handle_t *ozone, const menu_rows_t *rows,
      const settings_t *settings, bool games, bool recent)
{
   ozone_home_t *h = &ozone->home;
   bool kiosk = settings->bools.kiosk_mode_enable;
   const char *order = kiosk ? "" : settings->arrays.ozone_home_shortcuts;
   unsigned used = 0, next = 0, count = 0;
   bool add_views;
   /* -1 means the native action is available without a classic row.
    * -2 excludes unavailable or restricted items from the editor. */
   if (!*order)
      order = MENU_HOME_DEFAULT_ORDER;
   /* Older docks have no Video Views key. Insert it before Settings
    * without disturbing an explicit position or visibility choice. */
   add_views = !strchr(order, 'K') && !strchr(order, 'k');
   /* Ignore unknown and duplicate keys, then append missing defaults. */
   while (count < OZONE_HOME_SHORTCUTS)
   {
      char key;
      unsigned slot;
      ozone_home_shortcut_t *s;
      if (add_views && *order && menu_home_slot(*order) == 6)
      {
         key = 'K';
         add_views = false;
      }
      else
         key = *order ? *order++ : MENU_HOME_DEFAULT_ORDER[next++];
      slot = menu_home_slot(key);
      if (slot >= OZONE_HOME_SHORTCUTS || (used & (1u << slot)))
         continue;
      used |= 1u << slot;
      s = &h->shortcuts_order[count++];
      s->id = ozone_home_shortcut_ids[slot];
      s->key = key;
      s->visible = true;
      s->index = 0;
      switch (s->id)
      {
         case OZ_HOME_LOAD:
            s->index = menu_main_row(rows, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
            s->visible = games && s->index >= 0;
            break;
         case OZ_HOME_LIBRARY:
            s->visible = recent || ozone->horizontal_list.size;
            break;
         case OZ_HOME_HISTORY:
            s->index = settings->bools.history_list_enable
                  ? ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY) : -2;
            s->visible = !recent;
            break;
         case OZ_HOME_FAVORITES:
            s->visible = ozone_home_tab(ozone, OZONE_SYSTEM_TAB_FAVORITES) >= 0;
            break;
         case OZ_HOME_NETPLAY:
#ifdef HAVE_NETWORKING
            s->index = ozone_home_tab(ozone, OZONE_SYSTEM_TAB_NETPLAY);
#else
            s->index = -2;
#endif
            break;
         case OZ_HOME_UPDATE:
#if defined(HAVE_NETWORKING) && defined(HAVE_ONLINE_UPDATER)
            s->index = menu_main_row(rows, MENU_ENUM_LABEL_ONLINE_UPDATER);
#else
            s->index = -2;
#endif
            break;
         case OZ_HOME_OVERLAYS:
#ifdef HAVE_OVERLAY
            if (kiosk || (ozone_home_tab(ozone, OZONE_SYSTEM_TAB_SETTINGS) < 0
                     && !string_is_empty(settings->paths.menu_content_show_settings_password)))
               s->index = -2;
            /* A saved nine-button dock predates Overlays. Keep it
             * unchanged until this shortcut is explicitly enabled. */
            if (*settings->arrays.ozone_home_shortcuts && key == '9'
                  && !strchr(settings->arrays.ozone_home_shortcuts, key))
               s->key = key = 'j';
#else
            s->index = -2;
#endif
            break;
         case OZ_HOME_VIDEO_VIEWS:
            if (kiosk || (ozone_home_tab(ozone, OZONE_SYSTEM_TAB_SETTINGS) < 0
                     && !string_is_empty(settings->paths.menu_content_show_settings_password)))
               s->index = -2;
            break;
         case OZ_HOME_SETTINGS:
            s->visible = ozone_home_tab(ozone, OZONE_SYSTEM_TAB_SETTINGS) >= 0;
            if (!s->visible && !string_is_empty(settings->paths.menu_content_show_settings_password))
               s->index = -2;
            break;
         case OZ_HOME_QUIT:
            s->index = menu_main_row(rows, MENU_ENUM_LABEL_QUIT_RETROARCH);
            break;
         default:
            break;
      }
      if (s->index < 0)
         s->visible = false;
      s->default_visible = s->visible;
      if (key >= 'A' && s->index != -2)
         s->visible = key < 'a';
   }
   ozone_home_apply_dock(h, kiosk);
}

static void ozone_home_build(ozone_handle_t *ozone, const menu_rows_t *rows,
      const settings_t *settings)
{
   ozone_home_t *h = &ozone->home;
   int load = menu_main_row(rows, MENU_ENUM_LABEL_LOAD_CONTENT_LIST);
   int library = menu_main_row(rows, MENU_ENUM_LABEL_PLAYLISTS_TAB);
   int history = ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY);
   playlist_t *pl = history >= 0 && settings->bools.history_list_enable
         ? g_defaults.content_history : NULL;
   size_t i, n = pl ? MIN(playlist_size(pl), OZONE_HOME_RECENT) : 0;
   const char *active = runloop_content_loaded() ? path_get(RARCH_PATH_CONTENT) : NULL;
   h->browser.source_drag = h->browser.tracking = h->browser.scrolling = false;
   h->count = h->shortcuts = 0;
   h->press = -1;
   h->pointer_pos = ozone->pointer.pos;
   if (!string_is_empty(active) && settings->bools.quick_menu_show_resume_content)
      ozone_home_add(h, false, OZ_HOME_RESUME,
            menu_main_row(rows, MENU_ENUM_LABEL_CONTENT_SETTINGS), path_basename(active));
   for (i = 0; i < n; i++)
   {
      const struct playlist_entry *e = NULL;
      playlist_get_index(pl, i, &e);
      if (!e || string_is_empty(e->path))
         continue;
      if (h->count && h->tiles[0].id == OZ_HOME_RESUME && string_is_equal(active, e->path))
         continue;
      ozone_home_add(h, false, OZ_HOME_RECENT, (int)i,
            string_is_empty(e->label) ? path_basename(e->path) : e->label);
   }
   ozone_home_build_dock(ozone, rows, settings, h->count != 0, n != 0);
   if (!h->count)
   {
      ozone_home_add(h, false, OZ_HOME_LOAD, load, NULL);
      ozone_home_add(h, false, OZ_HOME_CORE, menu_main_row(rows, MENU_ENUM_LABEL_CORE_LIST), NULL);
      ozone_home_add(h, false, OZ_HOME_IMPORT, ozone_home_tab(ozone, OZONE_SYSTEM_TAB_ADD), NULL);
   }
   if (n || ozone->horizontal_list.size)
      ozone_home_add(h, false, OZ_HOME_GRID, 0, NULL);
   else
      ozone_home_add(h, false, OZ_HOME_LIBRARY, library, NULL);
   if (!h->count)
      ozone_home_add(h, false, OZ_HOME_MENU, 0, NULL);
   h->tile = MIN(h->tile, h->count - 1);
   h->last_time = 0;
}

static void ozone_home_move(ozone_home_t *h, int delta, bool wrap);
#include "ozone_grid.h"

/* Interpolate the cell pitch independently of the number of whole
 * cells that fit. Keep the slider stationary throughout a drag. */
static void ozone_home_grid_layout(ozone_handle_t *ozone, unsigned dims)
{
   static const unsigned wide[][2] = {{10,5}, {8,4}, {6,3}, {4,2}};
   static const unsigned standard[][2] = {{9,6}, {7,4}, {5,3}, {4,2}};
   static const unsigned portrait[][2] = {{5,10}, {4,8}, {3,6}, {2,4}};
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   int w = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   int start = ozone->dimensions.header_height;
   int body = height - start - ozone->dimensions.footer_height;
   int reserved;
   int gap = MAX(4, MIN(w, body) / 42);
   const unsigned (*layout)[2] = w < height ? portrait :
         w * 2 >= height * 3 ? wide : standard;
   retro_time_t now = menu_driver_get_current_time();
   float target = ozone_grid_target(b);
   float spacing = ozone_grid_value(b, 1);
   float sidebar = b->lists ? 0.0f : ozone_grid_value(b, 2);
   float blend = b->zoom_time && now >= b->zoom_time && !ozone->reduce_motion
         ? 1.0f - expf(-(now - b->zoom_time) / 55000.0f) : 1.0f;
   unsigned lo, hi, visible;
   float t, cols, rows, pitch, left;

   b->zoom_time = now;
   b->zoom += (target - b->zoom) * blend;
   if (fabsf(target - b->zoom) < 0.001f)
      b->zoom = target;
   lo = (unsigned)b->zoom;
   hi = MIN(3u, lo + 1);
   t = b->zoom - lo;
   cols = layout[lo][0] * (1.0f - t) + layout[hi][0] * t;
   rows = layout[lo][1] * (1.0f - t) + layout[hi][1] * t;

   b->bottom = height - ozone->dimensions.footer_height;
   b->tab_w = MAX(1, MIN(w * 2 / 5, start * 4));
   b->tab_x = w / 2 - b->tab_w;
   b->tab_y = MAX(start, MIN(height / 10, 44));
   h->top = b->tab_y + MAX(36, MAX(2 * gap, start * 2 / 3));
   b->source_h = MAX(1, MIN(start / 2, body / 10));
   b->source_y = h->top;
   b->visible_sources = MAX(0, b->bottom - b->source_y) / b->source_h;
   b->source_count = !h->collection && ozone->horizontal_list.size
         ? (unsigned)ozone->horizontal_list.size : 0;
   if (b->source_drag && (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
      ozone_source_drag(h, VIDEO_POS_Y(ozone->pointer.pos), now);
   ozone_source_tick(b, now, ozone->reduce_motion);
   b->source_w = b->source_count && b->visible_sources && !b->lists
         ? MIN(w / 3, MAX(w / 5, start * 3)) : 0;
   if (b->source_w && sidebar == 0.0f)
      b->source_w = 0;
   else if (b->source_w && sidebar >= 2.0f && sidebar <= 6.0f)
      b->source_w = (int)(w * (sidebar + 1.0f) / 20.0f + 0.5f);
   if (!b->source_w && b->focus == OZ_GRID_SOURCES)
      b->focus = OZ_GRID_TILES;
   reserved = b->source_w;
   pitch = MIN((w - reserved - 4 * gap) / cols,
         (b->bottom - h->top) / (rows + 0.2f));
   h->columns = (unsigned)cols;
   h->pitch = MAX(4, (int)roundf(pitch));
   gap = MAX(3, h->pitch / 22);
   if (spacing >= 0.0f && spacing <= 10.0f)
      gap = MIN(h->pitch - 1, MAX(1, gap * (int)spacing / 4));
   h->size = h->pitch - gap;
   /* Reserve both clipped edges. */
   visible = MAX(1, (b->bottom - h->top + gap) / h->pitch);
   h->page_size = h->columns * MIN(visible, OZONE_HOME_PAGE / h->columns - 2);
   left = (w + reserved - (int)h->columns * h->pitch + gap) * 0.5f;
   b->grid_left += (left - b->grid_left) * blend;
   h->left = (int)roundf(MAX((float)reserved, MIN(b->grid_left, 2 * left - reserved)));
   b->zoom_pad = MAX(1, MIN((h->top - b->tab_y) / 2, w / 20));
   b->zoom_w = MAX(1, MIN(w / 5, b->zoom_pad * 6));
   b->zoom_x = (w - b->zoom_w) / 2;
   b->zoom_y = (h->top + b->tab_y) / 2;
   b->zoom_shape = MENU_HOME_CIRCLE;
   b->zoom_track = 0;
   b->zoom_margin = b->zoom_x - 2 * b->zoom_pad;
#ifdef HAVE_HOME_PLACEMENT
   if (!b->lists)
   {
      b->zoom_shape = menu_grid_slider_layout(w, b->tab_y, b->bottom, b->zoom_pad,
            &b->zoom_x, &b->zoom_y, &b->zoom_w, &b->zoom_track);
      if (!b->zoom_w && b->focus == OZ_GRID_ZOOM)
         b->focus = OZ_GRID_FILTER;
   }
#endif
   b->line = MAX(1, MIN(b->tab_y, body / 8));
   b->menu_w = MAX(1, MIN(w - 2 * gap, b->line * 9));
   b->menu_x = MAX(gap, (b->zoom_margin - b->menu_w) / 2);
   if (b->popup == OZ_GRID_SORT)
      b->menu_x = w - b->menu_x - b->menu_w;
   b->menu_y = MAX(start, MIN(h->top, b->bottom - 7 * b->line));
   h->diameter = h->size / 3;
}

/* Only the visible page owns tiles and thumbnails. Indexes into the
 * mixed-source view stay absolute across page and orientation changes. */
static void ozone_home_grid_page(ozone_handle_t *ozone, playlist_t *pl,
      const menu_rows_t *rows)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   unsigned games = b->order ? b->matches : (unsigned)playlist_size(pl);
   unsigned i, absolute = h->page_start + h->tile;
   int library = menu_main_row(rows, MENU_ENUM_LABEL_PLAYLISTS_TAB);
#ifdef HAVE_NETWORKING
   /* Instant page changes (including reduced motion) have no glide. */
   h->grid_settled = menu_driver_get_current_time() + 250000;
#endif
   h->total = b->lists ? (unsigned)ozone->horizontal_list.size + (library >= 0) : games;
   absolute = MIN(absolute, h->total ? h->total - 1 : 0);
   h->page_start -= h->page_start % h->columns;
   if (absolute < h->page_start)
      h->page_start = absolute / h->columns * h->columns;
   if (absolute >= h->page_start + h->page_size)
      h->page_start = (absolute / h->columns + 1) * h->columns - h->page_size;
   h->tile = absolute - h->page_start;
   h->first = h->count = h->shortcuts = 0;
   if (h->press != OZ_GRID_ZOOM)
      h->press = -1;
   h->lower = false;
   for (i = h->page_start; i < h->total && h->count < h->page_size + 2 * h->columns; i++)
   {
      unsigned idx = i;
      if (!b->lists)
      {
         const struct playlist_entry *e = NULL;
         if (b->order)
            idx = b->reading ? ((const ozone_grid_row_t*)b->order)[i].index
                  : ((const unsigned*)b->order)[i];
         playlist_get_index(pl, idx, &e);
         ozone_home_add(h, false, OZ_HOME_RECENT, idx,
               e && !string_is_empty(e->label) ? e->label :
               e && !string_is_empty(e->path) ? path_basename(e->path) : NULL);
      }
      else if (idx < ozone->horizontal_list.size)
      {
         const char *name = ozone->horizontal_list.list[idx].alt;
         if (string_is_empty(name))
            name = ozone->horizontal_list.list[idx].path;
         ozone_home_add(h, false, OZ_HOME_COLLECTION,
               ozone->system_tab_end + 1 + idx, name);
      }
      else
         ozone_home_add(h, false, OZ_HOME_LIBRARY, library, NULL);
   }
}

/* Home and All Games are mutually exclusive. Share their gesture
 * samples, but keep the horizontal position in tile units. */
static void ozone_home_snap(ozone_home_t *h, float glide)
{
   float end = (float)(h->count - h->columns);
   h->first = (unsigned)roundf(MAX(0.0f, MIN(end, h->scroll + glide)));
   h->tile = MAX(h->first, MIN(h->tile, h->first + h->columns - 1));
}

static void ozone_home_drag(ozone_home_t *h, int x, int y)
{
   ozone_grid_t *b = &h->browser;
   int dx = VIDEO_POS_X(h->press_pos) - x;
   int motion = dx - b->drag_pixels;
   retro_time_t now = menu_driver_get_current_time();
   float dt = MAX(1000, now - b->sample_time);
   float end = (float)(h->count - h->columns);
   float delta, speed;

   if (!b->scrolling && (abs(dx) <= MAX(4, h->pitch / 40)
         || abs(dx) <= abs(VIDEO_POS_Y(h->press_pos) - y)))
      return;

   h->lower = false;
   h->dragged = b->scrolling = true;
   /* Consume even the excess at an edge so reversing responds immediately. */
   b->drag_pixels = dx;
   delta = MAX(-h->scroll, MIN(end - h->scroll, (float)motion / h->pitch));
   h->scroll += delta;
   ozone_home_snap(h, 0.0f);

   /* Filter in tiles per second. A pause drains momentum and a reversal
    * discards the old direction without delaying the finger. */
   speed = delta * 1000000.0f / dt;
   if (speed * b->velocity < 0 || (motion && !delta))
      b->velocity = 0;
   b->velocity += (speed - b->velocity) * (1.0f - expf(-dt / 40000.0f));
   b->sample_time = now;
}

static void ozone_home_layout(ozone_handle_t *ozone, unsigned dims)
{
   ozone_home_t *h = &ozone->home;
   int w = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   int start = ozone->dimensions.header_height;
   int body = height - start - ozone->dimensions.footer_height;
   int gap = MAX(4, MIN(w, body) / 42);
   bool portrait = height > w;
   unsigned capacity = portrait ? 2 : w > body * 5 / 2 ? 5 : 4;
   int scale = menu_home_scale(config_get_ptr()->uints.ozone_home_thumbnail_size);
   int base, fit;
   retro_time_t now = menu_driver_get_current_time();
   float blend = h->last_time && !ozone->reduce_motion
         ? MIN(1.0f, (now - h->last_time) / 70000.0f) : 1.0f;
   unsigned focus_index = h->lower ? OZONE_HOME_PAGE + h->button : h->tile;
   if (h->focus_index != focus_index)
   {
      h->focus_index = focus_index;
      h->focus = 0.0f;
   }
   h->focus += (1.0f - h->focus) * blend;
   h->last_time = now;
   if (h->grid)
      return;
   h->browser.zoom_time = 0;
#ifdef HAVE_HOME_PLACEMENT
   if (h->editing_canvas)
      scale = menu_home_preview_scale();
#endif
   menu_home_dock_layout(w, height, start, ozone->dimensions.footer_height,
         h->shortcuts, &h->dock_columns, &h->step, &h->diameter,
         &h->dock_x, &h->dock_y, &h->row_step);
   h->columns = MIN(capacity, h->count);
   base = MIN(body * 46 / 100, (w - gap * 4) / (int)h->columns - gap);
   h->size = MAX(1, MIN(w - 4 * gap, base * scale / 100));
   /* Reserve the editor toolbar and the subtitle above the dock, even
    * when the theme has a short header or a second row of shortcuts. */
   if (scale > 100)
      h->size = MAX(base, MIN(h->size, h->dock_y - 3 * gap - height * 17 / 100));
   if (scale != 100)
   {
      fit = (w - gap) / (h->size + gap);
      h->columns = MIN(h->count, (unsigned)MAX(1, fit));
   }
   h->pitch = h->size + gap;
   h->left = (w - (int)h->columns * h->pitch + gap) / 2;
   h->top = start + body * (portrait ? 32 : 37) / 100 - h->size / 2;
   if (scale > 100)
      h->top = MAX(height * 17 / 100, MIN(h->top - (h->size - base) / 3,
               h->dock_y - 3 * gap - h->size));
   if (h->browser.tracking)
   {
      h->scroll = MIN(h->scroll, (float)(h->count - h->columns));
      if (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         ozone_home_drag(h, VIDEO_POS_X(ozone->pointer.pos), VIDEO_POS_Y(ozone->pointer.pos));
      return;
   }
   h->first = MIN(h->first, MIN(h->tile, h->count - h->columns));
   if (h->tile >= h->first + h->columns)
      h->first = h->tile + 1 - h->columns;
   h->scroll += (h->first - h->scroll) * (h->editing_canvas ? 1.0f : blend);
   if (fabsf(h->first - h->scroll) < 0.002f)
      h->scroll = (float)h->first;
}

static int ozone_home_tile_x(const ozone_home_t *h, unsigned i)
{
   if (h->grid)
      return h->left + (int)(i % h->columns) * h->pitch;
   return h->left + (int)roundf(((float)i - h->scroll) * h->pitch);
}

static int ozone_home_button_x(const ozone_home_t *h, unsigned i)
{
   unsigned column = i % h->dock_columns;
   unsigned count = MIN(h->dock_columns, h->shortcuts - i + column);
   return h->dock_x + (int)(h->dock_columns - count) * h->step / 2
         + (int)column * h->step;
}

static int ozone_home_button_y(const ozone_home_t *h, unsigned i)
{
   return h->dock_y + (int)(i / h->dock_columns) * h->row_step;
}

/* The same rectangles drive rendering, hover, press and release. */
static int ozone_home_hit(const ozone_home_t *h, int x, int y)
{
   unsigned i;
   if (h->grid)
   {
      int dx = x - h->left, dy = y - h->top;
      int control = ozone_grid_hit(h, x, y);
      if (control >= 0)
         return control;
      if (y < h->top || y >= h->browser.bottom)
         return -1;
      dy += h->browser.offset;
      if (dx < 0 || dy < 0 || dx / h->pitch >= (int)h->columns
            || dx % h->pitch >= h->size || dy % h->pitch >= h->size)
         return -1;
      i = (dy / h->pitch) * h->columns + dx / h->pitch;
      return i < h->count ? (int)i : -1;
   }
   if (y >= h->top && y < h->top + h->size)
      for (i = 0; i < h->count; i++)
      {
         int left = ozone_home_tile_x(h, i);
         if (x >= left && x < left + h->size)
            return (int)i;
      }
   for (i = 0; i < h->shortcuts; i++)
   {
      int left = ozone_home_button_x(h, i);
      int top  = ozone_home_button_y(h, i);
      if (x >= left && x < left + h->step && y >= top && y < top + h->step)
         return (int)(h->count + i);
   }
   return -1;
}

static void ozone_home_focus(ozone_home_t *h, int hit)
{
   if (hit < 0)
      return;
   if (h->grid)
   {
      if (hit >= OZ_GRID_CHOICE && !h->browser.popup)
      {
         h->browser.cursor = hit - OZ_GRID_CHOICE;
         h->browser.focus = OZ_GRID_SOURCES;
      }
      else if (hit >= OZ_GRID_CHOICE)
         h->browser.choice = hit - OZ_GRID_CHOICE;
      else if (hit >= OZ_GRID_GAMES && hit != OZ_GRID_DISMISS)
         h->browser.focus = hit;
      if (hit >= OZ_GRID_GAMES)
         return;
      h->browser.focus = 0;
      if ((unsigned)hit >= h->page_size)
         return;
   }
   h->lower = (unsigned)hit >= h->count;
   if (h->lower)
      h->button = (unsigned)hit - h->count;
   else
      h->tile = (unsigned)hit;
}

enum
{
   OZ_GRID_FADE_START = 150000,
   OZ_GRID_SWITCH = 210000,
   OZ_GRID_READY = 300000,
   OZ_SETTINGS_PRESS_LEAD = 100000,
   OZ_SETTINGS_OUT = 100000,
   OZ_SETTINGS_IN = 140000,
   OZ_DOCK_PRESS = OZ_SETTINGS_PRESS_LEAD + OZ_SETTINGS_OUT
};

static void ozone_home_enter_grid(ozone_home_t *h)
{
   h->active = false;
   ozone_home_clear(h);
   h->grid = true;
   h->browser.lists = false;
   h->browser.pending_favorites = h->lower && h->dock[h->button].id == OZ_HOME_FAVORITES;
   h->saved_tile = h->tile;
   h->saved_lower = h->lower;
   h->page_start = h->tile = 0;
}

/* Track displacement from the press so small movements accumulate and
 * the release event cannot scroll a second time after a live drag. */
static void ozone_grid_drag(ozone_home_t *h, int x, int y, bool swipe)
{
   ozone_grid_t *b = &h->browser;
   int dy = VIDEO_POS_Y(h->press_pos) - y;
   int dx = VIDEO_POS_X(h->press_pos) - x;
   retro_time_t now = menu_driver_get_current_time();
   int motion = dy - b->drag_pixels;

   if (!b->scrolling && !swipe &&
         (abs(dy) <= MAX(4, h->pitch / 40) || abs(dy) <= abs(dx)))
      return;

   b->scrolling = true;
   h->dragged = true;
   if (motion)
   {
      float dt = MAX(1000, now - b->sample_time);
      float speed = motion * 1000000.0f / dt;
      b->velocity += (speed - b->velocity) * (1.0f - expf(-dt / 40000.0f));
      b->sample_time = now;
      b->destination += motion;
      b->drag_pixels = dy;
   }
}

/* Keep the fractional row separate from the page of visible entries. */
static bool ozone_grid_scroll(ozone_home_t *h, bool reduce_motion)
{
   ozone_grid_t *b = &h->browser;
   retro_time_t now = menu_driver_get_current_time();
   float dt = MAX(0, now - b->scroll_time);
   unsigned last = h->total > h->page_size
         ? (h->total - h->page_size + h->columns - 1) / h->columns : 0;
   float limit = (float)last * h->pitch;
   unsigned start;
   b->scroll_time = now;
   b->destination += b->scroll_rows * h->pitch;
   b->scroll_rows = 0;
   b->destination = MIN(limit, MAX(0.0f, b->destination));
   b->position += (b->destination - b->position) * (reduce_motion ? 1.0f :
         1.0f - expf(-dt / (b->scrolling ? 12000.0f : 65000.0f)));
   if (fabsf(b->destination - b->position) < 0.5f)
      b->position = b->destination;
   start = (unsigned)roundf(b->position) / h->pitch;
   b->offset = (int)roundf(b->position) % h->pitch;
   start *= h->columns;
   if (start == h->page_start)
      return false;
   b->focus = OZ_GRID_TILES;
   h->page_start = start;
   h->tile = MIN(h->tile, h->total - start - 1);
   return true;
}

static unsigned ozone_cover_slot(const ozone_home_t *h, unsigned i)
{
   return h->grid ? (h->page_start + i) % OZONE_HOME_PAGE : i;
}

static unsigned ozone_home_scene_index(const ozone_home_t *h, unsigned i)
{
   return (h->tiles[i].seed >> 5) % ARRAY_SIZE(h->scenes);
}

/* Cover streaming includes prefetch rows. Only the visible cards need
 * placeholders, including partial tiles during a swipe. */
static unsigned ozone_home_needed_scenes(const ozone_home_t *h, int width, unsigned cached)
{
   unsigned i, needed = 0;
   if (!h->active || !h->columns || !h->size)
      return 0;
   for (i = 0; i < h->count; i++)
   {
      int x;
      unsigned bit;
      if (h->tiles[i].id != OZ_HOME_RECENT)
         continue;
      bit = 1u << ozone_home_scene_index(h, i);
      if ((cached | needed) & bit)
         continue;
      if (h->covers && h->covers[ozone_cover_slot(h, i)].status == GFX_THUMBNAIL_STATUS_AVAILABLE)
         continue;
      x = ozone_home_tile_x(h, i);
      if (x + h->size <= 0 || x >= width)
         continue;
      if (h->grid)
      {
         int y = h->top + (int)(i / h->columns) * h->pitch - h->browser.offset;
         if (y >= h->browser.bottom || y + h->size <= h->top)
            continue;
      }
      needed |= bit;
   }
   return needed;
}

static void ozone_home_prepare_scenes(ozone_handle_t *ozone,
      const settings_t *settings, int width)
{
   ozone_home_t *h = &ozone->home;
   bool detailed = settings->bools.ozone_home_detailed_landscapes;
   bool replace;
   unsigned needed;
#ifdef HAVE_HOME_PLACEMENT
   if (h->active && h->editing_canvas)
      detailed = menu_home_preview_detailed();
#endif
   replace = h->detailed_landscapes != detailed || h->still_landscapes != ozone->reduce_motion;
   if (!replace && h->scene_mask == (1u << ARRAY_SIZE(h->scenes)) - 1)
      return;
   needed = ozone_home_needed_scenes(h, width, replace ? 0 : h->scene_mask);
   if (!needed && !(replace && h->scene_mask))
      return;

#ifdef HAVE_THREADS
   /* Only change the surface slots between frames. */
   video_thread_wait_idle();
#endif
   if (replace)
   {
      /* A still may share a driver texture array with animated layers. */
      ozone_home_free_scenes(h);
      h->detailed_landscapes = detailed;
      h->still_landscapes = ozone->reduce_motion;
   }
   if (needed)
      ozone_home_scenes(h, needed);
}

/* History entries may lack a database and share a basename (EBOOT.BIN).
 * Key Home overrides by the complete content path, independent of order. */
static bool ozone_home_art_path(playlist_t *pl, size_t index, char *out)
{
   const struct playlist_entry *entry = NULL;
   const char *root = config_get_ptr()->paths.directory_thumbnails;
   const unsigned char *p;
   uint64_t hash = UINT64_C(14695981039346656037);
   char name[64];
   playlist_get_index(pl, index, &entry);
   if (!entry || string_is_empty(entry->path) || !*root)
      return false;
   for (p = (const unsigned char*)entry->path; *p; p++)
      hash = (hash ^ *p) * UINT64_C(1099511628211);
   snprintf(name, sizeof(name), "Home/%08x%08x.png",
         (unsigned)(hash >> 32), (unsigned)hash);
   return strlen(root) + strlen(name) + 2 <= PATH_MAX_LENGTH
         && fill_pathname_join(out, root, name, PATH_MAX_LENGTH);
}

/* PS3 artwork sits beside PARAM.SFO and USRDIR, PS4 in sce_sys.
 * PS3_DISC.SFB points to the disc root, one level above PS3_GAME. */
static bool ozone_home_playstation_art(playlist_t *pl, size_t index,
      bool icon, char *out)
{
   const char *name = icon ? "sce_sys/icon0.png" : "sce_sys/pic1.png";
   const struct playlist_entry *entry = NULL;
   const char *base;
   bool disc, sfo;
   size_t prefix;
   playlist_get_index(pl, index, &entry);
   if (!entry || string_is_empty(entry->path))
      return false;
   base = path_basename(entry->path);
   disc = string_is_equal_case_insensitive(base, "PS3_DISC.SFB");
   sfo = string_is_equal_case_insensitive(base, "PARAM.SFO");
   if ((!disc && !sfo && !string_is_equal_case_insensitive(base, "EBOOT.BIN"))
         || strstr(entry->path, "://") || path_contains_compressed_file(entry->path))
      return false;
   prefix = base - entry->path;
   if (disc)
      name = icon ? "PS3_GAME/ICON0.PNG" : "PS3_GAME/PIC1.PNG";
   else if (sfo)
      name = icon ? "ICON0.PNG" : "PIC1.PNG";
   else if (prefix >= STRLEN_CONST("USRDIR/"))
   {
      size_t parent = prefix - STRLEN_CONST("USRDIR/");
      if ((!parent || PATH_CHAR_IS_SLASH(entry->path[parent - 1]))
            && string_starts_with_case_insensitive(entry->path + parent, "USRDIR"))
      {
         prefix = parent;
         name = icon ? "ICON0.PNG" : "PIC1.PNG";
      }
   }
   if (prefix + strlen(name) >= PATH_MAX_LENGTH)
      return false;
   memcpy(out, entry->path, prefix);
   strlcpy(out + prefix, name, PATH_MAX_LENGTH - prefix);
   return true;
}

enum ozone_home_command
{
   OZ_GAME_RUN, OZ_GAME_FAVORITE, OZ_GAME_PLAYLIST, OZ_GAME_CORE,
   OZ_GAME_INFO, OZ_GAME_MORE, OZ_GAME_BACK, OZ_GAME_RESUME,
   OZ_LIST_OPEN, OZ_LIST_MANAGE, OZ_LIST_RENAME, OZ_LIST_REFRESH,
   OZ_LIST_DELETE, OZ_LIST_CONFIRM
};

static const struct
{
   enum msg_hash_enums label, action;
   unsigned icon;
} ozone_home_commands[] = {
   { MENU_ENUM_LABEL_VALUE_RUN, MENU_ENUM_LABEL_RUN,
      OZONE_ENTRIES_ICONS_TEXTURE_RUN },
   { MENU_ENUM_LABEL_VALUE_ADD_TO_FAVORITES_PLAYLIST, MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST,
      OZONE_ENTRIES_ICONS_TEXTURE_ADD_FAVORITE },
   { MENU_ENUM_LABEL_VALUE_ADD_TO_PLAYLIST, MENU_ENUM_LABEL_ADD_TO_PLAYLIST,
      OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST },
   { MENU_ENUM_LABEL_VALUE_SET_CORE_ASSOCIATION, MENU_ENUM_LABEL_SET_CORE_ASSOCIATION,
      OZONE_ENTRIES_ICONS_TEXTURE_CORE },
   { MENU_ENUM_LABEL_VALUE_INFORMATION, MENU_ENUM_LABEL_INFORMATION,
      OZONE_ENTRIES_ICONS_TEXTURE_INFO },
   { MENU_ENUM_LABEL_VALUE_OZONE_SHOW_MORE, MSG_UNKNOWN,
      OZONE_ENTRIES_ICONS_TEXTURE_QUICKMENU },
   { MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK, MSG_UNKNOWN,
      OZONE_ENTRIES_ICONS_TEXTURE_CLOSE },
   { MENU_ENUM_LABEL_VALUE_RESUME_CONTENT, MENU_ENUM_LABEL_RUN,
      OZONE_ENTRIES_ICONS_TEXTURE_RUN },
   { MSG_OZONE_CONFIRM_OPEN, MSG_UNKNOWN, OZONE_ENTRIES_ICONS_TEXTURE_PLAYLIST },
   { MENU_ENUM_LABEL_VALUE_MANAGE, MSG_UNKNOWN, OZONE_ENTRIES_ICONS_TEXTURE_SETTINGS },
   { MENU_ENUM_LABEL_VALUE_RENAME_ENTRY, MSG_UNKNOWN, OZONE_ENTRIES_ICONS_TEXTURE_RENAME },
   { MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_REFRESH_PLAYLIST,
      MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST, OZONE_ENTRIES_ICONS_TEXTURE_RELOAD },
   { MENU_ENUM_LABEL_VALUE_DELETE_PLAYLIST, MSG_UNKNOWN, OZONE_ENTRIES_ICONS_TEXTURE_CLOSE },
   { MENU_ENUM_LABEL_VALUE_DELETE_PLAYLIST, MENU_ENUM_LABEL_DELETE_PLAYLIST,
      OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK }
};

static const char *ozone_home_playlist_file(ozone_handle_t *ozone, unsigned hit)
{
   ozone_home_t *h = &ozone->home;
   unsigned index;
   const char *file;
   if (!h->grid || !h->browser.lists || hit >= h->count
         || h->tiles[hit].id != OZ_HOME_COLLECTION)
      return NULL;
   index = h->tiles[hit].index - ozone->system_tab_end - 1;
   if (index >= ozone->horizontal_list.size)
      return NULL;
   file = ozone->horizontal_list.list[index].path;
   if (string_is_empty(file) || strpbrk(file, "/\\:")
         || !string_is_equal_noncase(path_get_extension(file), "lpl")
         || strlen(file) >= sizeof(h->context.playlist))
      return NULL;
   return file;
}

static bool ozone_home_edit(ozone_handle_t *ozone, unsigned button)
{
   ozone_home_t *h = &ozone->home;
   ozone_home_context_t *p = &h->context;
   unsigned i;
   if (h->grid || button >= h->shortcuts || config_get_ptr()->bools.kiosk_mode_enable)
      return false;
   memset(p, 0, sizeof(*p));
   p->editing = true;
   p->opened = menu_driver_get_current_time();
   p->pointer = ozone->pointer.pos;
   p->press = h->press = -1;
   h->lower = true;
   h->button = button;
   for (i = 0; i < OZONE_HOME_SHORTCUTS; i++)
   {
      if (h->shortcuts_order[i].index == -2)
         continue;
      if (h->shortcuts_order[i].id == h->dock[button].id)
         p->selection = p->count;
      p->items[p->count++] = i;
   }
   p->shortcuts = p->count;
#ifdef HAVE_HOME_PLACEMENT
   p->count++; /* Advanced Edit */
#endif
   p->count += 2; /* Reset and Back */
   return true;
}

static void ozone_home_edit_input(ozone_handle_t *ozone, enum menu_action action)
{
   ozone_home_t *h = &ozone->home;
   ozone_home_context_t *p = &h->context;
   settings_t *settings = config_get_ptr();
   char *order = settings->arrays.ozone_home_shortcuts;
   unsigned i, row = p->selection;
   if (settings->bools.kiosk_mode_enable || action == MENU_ACTION_CANCEL
         || action == MENU_ACTION_SCAN || (action == MENU_ACTION_OK && row == p->count - 1))
   {
      p->editing = false;
      p->count = 0;
      h->active = false;
      return;
   }
#ifdef HAVE_HOME_PLACEMENT
   if (row == p->shortcuts && action == MENU_ACTION_OK)
   {
      menu_home_card_t cards[MENU_HOME_SHORTCUTS];
      char keys[MENU_HOME_SHORTCUTS];
      for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
      {
         const ozone_home_shortcut_t *s = &h->shortcuts_order[i];
         menu_home_card_t *card = &cards[menu_home_slot(s->key)];
         keys[i] = s->key;
         card->label = s->index == -2 ? MSG_UNKNOWN : ozone_home_style[s->id].label;
         card->visible = s->default_visible;
      }
      p->editing = false;
      p->count = 0;
      h->editing_canvas = true;
      menu_home_placement_open(cards, keys, ozone->dimensions.header_height,
            ozone->dimensions.footer_height);
      return;
   }
#endif
   if (row == p->count - 2 && action == MENU_ACTION_OK)
   {
      *order = '\0';
      ozone_home_build(ozone, MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0), settings);
   }
   else if (row < p->shortcuts)
   {
      ozone_home_shortcut_t *s = &h->shortcuts_order[p->items[row]];
      if (action == MENU_ACTION_OK)
      {
         i = menu_home_slot(s->key);
         s->visible = !s->visible;
         s->key = (char)((s->visible ? 'A' : 'a') + i);
      }
      else if ((action == MENU_ACTION_LEFT && row)
            || (action == MENU_ACTION_RIGHT && row + 1 < p->shortcuts))
      {
         ozone_home_shortcut_t temp = *s;
         ozone_home_shortcut_t *other;
         p->selection = action == MENU_ACTION_LEFT ? row - 1 : row + 1;
         other = &h->shortcuts_order[p->items[p->selection]];
         *s = *other;
         *other = temp;
      }
      else
         return;
      for (i = 0; i < OZONE_HOME_SHORTCUTS; i++)
         order[i] = h->shortcuts_order[i].key;
      order[i] = '\0';
      ozone_home_apply_dock(h, false);
   }
   else
      return;
   settings->flags |= SETTINGS_FLG_MODIFIED;
   h->button = h->shortcuts - 1;
   ozone_home_layout(ozone, ozone->last_dims);
}

static bool ozone_home_context_available(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   return h->active && !h->lower && !h->browser.focus && !h->browser.popup
         && !h->context.count && h->tile < h->count
         && (h->tiles[h->tile].id == OZ_HOME_RECENT
            || h->tiles[h->tile].id == OZ_HOME_RESUME
            || ozone_home_playlist_file(ozone, h->tile));
}

static bool ozone_home_context_open(ozone_handle_t *ozone, int hit,
      const settings_t *settings)
{
   ozone_home_t *h = &ozone->home;
   ozone_home_context_t *p = &h->context;
   const char *file = ozone_home_playlist_file(ozone, (unsigned)hit);
   bool resume;
   if (!h->grid && hit >= 0 && (unsigned)hit >= h->count)
      return ozone_home_edit(ozone, (unsigned)hit - h->count);
   if (hit < 0 || (unsigned)hit >= h->count || h->browser.popup)
      return false;
   resume = h->tiles[hit].id == OZ_HOME_RESUME;
   if (!file && !resume && h->tiles[hit].id != OZ_HOME_RECENT)
      return false;
   h->lower = false;
   h->tile = (unsigned)hit;
   h->press = -1;
   h->browser.focus = 0;
   h->browser.source_drag = h->browser.tracking = h->browser.scrolling = false;
   h->browser.destination = h->browser.position;
   h->browser.scroll_rows = 0;
   memset(p, 0, sizeof(*p));
   p->opened = menu_driver_get_current_time();
   p->pointer = ozone->pointer.pos;
   p->press = -1;
   if (file)
   {
      strlcpy(p->playlist, file, sizeof(p->playlist));
      p->items[p->count++] = OZ_LIST_OPEN;
      if (!settings->bools.kiosk_mode_enable)
      {
         p->items[p->count++] = OZ_LIST_MANAGE;
         p->items[p->count++] = OZ_LIST_RENAME;
         p->items[p->count++] = OZ_LIST_REFRESH;
         p->items[p->count++] = OZ_LIST_DELETE;
      }
      p->items[p->count++] = OZ_GAME_BACK;
      return true;
   }
   p->items[p->count++] = resume ? OZ_GAME_RESUME : OZ_GAME_RUN;
   if (settings->bools.quick_menu_show_add_to_favorites && settings->bools.menu_content_show_favorites)
      p->items[p->count++] = OZ_GAME_FAVORITE;
   if (settings->bools.quick_menu_show_add_to_playlist)
      p->items[p->count++] = OZ_GAME_PLAYLIST;
   if (!resume && !settings->bools.kiosk_mode_enable
         && settings->bools.quick_menu_show_set_core_association)
      p->items[p->count++] = OZ_GAME_CORE;
   if (settings->bools.quick_menu_show_information)
      p->items[p->count++] = OZ_GAME_INFO;
   p->items[p->count++] = OZ_GAME_MORE;
   p->items[p->count++] = OZ_GAME_BACK;
   return true;
}

static int ozone_home_context_hit(const ozone_home_context_t *p, int x, int y)
{
   if (x < p->x)
      return -2;
   if (p->row <= 0 || y < p->top || y >= p->top + (int)p->count * p->row)
      return -1;
   return (y - p->top) / p->row;
}

static int ozone_home_edit_arrow(const ozone_home_context_t *p, int x)
{
   if (!p->editing || x < p->arrows || p->press < 0
         || (unsigned)p->press >= p->shortcuts)
      return 0;
   return x < p->arrows + p->row ? -1 : 1;
}

static void ozone_home_update(ozone_handle_t *ozone, const menu_rows_t *rows,
      const settings_t *settings, unsigned dims, bool pointer)
{
   ozone_home_t *h = &ozone->home;
   playlist_t *pl = g_defaults.content_history;
   unsigned i;
   gfx_thumbnail_cover_batch_t batch;
   struct image_png_batch png_batch;
   bool initial = !h->active;
#ifdef HAVE_NETWORKING
   unsigned candidate = OZONE_HOME_PAGE;
   bool download = false;
#endif
   /* The native action temporarily owns the screen, not the grid. */
   if (h->return_depth && !settings->uints.menu_ozone_main_menu_layout
         && ozone->categories_selection_ptr == h->pending_tab)
      return;
   /* Entering the Main Menu tab from the sidebar opens its list.
    * Keep that choice across tab changes until an explicit return Home. */
   if (settings->uints.menu_ozone_main_menu_layout)
   {
      h->classic = false;
      h->grid = false;
   }
   else if (ozone->depth == 1 && (ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR))
      h->classic = true;
   if (settings->uints.menu_ozone_main_menu_layout || !ozone_home_root(ozone)
         || h->classic || !rows || !rows->size)
   {
      h->grid_open_time = 0;
      h->active = false;
      ozone_home_clear(h);
      return;
   }
   if (h->editing_canvas)
   {
      if (menu_grid_captures_pointer())
         pointer = false;
      else
      {
         h->editing_canvas = false;
         initial = true;
      }
   }
   if (h->context.count)
   {
      ozone_home_context_t *p = &h->context;
      if (pointer && ozone->pointer.type == MENU_POINTER_MOUSE && p->pointer != ozone->pointer.pos)
      {
         int hit = ozone_home_context_hit(p, VIDEO_POS_X(ozone->pointer.pos),
               VIDEO_POS_Y(ozone->pointer.pos));
         p->pointer = ozone->pointer.pos;
         if (hit >= 0)
            p->selection = (unsigned)hit;
      }
      return;
   }
   if (h->press >= 0 && !h->dragged && ozone->pointer.type == MENU_POINTER_TOUCHSCREEN
         && (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
         && !(ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
         && ozone->pointer.press_duration >= MENU_INPUT_PRESS_TIME_LONG
         && h->press == ozone_home_hit(h, VIDEO_POS_X(ozone->pointer.pos),
               VIDEO_POS_Y(ozone->pointer.pos))
         && ozone_home_context_open(ozone, h->press, settings))
      return;
   if (h->grid_open_time)
   {
      retro_time_t elapsed = menu_driver_get_current_time() - h->grid_open_time;
      if (!h->grid && (ozone->reduce_motion || elapsed >= OZ_GRID_SWITCH))
      {
         ozone_home_enter_grid(h);
         initial = true;
      }
      if (ozone->reduce_motion || elapsed >= OZ_GRID_READY)
         h->grid_open_time = 0;
      else
         pointer = false;
   }
   if (!settings->bools.history_list_enable || ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY) < 0)
      pl = NULL;
   if (h->grid)
   {
      ozone_grid_t *b = &h->browser;
      ozone_home_catalog_t *c = h->catalog;
      if (b->sources && b->source_count != ozone->horizontal_list.size)
      {
         ozone_home_clear_view(h);
         c = NULL;
         initial = true;
      }
      if (h->press == OZ_GRID_ZOOM && (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
            && ((ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
               || (VIDEO_POS_X(h->press_pos) >= b->zoom_x
                  && VIDEO_POS_X(h->press_pos) <= b->zoom_x + b->zoom_w)))
         ozone_grid_zoom_at(b, VIDEO_POS_X(ozone->pointer.pos), true);
      if (h->collection || b->selected)
         pl = NULL;
      if (c && (c->done || (!initial && h->press >= 0)))
      {
         if (c->view)
            pl = c->view;
      }
      else
      {
         size_t before = c ? playlist_size(c->view) : 0;
         pl = ozone_home_catalog_step(ozone, settings, pl);
         if (h->catalog && h->catalog->view && !b->lists && before != playlist_size(pl))
         {
            if (*b->query)
               b->dirty = true;
            else if (h->count < h->page_size + 2 * h->columns)
               initial = true;
            else
               h->total = (unsigned)playlist_size(pl);
         }
      }
      /* Build filter choices only once the full catalog is available.
       * Keep the grid empty while the Home shortcut is pending. */
      if (b->pending_favorites)
      {
         if (h->catalog && !h->catalog->done)
            pl = NULL;
         else
         {
            ozone_grid_choices(ozone, pl);
            b->pending_favorites = false;
            for (i = 0; i < b->choice_count; i++)
               if (b->choices[i].kind == OZ_FILTER_FAVORITES)
               {
                  b->filter = i;
                  b->dirty = true;
                  break;
               }
         }
      }
      if (b->dirty)
      {
         ozone_grid_rebuild(h, pl);
         initial = true;
      }
      if (b->reading && h->press < 0 && !b->lists
            && ozone_grid_runtime_step(h, pl, settings))
         initial = true;
      {
         unsigned columns = h->columns, size = h->page_size;
         unsigned first = h->page_start;
         int pitch = h->pitch;
         ozone_home_grid_layout(ozone, dims);
         if (pitch != h->pitch)
         {
            b->position = b->destination = (float)(first / h->columns) * h->pitch;
            b->offset = 0;
         }
         if (b->tracking && (ozone->pointer.flags & MENU_INP_PTR_FLG_PRESSED))
            ozone_grid_drag(h, VIDEO_POS_X(ozone->pointer.pos),
                  VIDEO_POS_Y(ozone->pointer.pos), false);
         if (!initial && columns == h->columns && size == h->page_size
               && ozone_grid_scroll(h, ozone->reduce_motion))
         {
            /* Keep pending requests at stable addresses for overlapping rows. */
            unsigned old_count = h->count;
            if (h->covers)
               for (i = 0; i < old_count; i++)
               {
                  unsigned slot = (first + i) % OZONE_HOME_PAGE;
                  if (first + i >= h->page_start &&
                        first + i < h->page_start + h->page_size + 2 * h->columns)
                     continue;
                  gfx_thumbnail_reset(&h->covers[slot]);
                  h->attempts[slot] = 0;
#ifdef HAVE_NETWORKING
                  h->requested[slot] = false;
#endif
               }
            ozone_home_grid_page(ozone, pl, rows);
         }
         if (initial || (h->count && h->tile >= h->count)
               || columns != h->columns || size != h->page_size)
         {
            ozone_home_grid_page(ozone, pl, rows);
            b->position = b->destination = (float)(h->page_start / h->columns) * h->pitch;
            b->offset = 0;
            b->scroll_time = menu_driver_get_current_time();
            if (initial || first != h->page_start)
               ozone_home_clear_covers(h);
            initial = true;
         }
      }
   }
#ifdef HAVE_HOME_PLACEMENT
   if (h->grid && menu_grid_placement_active())
      menu_grid_placement_tiles(h->left, h->top - h->browser.offset,
            h->pitch, h->size, h->columns, h->count, h->browser.source_w);
#endif
   if (initial && !h->grid)
      ozone_home_build(ozone, rows, settings);
   h->active = true;
   ozone_home_layout(ozone, dims);
   if (h->press >= 0 && (ozone->pointer.flags & MENU_INP_PTR_FLG_DRAGGED))
      h->dragged = true;
   if (pointer && !h->dock_press_time && ozone->pointer.type == MENU_POINTER_MOUSE
         && h->pointer_pos != ozone->pointer.pos && h->press < 0
         && !h->browser.tracking)
      ozone_home_focus(h, ozone_home_hit(h, VIDEO_POS_X(ozone->pointer.pos),
            VIDEO_POS_Y(ozone->pointer.pos)));
   h->pointer_pos = ozone->pointer.pos;
   h->subtitle[0] = 0;
   if (!pl || !playlist_size(pl))
      return;
   if (!ozone->cover_path)
      ozone->cover_path = gfx_thumbnail_path_init();
   if (!ozone->cover_path)
      return;
   if (!h->covers)
   {
      h->covers = (gfx_thumbnail_t*)calloc(OZONE_HOME_PAGE, sizeof(*h->covers));
      if (!h->covers)
         return;
      for (i = 0; i < OZONE_HOME_PAGE; i++)
         gfx_thumbnail_init_blank(&h->covers[i]);
      memset(h->attempts, 0, sizeof(h->attempts));
#ifdef HAVE_NETWORKING
      memset(h->requested, 0, sizeof(h->requested));
#endif
      gfx_thumbnail_set_system(ozone->cover_path, "history", pl);
   }
   gfx_thumbnail_cover_batch_init(&batch, ozone->cover_path, pl,
         menu_driver_get_current_time(), initial);
   /* The local stream also includes two prefetch rows. Schedule network
    * work separately, only after all local fallback types have missed. */
#ifdef HAVE_NETWORKING
   if (h->grid && !h->browser.lists && batch.network_on_demand)
   {
      ozone_grid_t *b = &h->browser;
      if (initial || b->tracking || b->reading || b->popup || b->source_drag ||
            b->position != b->destination || h->press == OZ_GRID_ZOOM)
         h->grid_settled = batch.frame_time + 250000;
      download = batch.frame_time >= h->grid_settled &&
            batch.frame_time >= h->download_after;
   }
#endif
   batch.network_on_demand = false;
   if (!h->grid && batch.load_now)
   {
      memset(&png_batch, 0, sizeof(png_batch));
      batch.png_batch = &png_batch;
   }
   /* Request covers for the visible strip, including partial tiles
    * while the row is between snap points. */
   for (i = h->grid ? h->first : (unsigned)h->scroll;
         i < h->count && (h->grid || i < h->scroll + h->columns); i++)
   {
      ozone_home_item_t *item = &h->tiles[i];
      if (item->id != OZ_HOME_RECENT || item->index >= playlist_size(pl))
         continue;
      {
         static const enum playlist_thumbnail_mode types[] = {
            PLAYLIST_THUMBNAIL_MODE_BOXARTS, PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS,
            PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS
         };
         unsigned slot = ozone_cover_slot(h, i);
         unsigned char *attempt = &h->attempts[slot];
         gfx_thumbnail_t *cover = &h->covers[slot];
         enum { HOME_OVERRIDE, HOME_ICON, HOME_PICTURE, HOME_PLAYLIST,
                HOME_EMBEDDED = HOME_PLAYLIST + ARRAY_SIZE(types) };
         /* Advance only on a miss, including asynchronous decode failures.
          * Keep the final miss cached until this slot is recycled. */
         while (cover->status == GFX_THUMBNAIL_STATUS_UNKNOWN
               || cover->status == GFX_THUMBNAIL_STATUS_MISSING)
         {
            char art[PATH_MAX_LENGTH];
            if (cover->status == GFX_THUMBNAIL_STATUS_MISSING)
            {
               if (*attempt + 1u >= HOME_PLAYLIST + ARRAY_SIZE(types))
                  break;
               gfx_thumbnail_reset(cover);
               (*attempt)++;
            }
            if (*attempt >= HOME_PLAYLIST)
               break;
            if (*attempt == HOME_OVERRIDE)
            {
               if (!ozone_home_art_path(pl, item->index, art))
               {
                  *attempt = HOME_ICON;
                  continue;
               }
            }
            else if (!ozone_home_playstation_art(pl, item->index,
                     *attempt == HOME_ICON, art))
            {
               *attempt = HOME_PLAYLIST;
               break;
            }
            /* Present carousel artwork on the first frame along with the
             * cards. Keep the larger grid and its prefetch rows asynchronous. */
            if (!h->grid)
               gfx_thumbnail_request_cover_file(&batch, art, cover);
            else
               gfx_thumbnail_request_file(art, cover, batch.upscale_threshold);
            if (cover->status != GFX_THUMBNAIL_STATUS_MISSING)
               break;
         }
         ozone->cover_path->playlist_right_mode = types[
               *attempt >= HOME_PLAYLIST && *attempt < HOME_EMBEDDED
                  ? *attempt - HOME_PLAYLIST : 0];
         gfx_thumbnail_process_cover(&batch, item->index, cover, true);
         /* Prefer full-size playlist artwork. Probe the Xbox 360 title
          * icon asynchronously only once after the last local miss. */
         if (*attempt + 1u == HOME_EMBEDDED
               && cover->status == GFX_THUMBNAIL_STATUS_MISSING)
         {
            const struct playlist_entry *entry = NULL;
            playlist_get_index(pl, item->index, &entry);
            *attempt = HOME_EMBEDDED;
            if (entry && !string_is_empty(entry->path)
                  && string_is_equal_noncase(path_get_extension(entry->path), "xex")
                  && !strstr(entry->path, "://")
                  && !path_contains_compressed_file(entry->path))
               gfx_thumbnail_request_file(entry->path, cover, batch.upscale_threshold);
         }
#ifdef HAVE_NETWORKING
         /* Give the focused game first choice. Let the rest of the page
          * dwell longer so a brief pause skips background requests. */
         if (download && !h->requested[slot]
               && ((i == h->tile && !h->browser.focus)
                  || (candidate == OZONE_HOME_PAGE && batch.frame_time - h->grid_settled >= 500000))
               && cover->status == GFX_THUMBNAIL_STATUS_MISSING
               && *attempt == HOME_EMBEDDED
               && h->top + (int)(i / h->columns) * h->pitch - h->browser.offset < h->browser.bottom)
            candidate = i;
#endif
      }
      if (i == h->tile)
      {
         const struct playlist_entry *e = NULL;
         playlist_get_index(pl, item->index, &e);
         if (e && !string_is_empty(e->db_name))
         {
            strlcpy(h->subtitle, e->db_name, sizeof(h->subtitle));
            path_remove_extension(h->subtitle);
         }
         else if (e && !string_is_empty(e->core_name))
            strlcpy(h->subtitle, e->core_name, sizeof(h->subtitle));
      }
   }
#ifdef HAVE_NETWORKING
   if (candidate < OZONE_HOME_PAGE)
   {
      unsigned slot = ozone_cover_slot(h, candidate);
      h->requested[slot] = task_try_grid_thumbnail_download(pl, h->tiles[candidate].index);
      h->download_after = batch.frame_time + 100000;
   }
#endif
   if (batch.png_batch)
      image_png_batch_release(batch.png_batch);
}

static void ozone_home_move(ozone_home_t *h, int delta, bool wrap)
{
   unsigned *index = h->lower ? &h->button : &h->tile;
   int count = (int)(h->lower ? h->shortcuts : h->count);
   int pos = (int)*index + delta;
   if (h->grid)
   {
      int target = pos + (int)h->page_start;
      if (h->browser.popup)
      {
         ozone_grid_choice_move(&h->browser, delta);
         return;
      }
      if (!h->total)
         return;
      h->browser.focus = 0;
      if (wrap)
         target = (target % (int)h->total + (int)h->total) % (int)h->total;
      target = MAX(0, MIN(target, (int)h->total - 1));
      if (target < (int)h->page_start || target >= (int)(h->page_start + h->page_size))
      {
         unsigned start = (unsigned)target / h->columns * h->columns;
         if ((unsigned)target >= h->page_start + h->page_size)
            start = start + h->columns - h->page_size;
         h->press = -1;
         h->active = false;
         h->page_start = start;
         h->tile = (unsigned)target - start;
      }
      else
         h->tile = target - h->page_start;
      return;
   }
   if (wrap)
      pos = (pos % count + count) % count;
   *index = (unsigned)MAX(0, MIN(pos, count - 1));
}

static void ozone_home_cancel_pending(ozone_home_t *h)
{
   free(h->pending_path);
   h->pending_path = NULL;
}

/* A game action uses its native playlist tab and action list behind
 * the Home panel. Keep the catalog, filters and tile alive across both
 * pushes. Only unwind the hidden list after the visible child closes. */
static void ozone_home_restore_game(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   struct menu_state *menu = menu_state_get_ptr();
   if (!h->return_depth || ozone->depth >= h->return_depth)
      return;
   /* An F1 resume from the grid leaves Home at depth one until the
    * pending Quick Menu push. A closing frame is not a Back action. */
   if (h->grid && !h->pending_tab && !h->return_count &&
         (!(menu->flags & MENU_ST_FLAG_ALIVE) ||
          (menu->flags & MENU_ST_FLAG_PENDING_QUICK_MENU)))
      return;
   if (ozone->depth == 2)
      menu_entries_pop_stack(&menu->selection_ptr, 0, false);
   ozone_home_cancel_pending(h);
   ozone_home_return(ozone);
   ozone->categories_active_idx_old = ozone->categories_selection_ptr;
   h->context.count = h->return_count;
   h->return_count = h->return_depth = 0;
   h->grid_game_running = false;
   h->context.pointer = h->pointer_pos = ozone->pointer.pos;
   h->context.press = h->press = -1;
   /* A launch promotes the game to the first (Resume) tile. Rebuild
    * the carousel against the new history order on return. */
   if (!h->grid && !h->context.count)
   {
      h->tile = 0;
      h->lower = false;
      h->active = false;
   }
   else
      h->active = true;
}

/* Only invoke actions offered by the real submenu for this entry. */
static int ozone_home_native_action(ozone_handle_t *ozone, enum msg_hash_enums action)
{
   struct menu_state *menu = menu_state_get_ptr();
   struct menu_row_view entry;
   int target;
   if (action == MSG_UNKNOWN || menu->userdata != ozone
         || !menu->entries.list || ozone->depth != 2)
      return 0;
   target = menu_main_row(MENU_LIST_GET_SELECTION(menu->entries.list, 0), action);
   if (target < 0)
      return 0;
   menu->selection_ptr = (size_t)target;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = menu->iterate_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, target, NULL, false);
   menu_entry_keep_label(&entry, menu->iterate_label);
   return generic_menu_entry_action(ozone, &entry, target, MENU_ACTION_OK);
}

static int ozone_home_dispatch(ozone_handle_t *ozone, enum ozone_home_id id,
      size_t index, char *game_path, enum msg_hash_enums action)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   struct menu_row_view entry;
   size_t row = index;
   if (id == OZ_HOME_RECENT)
   {
      /* Native lists may be sorted or filtered after parsing. */
      for (row = 0; row < rows->size; row++)
      {
         const struct playlist_entry *e = NULL;
         if (rows->list[row].type != FILE_TYPE_RPL_ENTRY)
            continue;
         if (game_path)
         {
            playlist_get_index(playlist_get_cached(), rows->list[row].entry_idx, &e);
            if (e && string_is_equal(e->path, game_path))
               break;
         }
         else if (rows->list[row].entry_idx == index)
            break;
      }
      free(game_path);
   }
   if (row >= rows->size)
   {
      ozone_home_restore_game(ozone);
      return 0;
   }
   menu->selection_ptr = row;
   ozone_selection_changed(ozone, false);
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = menu->iterate_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, row, NULL, false);
   menu_entry_keep_label(&entry, menu->iterate_label);
   {
      int ret = generic_menu_entry_action(ozone, &entry, row, MENU_ACTION_OK);
      if (!ret && (id == OZ_HOME_RECENT || id == OZ_HOME_RESUME))
         ret = ozone_home_native_action(ozone, action);
      if (ozone->home.return_depth)
         ozone_home_restore_game(ozone);
      return ret;
   }
}

/* Keep the real Settings list on the stack. Its rows are replaced
 * when opening a category, so retain only the translated captions. */
static int ozone_settings_open(ozone_handle_t *ozone, unsigned category)
{
   ozone_settings_panes_t *p = &ozone->home.panes;
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu->entries.list, 0);
   struct menu_row_view entry;
   unsigned i;
   int ret;
   p->count = 0;
   if (ozone->depth != 2 || !rows || !rows->size
         || rows->size > ARRAY_SIZE(p->labels))
      return 0;
   for (i = 0; i < rows->size; i++)
   {
      char title[MENU_LABEL_MAX_LENGTH], fallback[NAME_MAX_LENGTH];
      const char *name = ozone_cover_title(&entry, rows, i, title, fallback);
      if (string_is_empty(name))
         return 0;
      utf8cpy(p->labels[i], sizeof(p->labels[i]), name, sizeof(p->labels[i]));
   }
   p->label_width = 0;
   p->count = (unsigned)rows->size;
   p->category = MIN(category, p->count - 1);
   p->focus = true;
   menu->selection_ptr = p->category;
   MENU_ENTRY_INITIALIZE(entry);
   entry.path_buffer = menu->iterate_path;
   entry.flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
   menu_entry_get(&entry, 0, p->category, NULL, false);
   menu_entry_keep_label(&entry, menu->iterate_label);
   menu->settings_category_preview = true;
   ret = generic_menu_entry_action(ozone, &entry, p->category, MENU_ACTION_OK);
   menu->settings_category_preview = false;
   if (ret || ozone->depth != 3)
      p->count = 0;
   return ret;
}

static int ozone_settings_select(ozone_handle_t *ozone,
      struct menu_row_view *entry, size_t i, unsigned category)
{
   int ret;
   ozone->home.panes.reveal = true;
   if (category == ozone->home.panes.category)
   {
      ozone->home.panes.focus = true;
      return 0;
   }
   /* Refresh the parent even if the category has no selectable rows. */
   menu_entries_pop_stack(&menu_state_get_ptr()->selection_ptr, 0, true);
   ret = generic_menu_entry_action(ozone, entry, i, MENU_ACTION_NOOP);
   return ret ? ret : ozone_settings_open(ozone, category);
}

static int ozone_home_open_settings(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   struct menu_row_view current;
   int ret;
   filebrowser_clear_type();
   ret = generic_action_ok_displaylist_push(NULL, NULL,
         MENU_ENUM_LABEL_SETTINGS_STR, MENU_SETTING_ACTION,
         menu_state_get_ptr()->selection_ptr, 0, ACTION_OK_DL_PUSH_DEFAULT);
   h->panes.scroll = 0;
   /* Resolve the deferred Settings push before reading its rows. */
   MENU_ENTRY_INITIALIZE(current);
   if (!ret)
      ret = generic_menu_entry_action(ozone, &current,
            menu_state_get_ptr()->selection_ptr, MENU_ACTION_NOOP);
   return ret ? ret : ozone_settings_open(ozone, 0);
}

static int ozone_home_close_settings(ozone_handle_t *ozone,
      struct menu_row_view *entry, size_t i)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_entries_pop_stack(&menu->selection_ptr, 0, false);
   menu_entries_pop_stack(&menu->selection_ptr, 0, true);
   return generic_menu_entry_action(ozone, entry, i, MENU_ACTION_NOOP);
}

static void ozone_home_fade_out(ozone_home_t *h)
{
   h->settings_fade_time = menu_driver_get_current_time();
   h->settings_fading_out = true;
}

/* Bind a Home-only shortcut without adding a row to the classic menu. */
static int ozone_home_shortcut_action(enum ozone_home_id id)
{
   menu_file_list_cbs_t cbs = {0};
   const char *label;
   size_t index = menu_state_get_ptr()->selection_ptr;
   if (config_get_ptr()->bools.kiosk_mode_enable)
      return 0;
   switch (id)
   {
      case OZ_HOME_LOAD:
         cbs.enum_idx = MENU_ENUM_LABEL_LOAD_CONTENT_LIST;
         break;
      case OZ_HOME_HISTORY:
         cbs.enum_idx = MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY;
         break;
#ifdef HAVE_NETWORKING
      case OZ_HOME_NETPLAY:
         cbs.enum_idx = MENU_ENUM_LABEL_NETPLAY;
         break;
#endif
      case OZ_HOME_UPDATE:
         cbs.enum_idx = MENU_ENUM_LABEL_ONLINE_UPDATER;
         break;
      case OZ_HOME_QUIT:
         cbs.enum_idx = MENU_ENUM_LABEL_QUIT_RETROARCH;
         break;
      default:
         return 0;
   }
   label = msg_hash_to_str((enum msg_hash_enums)cbs.enum_idx);
   if (menu_cbs_init_bind_ok(&cbs, "", label, MENU_SETTING_ACTION, index, "", 0) == 0
         && cbs.action_ok)
      return cbs.action_ok("", label, MENU_SETTING_ACTION, index, 0);
   return 0;
}

/* Parsing can finish before the native playlist publishes all rows.
 * A sorted preview may omit the selected path or move it on refresh. */
static bool ozone_home_playlist_pending(void)
{
   return playlist_init_cached_pending() || menu_displaylist_staged_pending();
}

static int ozone_home_activate_now(ozone_handle_t *ozone, enum msg_hash_enums action)
{
   ozone_home_t *h = &ozone->home;
   const ozone_home_item_t *item;
   enum ozone_home_id id;
   size_t row;
   int tab;
   unsigned source = 0;
   char *game_path = NULL;
   if (!ozone_home_root(ozone) || !h->active)
      return 0;
   if (h->grid && h->tile >= h->count)
      return 0;
   item = h->lower ? &h->dock[h->button] : &h->tiles[h->tile];
   id = item->id;
   row = item->index;
   if (id == OZ_HOME_COLLECTION)
   {
      if (!h->browser.lists || row <= ozone->system_tab_end
            || row > ozone->system_tab_end + ozone->horizontal_list.size)
         return 0;
      h->collection = (unsigned)row - ozone->system_tab_end;
      h->parent = h->browser;
      h->parent_catalog = h->catalog;
      h->catalog = NULL;
      memset(&h->browser, 0, sizeof(h->browser));
      h->page_start = h->tile = 0;
      h->active = false;
      return 0;
   }
   if (id == OZ_HOME_RECENT && h->grid && h->catalog && h->catalog->view)
   {
      ozone_home_catalog_t *c = h->catalog;
      while (source <= c->tabs && row >= c->ends[source])
         source++;
      if (!source)
      {
         /* A previous launch may have moved this or another entry.
          * Match the core too, since History permits duplicate paths. */
         const struct playlist_entry *saved = NULL;
         playlist_t *history = g_defaults.content_history;
         playlist_get_index(c->view, row, &saved);
         if (!history || !saved)
            return 0;
         for (row = 0; row < playlist_size(history); row++)
         {
            const struct playlist_entry *e = NULL;
            playlist_get_index(history, row, &e);
            if (e && string_is_equal(e->path, saved->path)
                  && string_is_equal(e->core_path, saved->core_path))
               break;
         }
         if (row == playlist_size(history))
            return 0;
      }
      else
      {
         const struct playlist_entry *e = NULL;
         playlist_get_index(c->view, row, &e);
         if (source > ozone->horizontal_list.size || !e || string_is_empty(e->path)
               || !(game_path = strdup(e->path)))
            return 0;
      }
   }
   if (id == OZ_HOME_GRID || (!h->grid &&
         (id == OZ_HOME_LIBRARY || id == OZ_HOME_FAVORITES)))
   {
      if (ozone->reduce_motion)
         ozone_home_enter_grid(h);
      else
         h->grid_open_time = menu_driver_get_current_time();
      return 0;
   }
   h->active = false;
   if (id == OZ_HOME_RECENT && action == MENU_ENUM_LABEL_RUN)
   {
      /* The playlist tab is only a launch detail. Back returns to
       * the Home carousel or grid that supplied the game. */
      h->return_depth = 2;
      h->context.count = 0;
   }
   else if (id == OZ_HOME_RECENT && h->context.count && action != MENU_ENUM_LABEL_RUN)
   {
      h->return_count = h->context.count;
      /* Only Show More exposes the native list. Other actions may
       * finish immediately without pushing a child screen. */
      h->return_depth = action == MSG_UNKNOWN ? 2 : 3;
      h->context.count = 0;
   }
   else
      ozone_home_clear(h);
   if (h->grid && !h->return_depth)
   {
      h->grid = false;
      h->tile = h->saved_tile;
   }
   if (row == INT_MAX)
      return ozone_home_shortcut_action(id);
   switch (id)
   {
      case OZ_HOME_MENU:
         h->classic = true;
         ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
         return 0;
      case OZ_HOME_RESUME:
         if (!runloop_content_loaded())
            return 0;
         if (action == MENU_ENUM_LABEL_RUN)
         {
            command_event(CMD_EVENT_MENU_TOGGLE, NULL);
            return 0;
         }
         /* The running game opens Quick Menu, which uses its own
          * add actions instead of the history entry callbacks. */
         if (action == MENU_ENUM_LABEL_ADD_TO_FAVORITES_PLAYLIST)
            action = MENU_ENUM_LABEL_ADD_TO_FAVORITES;
         else if (action == MENU_ENUM_LABEL_ADD_TO_PLAYLIST)
            action = MENU_ENUM_LABEL_ADD_TO_PLAYLIST_QUICKMENU;
         break;
#ifdef HAVE_OVERLAY
      case OZ_HOME_OVERLAYS:
         return generic_action_ok_displaylist_push(OZ_OVERLAY_HOME_PATH, NULL,
               MENU_ENUM_LABEL_ONSCREEN_OVERLAY_SETTINGS_STR, MENU_SETTING_ACTION,
               menu_state_get_ptr()->selection_ptr, 0, ACTION_OK_DL_ONSCREEN_OVERLAY_SETTINGS_LIST);
#endif
      case OZ_HOME_VIDEO_VIEWS:
         return generic_action_ok_displaylist_push(NULL, NULL,
               MENU_ENUM_LABEL_DEFERRED_VIDEO_VIEWS_LIST_STR, MENU_SETTING_ACTION,
               menu_state_get_ptr()->selection_ptr, 0, ACTION_OK_DL_VIDEO_VIEWS_LIST);
      case OZ_HOME_SETTINGS:
         return ozone_home_open_settings(ozone);
      case OZ_HOME_HISTORY:
      case OZ_HOME_NETPLAY:
      case OZ_HOME_IMPORT:
         if (row <= ozone->system_tab_end)
         {
            ozone_sidebar_goto(ozone, row);
            ozone->categories_active_idx_old = ozone->categories_selection_ptr;
         }
         return 0;
      case OZ_HOME_RECENT:
         tab = source ? (int)(ozone->system_tab_end + source)
               : ozone_home_tab(ozone, OZONE_SYSTEM_TAB_HISTORY);
         if (tab < 0)
         {
            free(game_path);
            ozone_home_restore_game(ozone);
            return 0;
         }
         h->pending_tab = (unsigned)tab;
         ozone_sidebar_goto(ozone, (unsigned)tab);
         ozone->categories_active_idx_old = ozone->categories_selection_ptr;
         if (game_path && ozone_home_playlist_pending())
         {
            h->pending_path = game_path;
            h->pending_action = action;
            return 0;
         }
         break;
      default:
         break;
   }
   return ozone_home_dispatch(ozone, id, row, game_path, action);
}

static int ozone_home_activate(ozone_handle_t *ozone, bool options)
{
   ozone_home_t *h = &ozone->home;
   if (h->lower && h->button < h->shortcuts && h->dock[h->button].id == OZ_HOME_EDIT)
   {
      ozone_home_edit(ozone, h->button);
      return 0;
   }
   if (!h->lower || h->grid || ozone->reduce_motion || options)
      return ozone_home_activate_now(ozone, options ? MSG_UNKNOWN : MENU_ENUM_LABEL_RUN);
   if (!h->active || h->button >= h->shortcuts || !ozone_home_root(ozone))
      return 0;

   h->pressed_shortcut = h->dock[h->button].id;
   h->dock_press_time = menu_driver_get_current_time();
   if (h->pressed_shortcut == OZ_HOME_SETTINGS)
   {
      /* Overlap the end of the pulse with the outgoing Settings fade. */
      h->settings_fading_out = true;
      h->settings_fade_time = h->dock_press_time + OZ_SETTINGS_PRESS_LEAD;
   }
   return 0;
}

static void ozone_home_rename_playlist(void *userdata, const char *name)
{
   struct menu_state *menu = menu_state_get_ptr();
   settings_t *settings = config_get_ptr();
   ozone_handle_t *ozone = (ozone_handle_t*)menu->userdata;
   const char *file = menu->input_dialog_kb_label_setting;
   const char *dir = settings->paths.directory_playlist;
   const char *error = NULL;
   char src[PATH_MAX_LENGTH], dst[PATH_MAX_LENGTH];
   (void)userdata;
   if (ozone && menu->driver_ctx == &menu_ctx_ozone && !settings->bools.kiosk_mode_enable
         && !string_is_empty(name) && !string_is_empty(dir)
         && ozone_home_root(ozone)
         && string_is_equal(file, ozone_home_playlist_file(ozone, ozone->home.tile)))
   {
      if (strpbrk(name, "/\\:") || string_is_equal(name, ".") || string_is_equal(name, "..")
            || strlen(name) + 5 > NAME_MAX_LENGTH
            || strlen(dir) + NAME_MAX_LENGTH + 1 > sizeof(src))
         error = msg_hash_to_str(MSG_TILES_TRANSFER_FAILED);
      else
      {
         fill_pathname_join(src, dir, file, sizeof(src));
         fill_pathname_join(dst, dir, name, sizeof(dst));
         strlcat(dst, ".lpl", sizeof(dst));
         if (!string_is_equal(src, dst))
         {
            if (path_is_valid(dst))
               error = msg_hash_to_str(MSG_TILES_FILE_EXISTS);
            else if (filestream_rename(src, dst) != 0)
               error = msg_hash_to_str(MSG_TILES_TRANSFER_FAILED);
            else
            {
               gfx_thumbnail_results_rename(src, dst);
               ozone_home_clear(&ozone->home);
               ozone->home.active = false;
               ozone_refresh_horizontal_list(ozone, settings);
            }
         }
      }
   }
   if (error)
      runloop_msg_queue_push(error, strlen(error), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   menu_input_dialog_end();
}

static int ozone_home_playlist_action(ozone_handle_t *ozone, unsigned item)
{
   ozone_home_t *h = &ozone->home;
   ozone_home_context_t *p = &h->context;
   const char *file = ozone_home_playlist_file(ozone, h->tile);
   settings_t *settings = config_get_ptr();
   const char *dir = settings->paths.directory_playlist;
   char path[PATH_MAX_LENGTH];
   int ret;
   if (!file || !string_is_equal(p->playlist, file) || !ozone_home_root(ozone))
      return 0;
   if (item == OZ_LIST_OPEN)
      return ozone_home_activate_now(ozone, MSG_UNKNOWN);
   if (settings->bools.kiosk_mode_enable)
      return 0;
   if (item == OZ_LIST_DELETE)
   {
      p->selection = 0;
      p->items[p->count++] = OZ_GAME_BACK;
      p->items[p->count++] = OZ_LIST_CONFIRM;
      return 0;
   }
   if (item == OZ_LIST_RENAME)
   {
      menu_input_ctx_line_t line = {0};
      char initial[NAME_MAX_LENGTH];
      strlcpy(initial, file, sizeof(initial));
      path_remove_extension(initial);
      line.label = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RENAME_ENTRY);
      line.label_setting = file;
      line.initial_text = initial;
      line.text_type = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
      line.dialog_type = MENU_INPUT_DIALOG_TYPE_EDIT;
      line.cb = ozone_home_rename_playlist;
      menu_input_dialog_start(&line);
      return 0;
   }
   if (string_is_empty(dir) || strlen(dir) + strlen(file) + 2 > sizeof(path))
      return 0;
   fill_pathname_join(path, dir, file, sizeof(path));
   if (!path_is_valid(path))
      return 0;
   ret = generic_action_ok_displaylist_push(path, NULL,
         MENU_ENUM_LABEL_PLAYLIST_MANAGER_SETTINGS_STR, MENU_SETTING_ACTION,
         menu_state_get_ptr()->selection_ptr, 0, ACTION_OK_DL_PLAYLIST_MANAGER_SETTINGS);
   if (!ret && item != OZ_LIST_MANAGE)
   {
      /* The manager populates on the next refresh. Keep the requested
       * path until its own rows and cached playlist are both ready. */
      ozone_home_cancel_pending(h);
      h->pending_path = strdup(path);
      h->pending_action = ozone_home_commands[item].action;
   }
   return ret;
}

static int ozone_home_manager_ready(ozone_handle_t *ozone)
{
   ozone_home_t *h = &ozone->home;
   playlist_t *playlist = playlist_get_cached();
   enum msg_hash_enums action = h->pending_action;
   bool match = playlist && string_is_equal(h->pending_path, playlist_get_conf_path(playlist));
   ozone_home_cancel_pending(h);
   if (!match)
      return 0;
   if (action == MENU_ENUM_LABEL_PLAYLIST_MANAGER_REFRESH_PLAYLIST
         && !playlist_scan_refresh_enabled(playlist))
   {
      char msg[512];
      strlcpy(msg, msg_hash_to_str(MSG_PLAYLIST_MANAGER_REFRESH_MISSING_CONFIG), sizeof(msg));
      strlcat(msg, path_basename(playlist_get_conf_path(playlist)), sizeof(msg));
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      return 0;
   }
   return ozone_home_native_action(ozone, action);
}

static int ozone_home_context_input(ozone_handle_t *ozone, enum menu_action action)
{
   ozone_home_context_t *p = &ozone->home.context;
   if (action == MENU_ACTION_UP)
      p->selection = p->selection ? p->selection - 1 : p->count - 1;
   else if (action == MENU_ACTION_DOWN)
      p->selection = (p->selection + 1) % p->count;
   else if (p->editing)
      ozone_home_edit_input(ozone, action);
   else if (action == MENU_ACTION_CANCEL || action == MENU_ACTION_SCAN)
      p->count = 0;
   else if (action == MENU_ACTION_OK)
   {
      unsigned item = p->items[p->selection];
      if (item >= OZ_LIST_OPEN || item == OZ_GAME_BACK)
         p->count = 0;
      if (item >= OZ_LIST_OPEN)
         return ozone_home_playlist_action(ozone, item);
      if (item != OZ_GAME_BACK)
         return ozone_home_activate_now(ozone, ozone_home_commands[item].action);
   }
   return 0;
}

static int ozone_home_input(ozone_handle_t *ozone, enum menu_action action,
      const settings_t *settings)
{
   ozone_home_t *h = &ozone->home;
   bool wrap = settings->bools.menu_navigation_wraparound_enable;
   if (h->grid_open_time)
   {
      if (action != MENU_ACTION_CANCEL)
         return 0;
      h->grid_open_time = 0;
      if (!h->grid)
         return 0;
   }
   if (action == MENU_ACTION_CANCEL)
   {
      const menu_input_pointer_hw_state_t *hw = &menu_state_get_ptr()->input_pointer_hw_state;
      if (menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_MOUSE
            && (hw->flags & MENU_INP_PTR_FLG_PRESS_CANCEL))
      {
         ozone_home_context_open(ozone, ozone_home_hit(h,
               VIDEO_POS_X(hw->pos), VIDEO_POS_Y(hw->pos)), settings);
         return 0;
      }
   }
   if (action == MENU_ACTION_SCAN && h->lower && !h->grid)
   {
      ozone_home_edit(ozone, h->button);
      return 0;
   }
   if (action == MENU_ACTION_SCAN && ozone_home_context_available(ozone)
         && ozone_home_context_open(ozone, (int)h->tile, settings))
      return 0;
   if (h->grid)
   {
      if (action != MENU_ACTION_NOOP && h->columns && !h->browser.tracking)
      {
         h->browser.destination = (float)(h->page_start / h->columns) * h->pitch;
         h->browser.scroll_rows = 0;
      }
      if (ozone_grid_input(ozone, action))
         return 0;
      if (action == MENU_ACTION_CANCEL)
      {
         ozone_grid_back(h);
         return 0;
      }
      if (action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      {
         unsigned pos = h->page_start + h->tile;
         if (action == MENU_ACTION_DOWN && pos / h->columns == (h->total - 1) / h->columns)
            return 0;
         ozone_home_move(h, action == MENU_ACTION_UP
               ? -(int)h->columns : (int)h->columns, false);
         return 0;
      }
   }
   switch (action)
   {
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         ozone_home_move(h, action == MENU_ACTION_LEFT ? -1 : 1, wrap);
         break;
      case MENU_ACTION_SCROLL_UP:
      case MENU_ACTION_SCROLL_DOWN:
         ozone_home_move(h, (action == MENU_ACTION_SCROLL_UP ? -1 : 1) * (int)h->columns, false);
         break;
      case MENU_ACTION_DOWN:
         if (!h->lower)
            h->button %= h->dock_columns;
         else if (h->button < h->dock_columns && h->shortcuts > h->dock_columns)
            h->button = MIN(h->button + h->dock_columns, h->shortcuts - 1);
         h->lower = true;
         break;
      case MENU_ACTION_UP:
         if (h->lower && h->button >= h->dock_columns)
            h->button -= h->dock_columns;
         else
            h->lower = false;
         break;
      case MENU_ACTION_OK:
         return ozone_home_activate(ozone, false);
      case MENU_ACTION_SCAN:
      case MENU_ACTION_INFO:
      case MENU_ACTION_START:
         if (!h->lower && (h->tiles[h->tile].id == OZ_HOME_RECENT
                  || h->tiles[h->tile].id == OZ_HOME_RESUME))
            return ozone_home_activate(ozone, true);
         break;
      case MENU_ACTION_CANCEL:
         if (h->lower)
            h->lower = false;
         else if (runloop_content_loaded())
            command_event(CMD_EVENT_MENU_TOGGLE, NULL);
         break;
      default:
         break;
   }
   return 0;
}

static int ozone_home_release(ozone_handle_t *ozone, unsigned x, unsigned y,
      enum menu_input_pointer_gesture gesture)
{
   ozone_home_t *h = &ozone->home;
   int press = h->press;
   int dx = (int)x - VIDEO_POS_X(h->press_pos);
   int dy = (int)y - VIDEO_POS_Y(h->press_pos);
   int slop = MAX(6, h->diameter / 6);
   h->press = -1;
   if (h->grid_open_time)
   {
      h->browser.source_drag = h->browser.tracking = false;
      return 0;
   }
   if (!h->grid && h->browser.tracking)
   {
      ozone_grid_t *b = &h->browser;
      b->tracking = false;
      ozone_home_drag(h, x, y);
      if (b->scrolling)
      {
         float glide = ozone->reduce_motion ? 0.0f : b->velocity * 0.12f;
         ozone_home_snap(h, MAX(-2.0f, MIN(2.0f, glide)));
         b->scrolling = false;
         return 0;
      }
   }
   if (h->grid && h->browser.source_drag)
   {
      ozone_grid_t *b = &h->browser;
      retro_time_t now = menu_driver_get_current_time();
      if (x || y)
         ozone_source_drag(h, y, now);
      b->source_drag = false;
      if (b->scrolling || h->dragged)
      {
         if (b->scrolling && !b->source_thumb && !ozone->reduce_motion &&
               now - b->sample_time < 80000)
            b->source_target += MAX(-6.0f, MIN(6.0f, b->source_speed * 0.12f));
         b->scrolling = false;
         return 0;
      }
   }
   if (h->grid && h->browser.tracking)
   {
      ozone_grid_t *b = &h->browser;
      bool swipe = gesture == MENU_INPUT_GESTURE_SWIPE_UP
            || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN;
      b->tracking = false;
      /* A short, slow drag may not meet the input driver's flick threshold. */
      ozone_grid_drag(h, x, y, swipe ||
            (abs(dy) > abs(dx) && abs(dy) > MAX(slop, h->pitch / 5)));
      if (b->scrolling || h->dragged)
      {
         float glide = menu_driver_get_current_time() - b->sample_time < 70000
               && !ozone->reduce_motion ? b->velocity * 0.16f / h->pitch : 0.0f;
         b->destination = roundf(b->destination / h->pitch +
               MAX(-4.0f, MIN(4.0f, glide))) * h->pitch;
         b->scrolling = false;
         return 0;
      }
   }
   if (h->grid && press == OZ_GRID_ZOOM)
   {
      int origin = VIDEO_POS_X(h->press_pos) - h->browser.zoom_x;
      ozone_grid_zoom_at(&h->browser, (int)x, h->dragged || abs(dx) > slop
            || (origin >= 0 && origin <= h->browser.zoom_w));
      return 0;
   }
   if (h->grid && (gesture == MENU_INPUT_GESTURE_SWIPE_UP
            || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN))
   {
      int delta = gesture == MENU_INPUT_GESTURE_SWIPE_UP ? 1 : -1;
      if (!h->browser.popup && press >= OZ_GRID_CHOICE)
         ozone_grid_source_scroll(&h->browser, delta * (int)h->browser.visible_sources);
      else
         ozone_home_move(h, delta * (h->browser.popup ? 1 : (int)h->columns), false);
      return 0;
   }
   if (gesture == MENU_INPUT_GESTURE_SWIPE_UP || gesture == MENU_INPUT_GESTURE_SWIPE_DOWN)
      return ozone_home_input(ozone, gesture == MENU_INPUT_GESTURE_SWIPE_UP
            ? MENU_ACTION_DOWN : MENU_ACTION_UP, config_get_ptr());
   else if (gesture == MENU_INPUT_GESTURE_SWIPE_LEFT || gesture == MENU_INPUT_GESTURE_SWIPE_RIGHT
         || (press >= 0 && abs(dx) > h->pitch / 4 && abs(dx) > abs(dy)))
   {
      if (press >= 0 && !h->grid)
         h->lower = (unsigned)press >= h->count;
      ozone_home_move(h, (dx < 0 ? 1 : -1) * (h->grid ? (int)h->page_size : 1), false);
   }
   else if (!h->dragged && press >= 0 && abs(dx) <= slop && abs(dy) <= slop
         && press == ozone_home_hit(h, x, y))
   {
      if (gesture == MENU_INPUT_GESTURE_LONG_PRESS
            && ozone_home_context_open(ozone, press, config_get_ptr()))
         return 0;
      if (h->grid && press >= OZ_GRID_GAMES)
      {
         ozone_grid_control(ozone, press);
         return 0;
      }
      if (h->grid && (unsigned)press >= h->page_size)
      {
         ozone_home_move(h, press - (int)h->tile, false);
         return 0;
      }
      ozone_home_focus(h, press);
      if (gesture == MENU_INPUT_GESTURE_TAP || gesture == MENU_INPUT_GESTURE_SHORT_PRESS)
         return ozone_home_activate(ozone, false);
      if (gesture == MENU_INPUT_GESTURE_LONG_PRESS && !h->lower)
         return ozone_home_input(ozone, MENU_ACTION_INFO, config_get_ptr());
   }
   return 0;
}

static void ozone_home_text_aligned(ozone_handle_t *ozone, unsigned dims,
      const char *label, int x, int center, int width, uint32_t color, bool large, bool left)
{
   gfx_animation_ctx_ticker_smooth_t ticker = {0};
   unsigned offset = 0;
   const char *text = label;
   char clipped[NAME_MAX_LENGTH];
   if (width <= 0 || string_is_empty(label))
      return;
   ticker.font = large ? ozone->fonts.entries_label.font : ozone->fonts.footer.font;
   ticker.font_scale = 1.0f;
   ticker.x_offset = &offset;
   ticker.field_width = width;
   ticker.src_str = label;
   ticker.dst_str = clipped;
   ticker.dst_str_len = sizeof(clipped);
   gfx_animation_ticker_smooth_view(&ticker, &text);
   gfx_display_draw_text(ticker.font, text, x,
         center + (large ? ozone->fonts.entries_label.line_centre_offset
                         : ozone->fonts.footer.line_centre_offset),
         dims, color, left ? TEXT_ALIGN_LEFT : TEXT_ALIGN_CENTER, 1.0f, false, 1.0f, false);
}

static void ozone_home_text(ozone_handle_t *ozone, unsigned dims,
      const char *label, int x, int center, int width, uint32_t color, bool large)
{
   ozone_home_text_aligned(ozone, dims, label, x, center, width, color, large, false);
}

static void ozone_home_glyph(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      enum ozone_home_id id, int x, int y, int size, float *tint)
{
   if (size > 0 && disp->dispctx && disp->dispctx->draw)
      ozone_draw_icon(disp, userdata, dims, size, size,
            GFX_SURFACE_HANDLE(ozone->home.icons[ozone_home_icon_slot(id)]),
            x - size / 2, y - size / 2,
            0.0f, 1.0f, tint, matrix);
}

static const char *ozone_grid_filter_text(const ozone_grid_t *b, unsigned i,
      char *buf, size_t len)
{
   const ozone_grid_choice_t *c;
   if (!i)
      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_ALL);
   c = &b->choices[i];
   if (c->kind < OZ_FILTER_SYSTEM)
      return c->name;
   snprintf(buf, len, "%s  /  %s", msg_hash_to_str(c->kind == OZ_FILTER_SYSTEM
         ? MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_SYSTEM : MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_CORE),
         c->name);
   if (c->kind == OZ_FILTER_SYSTEM && string_is_equal_noncase(path_get_extension(buf), "lpl"))
      path_remove_extension(buf);
   return buf;
}

/* An opaque colour's four vertices; a colour known only at run time
 * cannot initialise an array in C89. */
static void ozone_home_tint(float *tint, uint32_t rgb)
{
   unsigned j;
   for (j = 0; j < 16; j += 4)
   {
      tint[j]     = HEX_R(rgb);
      tint[j + 1] = HEX_G(rgb);
      tint[j + 2] = HEX_B(rgb);
      tint[j + 3] = 1.0f;
   }
}

/* Reuse the procedural card mask for panels and focus outlines. */
static void ozone_home_button_face(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      unsigned shape, int x, int y, int size, float *color)
{
   if (shape == MENU_HOME_SQUARE)
      gfx_display_draw_quad(disp, userdata, dims, x - size/2, y - size/2,
            VIDEO_SCALE_PACK(size, size), dims, color, NULL);
   else
      ozone_home_glyph(ozone, disp, userdata, dims, matrix,
            shape == MENU_HOME_ROUNDED ? OZ_HOME_ROUNDED : OZ_HOME_CIRCLE,
            x, y, size, color);
}

static void ozone_grid_panel(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      int x, int y, int width, int height, float *color)
{
   if (width > 0 && height > 0)
      ozone_draw_icon(disp, userdata, dims, width, height,
            GFX_SURFACE_HANDLE(ozone->home.icons[OZ_HOME_CARD]),
            x, y, 0, 1, color, matrix);
}

static void ozone_grid_draw_slider(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      float *ink, float *accent, float *surface)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   unsigned i;
   if (b->zoom_w)
   {
      int x = b->zoom_x, y = b->zoom_y, len = b->zoom_w;
      int r = MAX(3, b->zoom_pad / 2);
      int mark = MAX(1, r / 4);
      int knob = x + (int)roundf(len * (h->press == OZ_GRID_ZOOM
               ? ozone_grid_target(b) : b->zoom) / 3.0f);
      float *color = b->focus == OZ_GRID_ZOOM ? accent : ink;
      /* Keep the same travel and hit area for all three tracks. */
      int thickness = b->zoom_track ? MAX(2, r * 2 / 3) : mark;
      if (y + b->zoom_pad > h->top)
         gfx_display_draw_quad(disp, userdata, dims, x - 2 * b->zoom_pad, y - b->zoom_pad,
               VIDEO_SCALE_PACK(len + 4 * b->zoom_pad, 2 * b->zoom_pad), dims, surface, NULL);
      gfx_display_draw_quad(disp, userdata, dims, x, y - thickness / 2,
            VIDEO_SCALE_PACK(len, thickness), dims, color, NULL);
      for (i = 0; i < 2; i++)
      {
         int cx = i ? x + len + b->zoom_pad : x - b->zoom_pad;
         gfx_display_draw_quad(disp, userdata, dims, cx - r / 2, y - mark / 2,
               VIDEO_SCALE_PACK(r + 1, mark), dims, color, NULL);
         if (i)
            gfx_display_draw_quad(disp, userdata, dims, cx - mark / 2, y - r / 2,
                  VIDEO_SCALE_PACK(mark, r + 1), dims, color, NULL);
      }
      gfx_display_blend_begin(disp->dispctx, userdata);
      if (b->zoom_track == MENU_HOME_ROUNDED)
      {
         ozone_home_button_face(ozone, disp, userdata, dims, matrix, MENU_HOME_CIRCLE,
               x, y, thickness, color);
         ozone_home_button_face(ozone, disp, userdata, dims, matrix, MENU_HOME_CIRCLE,
               x + len, y, thickness, color);
      }
      ozone_home_button_face(ozone, disp, userdata, dims, matrix, b->zoom_shape,
            knob, y, 2 * r, color);
      ozone_home_button_face(ozone, disp, userdata, dims, matrix, b->zoom_shape,
            knob, y, 2 * r - 2 * mark, ozone->theme->selection);
      gfx_display_blend_end(disp->dispctx, userdata);
   }
}

static void ozone_grid_bar(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix,
      float *ink, float *accent, float *surface)
{
   ozone_home_t *h = &ozone->home;
   ozone_grid_t *b = &h->browser;
   int w = VIDEO_SCALE_W(dims);
   int pad = MAX(2, b->tab_y / 16);
   uint32_t normal = ozone->theme->text_rgba;
   uint32_t selected = ozone->theme->text_selected_rgba;
   unsigned i;
   char buf[NAME_MAX_LENGTH + 16];
   float ring[16], panel[16], rule[16];
   bool clip_sources = b->source_w && b->source_offset && disp->dispctx &&
         disp->dispctx->scissor_begin && disp->dispctx->scissor_end;
   memcpy(panel, ozone->theme->selection, sizeof(panel));
   gfx_display_set_alpha(panel, 1.0f);
   memcpy(rule, ink, sizeof(rule));
   gfx_display_set_alpha(rule, 0.25f);
   if (b->popup || b->focus == OZ_GRID_FILTER || b->focus == OZ_GRID_SORT)
   {
      float phase = ozone->reduce_motion ? 0.0f :
            (menu_driver_get_current_time() % 3200000) * (6.2831853f / 3200000.0f);
      for (i = 0; i < 4; i++)
      {
         float t = 0.5f + 0.5f * sinf(phase + i * 1.5707963f);
         ring[4*i]     = 0.04f + 0.68f * t;
         ring[4*i + 1] = 0.85f - 0.29f * t;
         ring[4*i + 2] = 1.0f;
         ring[4*i + 3] = 1.0f;
      }
   }
   gfx_display_draw_quad(disp, userdata, dims, pad * 5, b->tab_y - 1,
         VIDEO_SCALE_PACK(MAX(1, w - pad * 10), 1), dims, rule, NULL);
   for (i = 0; i < 2; i++)
   {
      int x = b->tab_x + (int)i * b->tab_w;
      bool focused = b->focus == OZ_GRID_GAMES + i;
      bool current = i == (unsigned)(b->lists || h->collection);
      if (focused)
         gfx_display_draw_quad(disp, userdata, dims, x, pad,
               VIDEO_SCALE_PACK(b->tab_w, b->tab_y - pad * 2), dims, ozone->theme->selection, NULL);
      if (current || focused)
         gfx_display_draw_quad(disp, userdata, dims, x + pad, b->tab_y - pad,
               VIDEO_SCALE_PACK(b->tab_w - pad * 2, MAX(1, pad * 2 / 3)), dims, focused ? ink : accent, NULL);
      ozone_home_text(ozone, dims, msg_hash_to_str(i
               ? MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB : MENU_ENUM_LABEL_VALUE_OZONE_ALL_GAMES),
            x + b->tab_w / 2, b->tab_y / 2, b->tab_w - pad * 4,
            current || focused ? selected : normal, true);
   }
   {
      int width = ozone_grid_back_width(b);
      int side = b->tab_y / 2;
      bool focused = b->focus == OZ_GRID_BACK || h->press == OZ_GRID_BACK;
      const char *back = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK);
      if (width > 2 * pad && b->tab_y > 2 * pad)
      {
         if (font_driver_get_message_width(ozone->fonts.entries_label.font,
                  back, strlen(back), 1.0f) > width - 4 * pad)
            back = "<";
         gfx_display_draw_quad(disp, userdata, dims, pad, pad,
               VIDEO_SCALE_PACK(width - 2 * pad, b->tab_y - 2 * pad),
               dims, focused ? ozone->theme->selection : surface, NULL);
         ozone_home_text(ozone, dims, back, width / 2, b->tab_y / 2,
               width - 2 * pad, focused ? selected : normal, true);
      }
#ifdef HAVE_HOME_PLACEMENT
      if (!config_get_ptr()->bools.kiosk_mode_enable)
      {
         bool edit = b->focus == OZ_GRID_EDIT || h->press == OZ_GRID_EDIT;
         gfx_display_draw_quad(disp, userdata, dims, w - width + pad, pad,
               VIDEO_SCALE_PACK(MAX(1, width - 2 * pad), MAX(1, b->tab_y - 2 * pad)),
               dims, edit ? ozone->theme->selection : surface, NULL);
         gfx_display_blend_begin(disp->dispctx, userdata);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_EDIT,
               w - width / 2, b->tab_y / 2, side, edit ? accent : ink);
         gfx_display_blend_end(disp->dispctx, userdata);
      }
#endif
      for (i = 0; i < 2; i++)
      {
         int cx = i ? w - (width + b->tab_x) / 2 : (width + b->tab_x) / 2;
         int cy = b->tab_y / 2;
         if (b->tab_x - width <= side)
            continue;
         gfx_display_draw_quad(disp, userdata, dims, cx - side / 2, cy - side / 2,
               VIDEO_SCALE_PACK(side, side), dims, surface, NULL);
         ozone_home_text(ozone, dims, i ? "R" : "L", cx, cy, side, normal, false);
      }
   }
   if (b->lists)
      ozone_grid_draw_slider(ozone, disp, userdata, dims, matrix, ink, accent, surface);
   if (b->lists)
      return;
   /* Keep hit testing aligned on drivers that only draw whole rows. */
   if (!clip_sources)
      b->source_offset = 0;
   if (clip_sources)
   {
      font_flush(dims, &ozone->fonts.entries_label);
      font_flush(dims, &ozone->fonts.footer);
      gfx_display_scissor_begin(disp, userdata, dims, 0, b->source_y,
            VIDEO_SCALE_PACK(b->source_w, b->source_h * b->visible_sources));
   }
   gfx_display_blend_begin(disp->dispctx, userdata);
   if (b->source_w && b->visible_sources <= b->source_count)
   {
      int height = b->source_h * (int)b->visible_sources;
      int thumb = ozone_source_thumb(b);
      int y = b->source_y + (int)((height - thumb) * b->source_pos
            / (b->source_count + 1 - b->visible_sources));
      gfx_display_draw_quad(disp, userdata, dims, b->source_w - pad, b->source_y,
            VIDEO_SCALE_PACK(MAX(1, pad / 2), height), dims, rule, NULL);
      gfx_display_draw_quad(disp, userdata, dims, b->source_w - pad, y,
            VIDEO_SCALE_PACK(MAX(1, pad / 2), thumb), dims, accent, NULL);
   }
   for (i = 0; b->source_w && i < b->visible_sources + (unsigned)clip_sources; i++)
   {
      unsigned index = b->first_source + i;
      int y = b->source_y + (int)i * b->source_h - (clip_sources ? b->source_offset : 0);
      int cy = y + b->source_h / 2;
      int icon = b->source_h * 2 / 3;
      int x = icon + 4 * pad;
      const char *name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_VIEW_ALL);
      uintptr_t texture = 0;
      bool focused = b->focus == OZ_GRID_SOURCES && index == b->cursor;
      bool checked = !b->selected;
      float *color;
      if (index > b->source_count || index > ozone->horizontal_list.size)
         break;
      if (index)
      {
         const struct menu_row *row = &ozone->horizontal_list.list[index - 1];
         ozone_node_t *node = (ozone_node_t*)row->userdata;
         name = string_is_empty(row->alt) ? row->path : row->alt;
         if (node && node->icon)
            texture = GFX_SURFACE_HANDLE(node->icon);
         checked = b->sources && b->sources[index - 1];
      }
      color = checked || focused ? accent : ink;
      if (focused)
      {
         ozone_grid_panel(ozone, disp, userdata, dims, matrix, pad, y,
               b->source_w - 3 * pad, b->source_h, accent);
         ozone_grid_panel(ozone, disp, userdata, dims, matrix, pad + 2, y + 2,
               b->source_w - 3 * pad - 4, b->source_h - 4, panel);
      }
      if (texture)
         ozone_draw_icon(disp, userdata, dims, icon, icon, texture,
               2 * pad, cy - icon / 2, 0, 1, color, matrix);
      else
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_LIBRARY,
               2 * pad + icon / 2, cy, icon, color);
      ozone_home_text_aligned(ozone, dims, name, x, cy,
            b->source_w - x - icon - 4 * pad, checked || focused ? selected : normal,
            false, true);
      if (checked)
         ozone_draw_icon(disp, userdata, dims, icon, icon,
               GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK]),
               b->source_w - icon - 3 * pad, cy - icon / 2, 0, 1, accent, matrix);
   }
   gfx_display_blend_end(disp->dispctx, userdata);
   if (clip_sources)
   {
      font_flush(dims, &ozone->fonts.footer);
      disp->dispctx->scissor_end(userdata, dims);
   }
   {
      int cy = (b->tab_y + h->top) / 2;
      int span = MAX(1, b->zoom_margin - pad * 2);
      bool busy = b->reading || (h->catalog && !h->catalog->done);
      const char *filter = ozone_grid_filter_text(b, b->filter, buf, sizeof(buf));
      if (b->selected && !b->filter)
      {
         snprintf(buf, sizeof(buf), "%s (%u)",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB), b->selected);
         filter = buf;
      }
      if (h->collection && h->collection <= ozone->horizontal_list.size && !b->filter)
      {
         const char *name = ozone->horizontal_list.list[h->collection - 1].alt;
         if (string_is_empty(name))
            name = ozone->horizontal_list.list[h->collection - 1].path;
         if (!string_is_empty(name))
            filter = name;
      }
      if (*b->query)
      {
         snprintf(buf, sizeof(buf), "%s (%u)", b->query, b->matches);
         filter = buf;
      }
      gfx_display_blend_begin(disp->dispctx, userdata);
      for (i = 0; i < 2; i++)
      {
         const char *value = !i ? filter : busy ? "..." :
               msg_hash_to_str((h->collection || b->selected) && !b->sort
                     ? MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_SORT_MODE_DEFAULT
                     : ozone_grid_sorts[b->sort]);
         bool focused = b->focus == OZ_GRID_FILTER + i || b->popup == OZ_GRID_FILTER + i;
         bool active = i ? b->sort != 0 : b->filter != 0 || *b->query;
         int icon = MAX(1, MIN((h->top - b->tab_y) / 2, span / 4));
         int measured = font_driver_get_message_width(ozone->fonts.footer.font,
               value, strlen(value), 1.0f);
         int width = MAX(1, MIN(span - icon - 4 * pad, measured));
         int cx = i ? w - span / 2 - pad : span / 2 + pad;
         int x = cx - (icon + 2 * pad + width) / 2;
         if (focused)
            ozone_grid_panel(ozone, disp, userdata, dims, matrix, x - pad,
                  cy - icon / 2 - pad, icon + width + 4 * pad, icon + 2 * pad, panel);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, i ? OZ_HOME_SORT : OZ_HOME_FILTER,
               x + icon / 2, cy, icon, active || focused ? accent : ink);
         ozone_home_text_aligned(ozone, dims, value, x + icon + 2 * pad, cy,
               width, focused ? selected : normal, false, true);
      }
      gfx_display_blend_end(disp->dispctx, userdata);
   }
   ozone_grid_draw_slider(ozone, disp, userdata, dims, matrix, ink, accent, surface);
   if (b->popup)
   {
      unsigned first = ozone_grid_first(b);
      unsigned n = ozone_grid_options(b);
      bool sort = b->popup == OZ_GRID_SORT;
      int inset = b->line / 4;
      int height = (int)MIN(6u, n) * b->line + 2 * inset;
      int cx = b->menu_x + b->menu_w - b->line * 3 / 4;
      int radius = MAX(3, b->line / 5);
      /* Stationary sidebar rows have no scissor pass to flush their
       * labels. Submit them before the popup covers the sidebar. */
      font_flush(dims, &ozone->fonts.footer);
      gfx_display_blend_begin(disp->dispctx, userdata);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, b->menu_x - 1,
            b->menu_y - 1, b->menu_w + 2, height + 2, rule);
      ozone_grid_panel(ozone, disp, userdata, dims, matrix, b->menu_x,
            b->menu_y, b->menu_w, height, panel);
      for (i = first; i < n && i < first + 6; i++)
      {
         int y = b->menu_y + inset + (int)(i - first) * b->line;
         bool checked = i == (sort ? b->sort : b->filter);
         bool focus = b->choice == i;
         const char *label = sort ? msg_hash_to_str((h->collection || b->selected) && !i
               ? MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_SORT_MODE_DEFAULT : ozone_grid_sorts[i])
               : ozone_grid_filter_text(b, i, buf, sizeof(buf));
         if (focus)
         {
            int x = b->menu_x + inset;
            int width = MAX(1, b->menu_w - 2 * inset);
            /* Keep the row outline square even on wide popup menus. */
            gfx_display_blend_end(disp->dispctx, userdata);
            gfx_display_draw_quad(disp, userdata, dims, x, y,
                  VIDEO_SCALE_PACK(width, b->line), dims, ring, NULL);
            if (width > 2 * pad && b->line > 2 * pad)
               gfx_display_draw_quad(disp, userdata, dims, x + pad, y + pad,
                     VIDEO_SCALE_PACK(width - 2 * pad, b->line - 2 * pad),
                     dims, panel, NULL);
            gfx_display_blend_begin(disp->dispctx, userdata);
         }
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
               cx, y + b->line / 2, 2 * radius, checked ? accent : ink);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
               cx, y + b->line / 2, checked ? radius * 2 / 3 :
               2 * radius - MAX(2, pad), panel);
         ozone_home_text_aligned(ozone, dims, label, b->menu_x + b->line / 2,
               y + b->line / 2, b->menu_w - 2 * b->line,
               focus || checked ? selected : normal, true, true);
      }
      gfx_display_blend_end(disp->dispctx, userdata);
   }
}

static int ozone_settings_pane_width(ozone_handle_t *ozone, unsigned dims)
{
   ozone_settings_panes_t *p = &ozone->home.panes;
   int limit = VIDEO_SCALE_W(dims) / 2;
   int content;
   if (!p->label_width && ozone->fonts.entries_label.font)
   {
      unsigned i;
      for (i = 0; i < p->count; i++)
      {
         int width = font_driver_get_message_width(ozone->fonts.entries_label.font,
               p->labels[i], strlen(p->labels[i]), 1.0f);
         p->label_width = MAX(p->label_width, width);
      }
   }
   /* The label field excludes six gaps and a one-sixth outer margin.
    * Leave at least half the screen for controls on narrow displays. */
   content = p->label_width + 6 * ozone->dimensions.entry_icon_padding;
   return MIN(limit, content + content / 5);
}

static void ozone_draw_settings_categories(ozone_handle_t *ozone,
      gfx_display_t *disp, void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   ozone_settings_panes_t *p = &ozone->home.panes;
   int gap = ozone->dimensions.entry_icon_padding;
   int height = VIDEO_SCALE_H(dims) - ozone->dimensions.header_height
         - ozone->dimensions.footer_height;
   int line = MAX(1, ozone->dimensions.spacer_1px);
   int margin = p->width / 6;
   bool clip = disp->dispctx && disp->dispctx->scissor_begin && disp->dispctx->scissor_end;
   int viewport = MAX(1, height - 2 * (int)ozone->dimensions.entry_padding_vertical);
   int limit, offset;
   unsigned i;
   if (height <= 0 || p->width <= margin + 6 * gap)
      return;
   p->top = ozone->dimensions.header_height + ozone->dimensions.entry_padding_vertical;
   p->row = MAX(1, ozone->dimensions.entry_height + 2 * gap);
   p->visible = MIN(p->count, (unsigned)MAX(1, viewport / p->row));
   limit = MAX(0, (int)p->count * p->row - viewport);
   /* Only navigation follows the selection. A swipe can move the
    * active category out of view without changing the controls. */
   if (p->reveal)
   {
      int y = (int)p->category * p->row;
      p->scroll = MAX(y + p->row - viewport, MIN(p->scroll, y));
      p->reveal = false;
   }
   p->scroll = MAX(0.0f, MIN(p->scroll, limit));
   offset = (int)roundf(p->scroll);
   if (clip)
      gfx_display_scissor_begin(disp, userdata, dims, 0,
            ozone->dimensions.header_height, VIDEO_SCALE_PACK(p->width, height));
   gfx_display_draw_quad(disp, userdata, dims, p->width - line,
         ozone->dimensions.header_height, VIDEO_SCALE_PACK(line, height),
         dims, ozone->theme->entries_border, NULL);
   for (i = 0; i < p->count; i++)
   {
      int y = p->top + (int)i * p->row - offset;
      bool current = i == p->category;
      if (y + p->row <= ozone->dimensions.header_height
            || y >= ozone->dimensions.header_height + height)
         continue;
      if (!clip && (y < ozone->dimensions.header_height
            || y + p->row - gap > ozone->dimensions.header_height + height))
         continue;
      if (current)
      {
         if (p->focus)
            ozone_draw_cursor(ozone, disp, userdata, dims, margin,
                  p->width - margin - 3 * gap, p->row - gap, y, 1.0f, matrix);
         gfx_display_draw_quad(disp, userdata, dims, margin + gap, y + gap / 2,
               VIDEO_SCALE_PACK(3 * line, p->row - 2 * gap), dims,
               ozone->theme_dynamic.cursor_border, NULL);
      }
      ozone_home_text_aligned(ozone, dims, p->labels[i],
            margin + 2 * gap, y + (p->row - gap) / 2, p->width - margin - 6 * gap,
            current ? ozone->theme->text_selected_rgba : ozone->theme->text_rgba,
            true, true);
   }
   font_flush(dims, &ozone->fonts.entries_label);
   if (clip)
      disp->dispctx->scissor_end(userdata, dims);
}

static void ozone_home_draw_context(ozone_handle_t *ozone,
      gfx_display_t *disp, void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   ozone_home_t *h = &ozone->home;
   ozone_home_context_t *p = &h->context;
   int w = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   int scale = MAX(1, ozone->dimensions.header_height);
   int width = MIN(w, MAX(w / 3, scale * 6));
   int pad = MAX(2, scale / 5);
   float t = ozone->reduce_motion ? 1.0f : MIN(1.0f,
         (menu_driver_get_current_time() - p->opened) / 210000.0f);
   float shade[16] = COLOR_HEX_TO_FLOAT(0x000000, 0.25f);
   float panel[16] = COLOR_HEX_TO_FLOAT(0x101419, 0.93f);
   float highlight[16] = COLOR_HEX_TO_FLOAT(0xffffff, 0.13f);
   unsigned i;
   float ink[16] = COLOR_HEX_TO_FLOAT(0xffffff, 1.0f);
   int x, text_width, icon;
   t = 1.0f - t;
   p->x = w - (int)(width * (1.0f - t * t * t));
   p->row = MAX(1, MIN(scale * 4 / 5, height / ((int)p->count + 3)));
   icon = p->row / 2;
   p->top = 2 * p->row;
   x = p->x + 2 * pad;
   text_width = width - 4 * pad;
   gfx_display_set_alpha(shade, 0.25f * (1.0f - t));
   gfx_display_draw_quad(disp, userdata, dims, 0, 0, dims, dims, shade, NULL);
   gfx_display_draw_quad(disp, userdata, dims, p->x, 0,
         VIDEO_SCALE_PACK(width, height), dims, panel, NULL);
   if (p->editing)
   {
      p->arrows = p->x + width - 2 * p->row - pad;
      ozone_home_text_aligned(ozone, dims, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_EDIT_HOME),
            x, p->row / 2, text_width, 0xffffffff, true, true);
      ozone_home_text_aligned(ozone, dims, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_EDIT_HINT),
            x, p->row * 3 / 2, text_width, 0xccccccff, false, true);
   }
   else
      ozone_home_text_aligned(ozone, dims, h->tiles[h->tile].label,
            x, p->row, text_width, 0xffffffff, true, true);
   for (i = 0; i < p->count; i++)
   {
      unsigned id = p->items[i];
      int y = p->top + (int)i * p->row;
      uintptr_t texture;
      enum msg_hash_enums label;
      bool shortcut = p->editing && i < p->shortcuts;
      unsigned icon_id;
      if (shortcut)
      {
         const ozone_home_shortcut_t *s = &h->shortcuts_order[id];
         label = ozone_home_style[s->id].label;
         icon_id = s->visible ? OZONE_ENTRIES_ICONS_TEXTURE_CHECKMARK
                              : OZONE_ENTRIES_ICONS_TEXTURE_CLOSE;
      }
#ifdef HAVE_HOME_PLACEMENT
      else if (p->editing && i == p->shortcuts)
      {
         label = MENU_ENUM_LABEL_VALUE_OZONE_ADVANCED_EDIT;
         icon_id = OZONE_ENTRIES_ICONS_TEXTURE_RENAME;
      }
#endif
      else if (p->editing)
      {
         label = i + 1 == p->count ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK : MSG_RESET;
         icon_id = i + 1 == p->count ? OZONE_ENTRIES_ICONS_TEXTURE_UNDO
                                     : OZONE_ENTRIES_ICONS_TEXTURE_RELOAD;
      }
      else
      {
         label = ozone_home_commands[id].label;
         icon_id = ozone_home_commands[id].icon;
      }
      texture = GFX_SURFACE_HANDLE(ozone->icons_textures[icon_id]);
      if (i == p->selection)
      {
         gfx_display_draw_quad(disp, userdata, dims, p->x, y,
               VIDEO_SCALE_PACK(width, p->row), dims, highlight, NULL);
         gfx_display_draw_quad(disp, userdata, dims, p->x, y,
               VIDEO_SCALE_PACK(MAX(2, pad / 3), p->row), dims,
               ozone->theme_dynamic.cursor_border, NULL);
      }
      if (texture)
      {
         gfx_display_blend_begin(disp->dispctx, userdata);
         ozone_draw_icon(disp, userdata, dims, icon, icon, texture,
               x, y + (p->row - icon) / 2, 0, 1, ink, matrix);
         gfx_display_blend_end(disp->dispctx, userdata);
      }
      ozone_home_text_aligned(ozone, dims,
            msg_hash_to_str(label),
            x + icon + pad, y + p->row / 2,
            MAX(1, text_width - icon - pad - (shortcut ? 2 * p->row : 0)),
            shortcut && !h->shortcuts_order[id].visible ? 0xaaaaaaff :
            !p->editing && (id == OZ_LIST_DELETE || id == OZ_LIST_CONFIRM)
               ? 0xff8888ff : 0xffffffff, true, true);
      if (shortcut)
      {
         if (i)
            ozone_home_text(ozone, dims, "<", p->arrows + p->row / 2,
                  y + p->row / 2, p->row, 0xffffffff, true);
         if (i + 1 < p->shortcuts)
            ozone_home_text(ozone, dims, ">", p->arrows + p->row * 3 / 2,
                  y + p->row / 2, p->row, 0xffffffff, true);
      }
   }
   if (p->editing)
      font_flush(dims, &ozone->fonts.footer);
   font_flush(dims, &ozone->fonts.entries_label);
}

static void ozone_draw_home(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix)
{
   ozone_home_t *h = &ozone->home;
   unsigned i;
   int w = VIDEO_SCALE_W(dims);
   int size = h->size;
   int gap = h->pitch - size;
   int pad = MAX(2, (int)roundf(gap * (0.18f + h->focus * 0.16f)));
   bool clip = h->grid && disp->dispctx && disp->dispctx->scissor_begin
         && disp->dispctx->scissor_end;
   float ink[16], accent[16], surface[16];
   unsigned tick = (unsigned)(menu_driver_get_current_time() / 500000);
   memcpy(ink, ozone->theme->text, sizeof(ink));
   memcpy(accent, ozone->theme_dynamic.cursor_border, sizeof(accent));
   gfx_display_set_alpha(ink, 1.0f);
   gfx_display_set_alpha(accent, 1.0f);
   memcpy(surface, ink, sizeof(surface));
   if (ozone->theme == &ozone_theme_light)
      memcpy(surface, ozone->theme->selection, sizeof(surface));
   else
      gfx_display_set_alpha(surface, 0.08f);

   if (h->grid)
   {
      if (!h->count)
      {
         ozone_grid_bar(ozone, disp, userdata, dims, matrix, ink, accent, surface);
         if (h->browser.popup)
            return;
         ozone_home_text(ozone, dims, h->catalog && !h->catalog->done ? "..."
                  : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_ENTRIES_TO_DISPLAY),
               (w + h->browser.source_w) / 2, VIDEO_SCALE_H(dims) / 2,
               w - h->browser.source_w - gap * 4, ozone->theme->text_rgba, true);
         return;
      }
      if (clip)
      {
         /* Compact tile captions share the footer font. Draw the actual
          * footer before clipping either font to the grid. */
         font_flush(dims, &ozone->fonts.footer);
         gfx_display_scissor_begin(disp, userdata, dims, 0, h->top - pad,
               VIDEO_SCALE_PACK(w, MAX(1, h->browser.bottom - h->top)));
      }
   }
   else if (!h->editing_canvas && !h->lower && h->tiles[h->tile].id != OZ_HOME_GRID)
      ozone_home_text(ozone, dims, h->tiles[h->tile].label, w / 2,
            (ozone->dimensions.header_height + h->top) / 2, w - 4 * gap,
            ozone->theme->text_selected_rgba, true);

   for (i = 0; i < h->count; i++)
   {
      const ozone_home_item_t *item = &h->tiles[i];
      int x = ozone_home_tile_x(h, i);
      int y = h->top + (h->grid ? (int)(i / h->columns) * h->pitch - h->browser.offset : 0);
      bool focused = !h->editing_canvas && !h->lower && !h->browser.focus && h->tile == i;
      static const unsigned palette[] = {
         0xFF9864, 0x65BDF6, 0xAE94FF, 0x57DBBC, 0xFF7096, 0xFFD269
      };
      uint32_t rgb = item->id == OZ_HOME_RECENT ? palette[item->seed % ARRAY_SIZE(palette)]
            : ozone_home_style[item->id].color;
      float tint[16];
      if (h->grid && (y >= h->browser.bottom || y + size < h->top))
         continue;
      ozone_home_tint(tint, rgb);
      if (item->id == OZ_HOME_RECENT && ozone->theme == &ozone_theme_light)
      {
         unsigned j;
         for (j = 0; j < 16; j += 4)
         {
            tint[j] *= 0.74f;
            tint[j + 1] *= 0.74f;
            tint[j + 2] *= 0.74f;
         }
      }
      if (x + size < 0 || x >= w || (h->grid && !clip && (y < h->top || y + size > h->browser.bottom)))
         continue;
      gfx_display_blend_begin(disp->dispctx, userdata);
      if (item->id == OZ_HOME_GRID)
      {
         int d = size * 3 / 5;
         int cx = x + size / 2, cy = y + size / 2;
         if (focused)
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
                  cx, cy, d + 2 * pad, accent);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
               cx, cy, d, focused ? ozone->theme->selection : surface);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_GRID,
               cx, cy, d / 2, ink);
         if (h->grid_open_time)
         {
            retro_time_t elapsed = menu_driver_get_current_time() - h->grid_open_time;
            int j;
            /* Match the four cutouts in OZONE_SHAPE_GRID_BUTTON. */
            for (j = 0; j < 4; j++)
            {
               float t = (elapsed - j * 35000) / 65000.0f;
               int offset = (d * 3 + 16) / 32;
               int side;
               if (t <= 0.0f)
                  break;
               t = MIN(t, 1.0f);
               side = (int)ceilf(d * 0.14f * t * (2.0f - t));
               ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CARD,
                     cx + (j & 1 ? offset : -offset),
                     cy + (j & 2 ? offset : -offset), side, ink);
            }
         }
         gfx_display_blend_end(disp->dispctx, userdata);
         if (focused)
            ozone_home_text(ozone, dims, item->label, cx, y + (size - d) / 4,
                  size - gap, ozone->theme->text_selected_rgba, true);
         continue;
      }
      if (focused)
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CARD,
               x + size / 2, y + size / 2, size + 2 * pad, accent);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CARD,
            x + size / 2, y + size / 2, size, ozone->theme->selection);
      gfx_display_blend_end(disp->dispctx, userdata);
      if (item->id == OZ_HOME_RECENT && h->covers
            && h->covers[ozone_cover_slot(h, i)].status == GFX_THUMBNAIL_STATUS_AVAILABLE)
         gfx_thumbnail_draw(userdata, dims, &h->covers[ozone_cover_slot(h, i)],
               x, y, VIDEO_SCALE_PACK(size, size), GFX_THUMBNAIL_ALIGN_CENTRE,
               1.0f, 1.0f, NULL);
      else
      {
         int center = x + size / 2;
         int middle = y + size * 2 / 5;
         uintptr_t icon = 0;
         if (item->id == OZ_HOME_COLLECTION && item->index > ozone->system_tab_end)
         {
            size_t idx = item->index - ozone->system_tab_end - 1;
            if (idx < ozone->horizontal_list.size)
            {
               ozone_node_t *node = (ozone_node_t*)ozone->horizontal_list.list[idx].userdata;
               if (node && node->icon && node->icon != ozone->playlist_default_icon)
                  icon = GFX_SURFACE_HANDLE(node->icon);
            }
         }
         gfx_display_set_alpha(tint, focused ? 0.21f : 0.11f);
         gfx_display_blend_begin(disp->dispctx, userdata);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CARD,
               center, y + size / 2, size, tint);
         gfx_display_set_alpha(tint, 1.0f);
         if (item->id == OZ_HOME_RECENT)
         {
            unsigned scene = ozone_home_scene_index(h, i);
            unsigned frame = ozone->reduce_motion ? 0 : (tick + item->seed) % OZONE_HOME_SCENE_FRAMES;
            uintptr_t art = GFX_SURFACE_HANDLE(h->scenes[scene][frame]);
            if (!art && frame)
               art = GFX_SURFACE_HANDLE(h->scenes[scene][0]);
            ozone_draw_icon(disp, userdata, dims, size, size,
                  art, x, y, 0, 1, tint, matrix);
         }
         else if (icon)
            ozone_draw_icon(disp, userdata, dims, size / 2, size / 2,
                  icon, center - size / 4, middle - size / 4, 0, 1, tint, matrix);
         else
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, item->id,
                  center, middle, size / 2, tint);
         gfx_display_blend_end(disp->dispctx, userdata);
         if (!h->grid || clip || (y >= h->top && y + size <= h->browser.bottom))
            ozone_home_text(ozone, dims, item->id == OZ_HOME_RESUME
                  ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RESUME_CONTENT) : item->label,
                  center, y + size * 4 / 5, size - gap, h->grid && focused
                  ? ozone->theme->text_selected_rgba : ozone->theme->text_rgba,
                  !h->grid || size > h->browser.line * 2);
      }
   }
   if (h->grid)
   {
      if (clip)
      {
         font_flush(dims, &ozone->fonts.entries_label);
         font_flush(dims, &ozone->fonts.footer);
         disp->dispctx->scissor_end(userdata, dims);
      }
      else if (h->browser.popup || h->browser.focus == OZ_GRID_FILTER
            || h->browser.focus == OZ_GRID_SORT)
      {
         font_flush(dims, &ozone->fonts.entries_label);
         font_flush(dims, &ozone->fonts.footer);
      }
      ozone_grid_bar(ozone, disp, userdata, dims, matrix, ink, accent, surface);
      if (!h->browser.focus && !h->browser.popup && !h->browser.scrolling
            && h->browser.position == h->browser.destination)
      {
         const char *label = h->tiles[h->tile].label;
         int line = MAX(1, h->browser.line * 3 / 4);
         int cx = ozone_home_tile_x(h, h->tile) + size / 2;
         int y = h->top + (int)(h->tile / h->columns) * h->pitch - h->browser.offset + size + pad;
         int text_width = font_driver_get_message_width(ozone->fonts.entries_label.font,
               label, strlen(label), 1.0f);
         int radius = MAX(1, line / 4);
         int tail = MAX(1, line / 6);
         int icon = line / 2;
         int inset = line / 2;
         int extra = 2 * inset + icon + radius;
         int width = MIN(w - 2 * gap, text_width + extra);
         int x, j;
         bool above = y + tail + line >= h->browser.bottom;
         float bubble[16], tint[16];
         if (width <= extra)
            return;
         x = MAX(gap, MIN(w - gap - width, cx - width / 2));
         cx = MAX(x + radius + tail, MIN(x + width - radius - tail, cx));
         y += above ? -size - 2 * pad - line - tail : tail;
         memcpy(bubble, ozone->theme->selection, sizeof(bubble));
         gfx_display_set_alpha(bubble, 1.0f);
         for (j = 0; j < 4; j++)
            ozone_text_color_hp(ozone->theme->text_selected_rgba, 1.0f, tint + 4 * j);

         /* Keep the corners circular even for very long titles. */
         font_flush(dims, &ozone->fonts.entries_label);
         gfx_display_blend_begin(disp->dispctx, userdata);
         for (j = 0; j < 4; j++)
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
                  x + ((j & 1) ? width - radius : radius),
                  y + ((j & 2) ? line - radius : radius), 2 * radius, bubble);
         gfx_display_blend_end(disp->dispctx, userdata);
         gfx_display_draw_quad(disp, userdata, dims, x + radius, y,
               VIDEO_SCALE_PACK(width - 2 * radius, line), dims, bubble, NULL);
         gfx_display_draw_quad(disp, userdata, dims, x, y + radius,
               VIDEO_SCALE_PACK(width, line - 2 * radius), dims, bubble, NULL);
         for (j = 0; j < tail; j++)
            gfx_display_draw_quad(disp, userdata, dims, cx - j,
                  above ? y + line + tail - 1 - j : y - tail + j,
                  VIDEO_SCALE_PACK(2 * j + 1, 1), dims, bubble, NULL);
         gfx_display_blend_begin(disp->dispctx, userdata);
         ozone_draw_icon(disp, userdata, dims, icon, icon,
               GFX_SURFACE_HANDLE(ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS]),
               x + inset, y + (line - icon) / 2, 0, 1, tint, matrix);
         gfx_display_blend_end(disp->dispctx, userdata);
         ozone_home_text(ozone, dims, label, x + inset + icon + radius + (width - extra) / 2,
               y + line / 2, width - extra,
               ozone->theme->text_selected_rgba, true);
      }
      return;
   }
#ifdef HAVE_HOME_PLACEMENT
   if (h->editing_canvas)
   {
      const struct home_placement_view *view = menu_home_preview();
      int j, height = VIDEO_SCALE_H(dims);
      if (!view)
         return;
      gfx_display_blend_begin(disp->dispctx, userdata);
      for (j = 0; j <= view->count; j++)
      {
         enum ozone_home_id id = j == view->count ? OZ_HOME_EDIT
               : ozone_home_shortcut_ids[menu_home_slot(view->keys[j])];
         unsigned shape = j == view->count ? MENU_HOME_CIRCLE :
               menu_home_button_shape(view->shapes, menu_home_slot(view->keys[j]));
         int x, y, d;
         float tint[16];
         bool selected = j < view->count && view->focus == j;
         menu_home_position(view, w, height, j, &x, &y, &d);
         ozone_home_tint(tint, ozone_home_style[id].color);
         if (id == OZ_HOME_MENU)
            memcpy(tint, ink, sizeof(tint));
         if (j < view->count && !view->enabled[j])
            gfx_display_set_alpha(tint, 0.55f);
         if (selected || view->held == j)
            ozone_home_button_face(ozone, disp, userdata, dims, matrix, shape,
                  x, y, d + 2 * pad, view->held == j ? ink : accent);
         ozone_home_button_face(ozone, disp, userdata, dims, matrix, shape,
               x, y, d, selected ? ozone->theme->selection : surface);
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, id,
               x, y, d * 3 / 4, tint);
         if (view->dragging && j == view->held)
            ozone_home_glyph(ozone, disp, userdata, dims, matrix, id,
                  view->x, view->y, d, tint);
      }
      gfx_display_blend_end(disp->dispctx, userdata);
      if (view->focus < view->count)
      {
         int slot = menu_home_slot(view->keys[view->focus]);
         char caption[256];
         snprintf(caption, sizeof(caption), "%s  (%s)",
               msg_hash_to_str(view->cards[slot].label),
               msg_hash_to_str(view->enabled[view->focus] ?
                     MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF));
         ozone_home_text(ozone, dims, caption, w/2, height * (height > w ? 57 : 65) / 100,
               w - 4 * gap, ozone->theme->text_selected_rgba, true);
      }
      if (w >= height)
         ozone_home_text(ozone, dims, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OZONE_MOVE_HINT),
               w/2, height * 87 / 100, w - 4 * gap, ozone->theme->text_rgba, false);
      return;
   }
#endif
   if (!h->lower)
      ozone_home_text(ozone, dims, h->subtitle, w / 2, h->top + size + gap * 2,
            w - 4 * gap, ozone->theme->text_sublabel_rgba, false);

   gfx_display_blend_begin(disp->dispctx, userdata);
   for (i = 0; i < h->shortcuts; i++)
   {
      enum ozone_home_id id = h->dock[i].id;
      int cx = ozone_home_button_x(h, i) + h->step / 2;
      int cy = ozone_home_button_y(h, i) + h->diameter / 2;
      bool focused = h->lower && h->button == i;
      unsigned shape = h->dock[i].shape;
      int glyph = h->diameter * 3 / 4;
      uint32_t rgb = ozone_home_style[id].color;
      float tint[16];
      ozone_home_tint(tint, rgb);
      if (focused && h->dock_press_time && id == h->pressed_shortcut
            && !ozone->reduce_motion)
      {
         /* Compress the icon, then spring back inside a widening pulse.
          * Keep the focus ring and neighbouring buttons stationary. */
         float pulse[16];
         float t = (float)(menu_driver_get_current_time() - h->dock_press_time)
               / OZ_DOCK_PRESS;
         float press;
         int ring = h->diameter + pad * 2;
         t = MAX(0.0f, MIN(1.0f, t));
         press = t < 0.25f ? 4.0f * t : (1.0f - t) / 0.75f;
         press = press * press * (3.0f - 2.0f * press);
         glyph = (int)roundf(glyph * (1.0f - 0.30f * press));
         memcpy(pulse, ozone->theme == &ozone_theme_light ? accent : ink, sizeof(pulse));
         gfx_display_set_alpha(pulse, 0.38f * press);
         ozone_home_button_face(ozone, disp, userdata, dims, matrix, shape,
               cx, cy, (int)roundf(ring * (1.0f + 0.38f * t * (2.0f - t))), pulse);
      }
      if (focused)
         ozone_home_button_face(ozone, disp, userdata, dims, matrix, shape,
               cx, cy, h->diameter + pad * 2, accent);
      ozone_home_button_face(ozone, disp, userdata, dims, matrix, shape,
            cx, cy, h->diameter, focused ? ozone->theme->selection : surface);
      ozone_home_glyph(ozone, disp, userdata, dims, matrix, id,
            cx, cy, glyph, id == OZ_HOME_MENU ? ink : tint);
   }
   gfx_display_blend_end(disp->dispctx, userdata);
   if (h->lower)
   {
      int cx = ozone_home_button_x(h, h->button) + h->step / 2;
      int width = MIN(w - 2 * gap, h->step * 2);
      ozone_home_text(ozone, dims, h->dock[h->button].label,
            MAX(width / 2, MIN(cx, w - width / 2)),
            ozone_home_button_y(h, h->button) + h->diameter + gap * 2,
            width, ozone->theme->text_selected_rgba, true);
   }
}
