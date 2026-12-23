/* Ozone list scroll with sublabels shown for the selected entry only.
 *
 * Links the shipping RetroArch objects with only main() replaced and
 * includes ozone.c itself, so the lanes can read the handle. The
 * animation clock only moves when the harness moves it, so every
 * lane sees exactly what one runloop iteration leaves behind.
 *
 *   jump       a selection change that asks for no animation moves
 *              the list at once and shows the cursor fully
 *   animated   a selection change that asks for animation leaves the
 *              list where it was and fades the cursor in, and the
 *              tween ends on the selected entry
 *   later      a compute in a later iteration, with that fade still
 *              under way, does not start another one
 *   sidebar    with the cursor in the sidebar, a new selection in the
 *              list behind it re-centres that list
 *   past end   a selection past the end of the list, behind the
 *              sidebar, is not taken for a new one by a later
 *              compute (the render pass keeps the unclamped value)
 *
 * Requires a completed non-Qt build:
 *
 *   ./configure --disable-qt && make
 *   samples/menu/ozone_sublabel_scroll/build.sh
 */

#define audio_driver_mixer_play_scroll_sound ozone_harness_scroll_sound
#define accessibility_speak_priority ozone_harness_speak
#include "../../../gfx/gfx_thumbnail.h"
static void ozone_harness_cancel_requests(void);
#define gfx_thumbnail_cancel_pending_requests ozone_harness_cancel_requests
#include <queues/task_queue.h>
#include <encodings/utf.h>
static unsigned harness_utf8_copies;
#define utf8cpy(d, len, src, chars) \
   (harness_utf8_copies++, utf8cpy(d, len, src, chars))
#include "../../../menu/drivers/ozone.c"
#undef utf8cpy
#undef gfx_thumbnail_cancel_pending_requests
#undef accessibility_speak_priority
#undef audio_driver_mixer_play_scroll_sound

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include <boolean.h>
#include <time/rtime.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../menu/menu_driver.h"
#include "../../../gfx/gfx_animation.h"
#include "../../../frontend/frontend_driver.h"

#ifdef _WIN32
#include <process.h>
#define harness_pid() ((long)_getpid())
#else
#include <unistd.h>
#define harness_pid() ((long)getpid())
#endif

static unsigned cover_cancel_count;
static ozone_node_t *cover_cancel_expected_node;
static bool cover_cancel_saw_live;
static unsigned cover_cancel_status;

static void ozone_harness_cancel_requests(void)
{
   cover_cancel_count++;
   if (cover_cancel_expected_node && cover_cancel_expected_node->cover)
   {
      cover_cancel_saw_live = true;
      cover_cancel_status = cover_cancel_expected_node->cover->image.status;
   }
   gfx_thumbnail_cancel_pending_requests();
}
#ifdef HAVE_AUDIOMIXER
static unsigned scroll_sound_count;
static bool scroll_sound_up;

void ozone_harness_scroll_sound(bool up)
{
   scroll_sound_count++;
   scroll_sound_up = up;
}
#endif
#ifdef HAVE_ACCESSIBILITY
static unsigned speech_count, speech_rate;
static int speech_priority;
static char speech_text[512];

/* Capture only the panel's requests; the linked generic menu remains intact. */
bool ozone_harness_speak(bool enabled, unsigned rate, const char *text, int priority)
{
   (void)enabled;
   speech_count++;
   speech_rate = rate;
   speech_priority = priority;
   strlcpy(speech_text, text, sizeof(speech_text));
   return true;
}
#endif

#ifdef HAVE_ACCESSIBILITY
static bool ozone_harness_focus_speak(int rate, const char *text, int priority)
{
   return ozone_harness_speak(true, (unsigned)rate, text, priority);
}
#endif
static unsigned failures       = 0;
static retro_time_t anim_clock = 1000000;
static unsigned harness_dims   = 0;

#define CHECK(cond, msg, a, b) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s (%f, %f)\n", \
               __FILE__, __LINE__, msg, (double)(a), (double)(b)); \
         failures++; \
      } \
   } while (0)

#define SCROLL_NEAR(a, b) (fabs((double)(a) - (double)(b)) < 0.5)

static ozone_node_t *pending_cover_node(void)
{
   ozone_node_t *node = ozone_alloc_node();
   if (!node)
      return NULL;
   node->cover = (ozone_cover_t*)calloc(1, sizeof(*node->cover));
   if (!node->cover)
   {
      ozone_free_node_cb(node);
      return NULL;
   }
   gfx_thumbnail_init_blank(&node->cover->image);
   node->cover->image.status = GFX_THUMBNAIL_STATUS_PENDING;
   return node;
}

static void check_cover_retirement(void)
{
   menu_rows_t list;
   ozone_node_t *node = pending_cover_node();
   unsigned i;
   CHECK(node, "individual cover fixture allocation failed", 0, 0);
   if (node)
   {
      cover_cancel_count = 0;
      cover_cancel_saw_live = false;
      cover_cancel_expected_node = node;
      ozone_free_node_cb(node);
      cover_cancel_expected_node = NULL;
      CHECK(cover_cancel_count == 1 && cover_cancel_saw_live,
            "individual target freed before requests were invalidated", 0, 0);
   }
   memset(&list, 0, sizeof(list));
   list.userdata_free = ozone_free_node_cb;
   for (i = 0; i < 2; i++)
   {
      if (!menu_rows_append(&list, "cover", "", FILE_TYPE_RPL_ENTRY, 0, i))
      {
         CHECK(false, "cover teardown fixture append failed", 0, 0);
         break;
      }
      list.list[i].userdata = pending_cover_node();
      CHECK(list.list[i].userdata, "cover teardown fixture allocation failed", 0, 0);
   }
   cover_cancel_count = 0;
   cover_cancel_saw_live = false;
   cover_cancel_expected_node = list.size ? (ozone_node_t*)list.list[0].userdata : NULL;
   ozone_list_clear(&list);
   cover_cancel_expected_node = NULL;
   CHECK(cover_cancel_count == 1 && cover_cancel_saw_live,
         "list teardown does not cancel once before freeing covers", 0, 0);
   for (i = 0; i < list.size; i++)
      CHECK(!list.list[i].userdata, "list teardown retains freed userdata", 0, 0);
   menu_rows_deinitialize(&list);
}
static ozone_handle_t *handle(void)
{
   return (ozone_handle_t*)menu_state_get_ptr()->userdata;
}

static menu_rows_t *entries(void)
{
   return MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
}

/* One runloop iteration's worth of menu: input already applied, then
 * the render slot. */
static void render(void)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_st->driver_ctx->render(menu_st->userdata, harness_dims, false);
}

static void advance_animations(void)
{
   unsigned i;
   for (i = 0; i < 20; i++)
   {
      anim_clock += 50000;
      gfx_animation_update(anim_clock, false, 1.0f, harness_dims);
   }
}

/* Where the list stands once the selected entry is centred, from the
 * geometry the compute pass left on the nodes. */
static float centred_scroll(ozone_handle_t *ozone, size_t idx)
{
   ozone_node_t *node = (ozone_node_t*)entries()->list[idx].userdata;
   float height       = (float)VIDEO_SCALE_H(ozone->last_dims);
   float bottom       = height
         - ozone->dimensions.header_height
         - ozone->dimensions.spacer_1px
         - ozone->dimensions.footer_height;
   float middle       = ozone->dimensions.header_height
         + ozone->dimensions.entry_padding_vertical
         + node->position_y
         + OZONE_NODE_HEIGHT(node) / 2;
   float scroll       = -(middle - height / 2);

   if (scroll + ozone->entries_height < bottom)
      scroll = bottom - ozone->entries_height
            - ozone->dimensions.entry_padding_vertical * 2;
   if (scroll > 0)
      scroll = 0;
   return scroll;
}

/* Back to the first entry with nothing in flight. */
static void settle_at_top(void)
{
   ozone_handle_t *ozone = handle();
   menu_state_get_ptr()->selection_ptr = 0;
   ozone_selection_changed(ozone, false);
   render();
   advance_animations();
   render();
}

int main(int argc, char *argv[])
{
   char fixture_dir[512];
   static char cfg_path[640];
   char *rarch_argv[8];
   int rarch_argc = 0;
   size_t far_idx, size;
   float before;
   ozone_handle_t *ozone;
   struct menu_state *menu_st;

   (void)argc;
   (void)argv;

   snprintf(fixture_dir, sizeof(fixture_dir),
         "ozone_sublabel_scroll_%ld", harness_pid());
   path_mkdir(fixture_dir);

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--menu";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   {
      FILE *cfg;
      snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", fixture_dir);
      if ((cfg = fopen(cfg_path, "wb")))
      {
         fprintf(cfg, "video_driver = \"null\"\n");
         fprintf(cfg, "audio_driver = \"null\"\n");
         fprintf(cfg, "input_driver = \"null\"\n");
         fprintf(cfg, "input_joypad_driver = \"null\"\n");
         fprintf(cfg, "menu_driver = \"ozone\"\n");
         fprintf(cfg, "video_threaded = \"false\"\n");
         fprintf(cfg, "menu_show_sublabels = \"true\"\n");
         fprintf(cfg, "menu_show_sublabels_current_selection_only = \"true\"\n");
         fprintf(cfg, "ozone_collapse_sidebar = \"false\"\n");
         fclose(cfg);
      }
   }

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
   retroarch_menu_running();

   menu_st      = menu_state_get_ptr();
   /* Short enough that the main menu has to scroll. */
   harness_dims = VIDEO_SCALE_PACK(640, 240);

   if (     !menu_st->driver_ctx || !menu_st->driver_ctx->ident
         || !string_is_equal(menu_st->driver_ctx->ident, "ozone")
         || !menu_st->userdata)
   {
      fprintf(stderr, "FAIL: fixture: ozone is not the running menu\n");
      return 1;
   }
   ozone = handle();
   render();
   advance_animations();
   render();

   /* The Settings tab: long enough to scroll at this height. */
   {
      size_t tab;
      for (tab = 0; tab <= ozone->system_tab_end; tab++)
         if (ozone->tabs[tab] == OZONE_SYSTEM_TAB_SETTINGS)
            break;
      ozone_go_to_sidebar(ozone, false, (uintptr_t)ozone);
      render();
      ozone_sidebar_goto(ozone, tab);
      render();
      ozone_leave_sidebar(ozone, false, (uintptr_t)ozone,
            MENU_REMEMBER_SELECTION_OFF);
      render();
      advance_animations();
      render();
   }

   size    = entries()->size;
   far_idx = size - 2;
   printf("fixture: %u entries, list %u px, view %u px, depth %d\n",
         (unsigned)size, ozone->entries_height,
         VIDEO_SCALE_H(ozone->last_dims), ozone->depth);
   CHECK(size >= 6, "fixture: main menu too short", size, 6);
   CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
         "fixture: cursor starts in the sidebar", 0, 0);
   CHECK(centred_scroll(ozone, far_idx) < -1.0f,
         "fixture: list does not need to scroll", centred_scroll(ozone, far_idx), 0);

   /* jump */
   settle_at_top();
   menu_st->selection_ptr = far_idx;
   ozone_selection_changed(ozone, false);
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, far_idx)),
         "jump: list not moved to the selection",
         ozone->animations.scroll_y, centred_scroll(ozone, far_idx));
   CHECK(ozone->animations.cursor_alpha == 1.0f,
         "jump: cursor not fully shown", ozone->animations.cursor_alpha, 1);

   /* animated */
   settle_at_top();
   before                 = ozone->animations.scroll_y;
   menu_st->selection_ptr = far_idx;
   menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, before),
         "animated: list jumped instead of tweening",
         ozone->animations.scroll_y, before);
   CHECK(ozone->animations.cursor_alpha == 0.0f,
         "animated: cursor fade not running", ozone->animations.cursor_alpha, 0);

   /* later: same fade, clock not moved, another compute */
   ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, far_idx)),
         "later: a compute after the iteration that started the fade tweened again",
         ozone->animations.scroll_y, centred_scroll(ozone, far_idx));
   CHECK(ozone->animations.cursor_alpha == 1.0f,
         "later: cursor not fully shown", ozone->animations.cursor_alpha, 1);

   /* animated, run to the end */
   settle_at_top();
   menu_st->selection_ptr = far_idx;
   menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   render();
   advance_animations();
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, far_idx)),
         "animated: tween did not end on the selection",
         ozone->animations.scroll_y, centred_scroll(ozone, far_idx));
   CHECK(ozone->animations.cursor_alpha == 1.0f,
         "animated: cursor fade did not finish", ozone->animations.cursor_alpha, 1);

   /* Turning reduced motion on also settles an active selection tween. */
   settle_at_top();
   menu_st->selection_ptr = far_idx;
   menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   render();
   config_get_ptr()->bools.ozone_reduce_motion = true;
   render();
   CHECK(ozone->reduce_motion, "reduced motion preference not applied", 0, 0);
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, far_idx)),
         "reduced motion did not settle the active scroll",
         ozone->animations.scroll_y, centred_scroll(ozone, far_idx));
   CHECK(ozone->animations.cursor_alpha == 1.0f,
         "reduced motion hides focus", ozone->animations.cursor_alpha, 1);
   settle_at_top();
   menu_st->selection_ptr = far_idx;
   menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, far_idx)),
         "reduced motion still animates selection",
         ozone->animations.scroll_y, centred_scroll(ozone, far_idx));
   config_get_ptr()->bools.ozone_reduce_motion = false;
   render();

   /* sidebar */
   settle_at_top();
   ozone_go_to_sidebar(ozone, false, (uintptr_t)ozone);
   render();
   advance_animations();
   render();
   CHECK((ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR) != 0,
         "fixture: cursor did not reach the sidebar", 0, 0);
   before                 = ozone->animations.scroll_y;
   menu_st->selection_ptr = far_idx;
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, far_idx)),
         "sidebar: list behind the sidebar not re-centred",
         ozone->animations.scroll_y, centred_scroll(ozone, far_idx));
   CHECK(!SCROLL_NEAR(before, centred_scroll(ozone, far_idx)),
         "fixture: sidebar lane does not move the list", before, 0);

   /* past end: still in the sidebar */
   menu_st->selection_ptr = size + 3;
   render();
   CHECK(SCROLL_NEAR(ozone->animations.scroll_y, centred_scroll(ozone, size - 1)),
         "past end: list not centred on the last entry",
         ozone->animations.scroll_y, centred_scroll(ozone, size - 1));
   ozone->animations.scroll_y = 0.0f;
   ozone->flags              |= OZONE_FLAG_NEED_COMPUTE;
   render();
   CHECK(ozone->animations.scroll_y == 0.0f,
         "past end: an unchanged selection re-centred the list",
         ozone->animations.scroll_y, 0);
   menu_st->selection_ptr = 0;

   /* A hidden narrow-window artwork pane still offers the fullscreen viewer. */
   ozone->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
   ozone->flags |= OZONE_FLAG_WANT_THUMBNAIL_BAR;
   ozone->show_thumbnail_bar = false;
   ozone->hide_thumbnail_bar = true;
   config_get_ptr()->uints.gfx_thumbnails = 1;
   CHECK(ozone_fullscreen_thumbnails_available(ozone, menu_st),
         "hidden artwork pane disables fullscreen viewing", 0, 0);

   /* Cover rows retain list navigation and keep only visible artwork alive. */
   {
      static playlist_config_t cfg;
      struct playlist_entry item;
      playlist_t *playlist;
      size_t idx, allocated = 0;
      char label[32];
      char path[640];
      snprintf(path, sizeof(path), "%s/covers.lpl", fixture_dir);
      memset(&cfg, 0, sizeof(cfg));
      cfg.capacity = 64;
      playlist_config_set_path(&cfg, path);
      playlist = playlist_init(&cfg);
      CHECK(playlist != NULL, "cover fixture playlist failed", 0, 0);
      if (playlist)
      {
         memset(&item, 0, sizeof(item));
         item.core_path = (char*)"/cores/fixture.so";
         item.core_name = (char*)"Fixture Core";
         item.db_name = (char*)"Test.lpl";
         for (idx = 0; idx < entries()->size; idx++)
         {
            snprintf(label, sizeof(label), "Cover %u", (unsigned)idx);
            item.label = label;
            item.path = label;
            playlist_push(playlist, &item);
            entries()->list[idx].type = FILE_TYPE_RPL_ENTRY;
            entries()->list[idx].entry_idx = idx;
         }
         playlist_set_cached_external(playlist);
         config_get_ptr()->bools.playlist_show_sublabels = true;
         config_get_ptr()->bools.ozone_playlist_cover_list = true;
         config_get_ptr()->bools.network_on_demand_thumbnails = false;
         ozone->flags |= OZONE_FLAG_IS_PLAYLIST | OZONE_FLAG_NEED_COMPUTE;
         ozone->flags &= ~OZONE_FLAG_EMPTY_PLAYLIST;
         ozone->depth = 1;
         {
            runloop_state_t *loop = runloop_state_get_ptr();
            uint32_t flags = loop->flags;
            bool threaded = task_queue_is_threaded();
            float delta = anim_get_ptr()->delta_time;
            bool pause = config_get_ptr()->bools.menu_pause_libretro;
            unsigned type = config_get_ptr()->uints.gfx_thumbnails;
            loop->flags = (flags | RUNLOOP_FLAG_CORE_RUNNING) & ~RUNLOOP_FLAG_PAUSED;
            config_get_ptr()->bools.menu_pause_libretro = false;
            /* Freeze the stream before its first tick. Even a failed
             * synchronous lookup writes the playlist content path. */
            task_queue_set_threaded();
            anim_get_ptr()->delta_time = 0;
            render();
            CHECK(ozone->cover_path && !ozone->cover_path->content_path[0],
                  "live core probes covers on menu entry", 1, 0);
            config_get_ptr()->bools.network_on_demand_thumbnails = true;
            config_get_ptr()->uints.gfx_thumbnails = type == 1 ? 2 : 1;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            CHECK(ozone->cover_path && !ozone->cover_path->content_path[0],
                  "live core probes covers on refresh", 1, 0);
            config_get_ptr()->bools.network_on_demand_thumbnails = false;
            config_get_ptr()->bools.menu_pause_libretro = true;
            config_get_ptr()->uints.gfx_thumbnails = type;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            CHECK(ozone->cover_path->content_path[0], "paused menu skips initial covers", 0, 1);
            task_queue_unset_threaded();
            config_get_ptr()->bools.menu_pause_libretro = false;
            ozone->cover_path->content_path[0] = 0;
            ozone->cover_load_visible = true;
            config_get_ptr()->uints.gfx_thumbnails = type == 1 ? 2 : 1;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            CHECK(ozone->cover_path->content_path[0], "unthreaded menu skips covers", 0, 1);
            config_get_ptr()->uints.gfx_thumbnails = type;
            if (threaded)
               task_queue_set_threaded();
            anim_get_ptr()->delta_time = delta;
            config_get_ptr()->bools.menu_pause_libretro = pause;
            loop->flags = flags;
         }
         CHECK(ozone->cover_list, "cover list preference not applied", 0, 0);
         {
            unsigned saved_flags = ozone->flags;
            size_t saved_selection = menu_st->selection_ptr;
            size_t saved_terms = ozone->num_search_terms_old;
            bool saved_sidebar = ozone->show_sidebar;
            unsigned saved_type = entries()->list[0].type;
            bool saved_runtime = config_get_ptr()->bools.content_runtime_log;
            bool saved_aggregate = config_get_ptr()->bools.content_runtime_log_aggregate;
            config_get_ptr()->bools.content_runtime_log = false;
            config_get_ptr()->bools.content_runtime_log_aggregate = false;
            ozone->show_sidebar = true;
            ozone->flags |= OZONE_FLAG_EMPTY_PLAYLIST | OZONE_FLAG_CURSOR_IN_SIDEBAR;
            ozone->num_search_terms_old = 1;
            menu_st->selection_ptr = 2;
            menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE;
            ozone_populate_entries(ozone, "", "", 0);
            CHECK(!(ozone->flags & (OZONE_FLAG_EMPTY_PLAYLIST | OZONE_FLAG_CURSOR_IN_SIDEBAR))
                  && menu_st->selection_ptr == 2,
                  "clearing an empty search does not restore list focus and selection", 0, 0);
            ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
            ozone->flags &= ~OZONE_FLAG_EMPTY_PLAYLIST;
            ozone->num_search_terms_old = 1;
            menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE;
            ozone_populate_entries(ozone, "", "", 0);
            CHECK(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR,
                  "clearing a nonempty search overrides deliberate sidebar focus", 0, 0);
            entries()->list[0].type = FILE_TYPE_NONE;
            ozone->flags |= OZONE_FLAG_EMPTY_PLAYLIST;
            ozone->num_search_terms_old = 1;
            menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE;
            ozone_populate_entries(ozone, "", "", 0);
            CHECK(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR,
                  "clearing a search enters a list that is still empty", 0, 0);
            ozone->flags &= ~(OZONE_FLAG_IS_PLAYLIST | OZONE_FLAG_NEED_COMPUTE);
            ozone->selection = 0;
            menu_st->selection_ptr = 0;
            menu_st->flags |= MENU_ST_FLAG_PREVENT_POPULATE;
            ozone_populate_entries(ozone, "", "", 0);
            CHECK(ozone->flags & OZONE_FLAG_NEED_COMPUTE,
                  "staged replacement leaves rows unmeasured", 0, 0);
            entries()->list[0].type = saved_type;
            ozone->show_sidebar = saved_sidebar;
            ozone->flags = saved_flags | OZONE_FLAG_NEED_COMPUTE;
            ozone->num_search_terms_old = saved_terms;
            menu_st->selection_ptr = saved_selection;
            ozone_selection_changed(ozone, false);
            config_get_ptr()->bools.content_runtime_log = saved_runtime;
            config_get_ptr()->bools.content_runtime_log_aggregate = saved_aggregate;
         }
         {
            struct playlist_entry association;
            const struct playlist_entry *selected = NULL;
            memset(&association, 0, sizeof(association));
            playlist_set_default_core_path(playlist, "/cores/default.so");
            playlist_set_default_core_name(playlist, "Playlist Core");
            menu_st->selection_ptr = 0;
            ozone_update_content_metadata(ozone, false, false, true, false);
            CHECK(strstr(ozone->selection_core_name, "Fixture Core") != NULL,
                  "metadata default overrides an explicit core", 0, 0);
            association.core_path = FILE_PATH_DETECT;
            association.core_name = FILE_PATH_DETECT;
            playlist_update(playlist, 0, &association);
            ozone_update_content_metadata(ozone, false, false, true, false);
            CHECK(strstr(ozone->selection_core_name, "Playlist Core") != NULL,
                  "sidebar omits inherited core with runtime logging disabled", 0, 0);
            CHECK(strstr(ozone->selection_playtime,
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED)) != NULL,
                  "core metadata enables disabled runtime information", 0, 0);
            playlist_get_index(playlist, 0, &selected);
            CHECK(selected && PLAYLIST_RUNTIME_STATUS(selected) == PLAYLIST_RUNTIME_UNKNOWN,
                  "core metadata refresh updates disabled runtime state", 0, 0);
            playlist_set_default_core_path(playlist, FILE_PATH_DETECT);
            ozone_update_content_metadata(ozone, false, false, true, false);
            CHECK(strstr(ozone->selection_core_name, msg_hash_to_str(MSG_AUTODETECT)) != NULL,
                  "unresolved sidebar default is advertised as assigned", 0, 0);
            association.core_path = "/cores/fixture.so";
            association.core_name = "Fixture Core";
            playlist_update(playlist, 0, &association);
            ozone_update_content_metadata(ozone, false, false, true, false);
         }
         {
            ozone_node_t *node = (ozone_node_t*)entries()->list[0].userdata;
            unsigned row_height = ozone->cover_row_height;
            CHECK(node->cover && strstr(node->cover->sublabel, "Fixture Core"),
                  "visible card lacks assigned-core metadata", 0, 0);
            if (node->cover)
            {
               struct playlist_entry card = {0};
               char name[] = "Fixture Core";
               card.core_name = name;
               card.core_path = (char*)"/cores/fixture.so";
               card.db_name = (char*)"Test.lpl";
               ozone_cover_sublabel(node->cover, &card, true, NULL, NULL);
               harness_utf8_copies = 0;
               ozone_cover_sublabel(node->cover, &card, true, NULL, NULL);
               CHECK(!harness_utf8_copies, "unchanged cover rebuilt", harness_utf8_copies, 0);
               name[0] = 'M';
               ozone_cover_sublabel(node->cover, &card, true, NULL, NULL);
               CHECK(strstr(node->cover->sublabel, "Mixture Core\nTest") != NULL,
                     "in-place core rename lost", 0, 0);
               card.db_name = (char*)"Tes.lpl";
               ozone_cover_sublabel(node->cover, &card, true, NULL, NULL);
               CHECK(string_is_equal(strchr(node->cover->sublabel, '\n'), "\nTes"),
                     "shorter system left a stale suffix", 0, 0);
               card.core_name = NULL;
               ozone_cover_sublabel(node->cover, &card, true, NULL, NULL);
               CHECK(string_is_equal(node->cover->sublabel, "Tes"),
                     "removed core still visible", 0, 0);
            }
            config_get_ptr()->bools.playlist_show_sublabels = false;
            render();
            CHECK(node->cover && !*node->cover->sublabel,
                  "playlist sublabel preference is ignored", 0, 0);
            config_get_ptr()->bools.playlist_show_sublabels = true;
            render();
            menu_st->selection_ptr = 1;
            menu_st->driver_ctx->navigation_set(menu_st->userdata, false);
            render();
            CHECK(ozone->cover_row_height == row_height,
                  "selected-only metadata changes card height",
                  ozone->cover_row_height, row_height);
         }
         for (idx = 0; idx < entries()->size; idx++)
         {
            ozone_node_t *node = (ozone_node_t*)entries()->list[idx].userdata;
            CHECK(OZONE_NODE_HEIGHT(node) == ozone->cover_row_height,
                  "cover row has unstable height", OZONE_NODE_HEIGHT(node),
                  ozone->cover_row_height);
            allocated += node->cover != NULL;
         }
         CHECK(allocated > 0 && allocated < entries()->size,
               "cover allocation is not limited to visible rows", allocated, entries()->size);
         {
            unsigned old_type = config_get_ptr()->uints.gfx_thumbnails;
            unsigned new_type = old_type == 1 ? 2 : 1;
            ozone_node_t *node = (ozone_node_t*)entries()->list[ozone->cover_first].userdata;
            ozone_cover_t *cover = node->cover;
            float old_scroll = ozone->animations.scroll_y;
            cover->image.status = GFX_THUMBNAIL_STATUS_PENDING;
            cover_cancel_expected_node = node;
            cover_cancel_count = 0;
            cover_cancel_status = GFX_THUMBNAIL_STATUS_UNKNOWN;
            config_get_ptr()->uints.gfx_thumbnails = new_type;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            cover_cancel_expected_node = NULL;
            CHECK(cover_cancel_count == 1 && cover_cancel_status == GFX_THUMBNAIL_STATUS_PENDING,
                  "refresh resets targets before invalidating older requests", 0, 0);
            CHECK(node->cover == cover && ozone->cover_thumbnail_type == new_type,
                  "refresh replaces cover ownership or retains old type", 0, 0);
            cover_cancel_count = 0;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            CHECK(!cover_cancel_count, "unchanged thumbnail type repeatedly cancels requests", 0, 0);
            config_get_ptr()->uints.gfx_thumbnails = old_type;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            cover_cancel_count = 0;
            config_get_ptr()->uints.gfx_thumbnails = new_type;
            ozone->animations.scroll_y -= ozone->cover_row_height;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            CHECK(cover_cancel_count == 1, "eviction and refresh cancel the same batch twice", 0, 0);
            config_get_ptr()->uints.gfx_thumbnails = old_type;
            ozone->animations.scroll_y = old_scroll;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
         }
         {
            ozone_node_t *node = (ozone_node_t*)entries()->list[0].userdata;
            if (node->cover)
            {
               unsigned old_type = config_get_ptr()->uints.gfx_thumbnails;
               playlist_set_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT,
                     PLAYLIST_THUMBNAIL_MODE_BOXARTS);
               gfx_thumbnail_set_system(menu_st->thumbnail_path_data, "covers", playlist);
               ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
               node->cover->image.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
               config_get_ptr()->uints.gfx_thumbnails = old_type == 1 ? 2 : 1;
               ozone_refresh_thumbnail_image(ozone, 0, MENU_THUMBNAIL_REFRESH_TYPE);
               ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
               CHECK(node->cover->image.status == GFX_THUMBNAIL_STATUS_AVAILABLE,
                     "global type cycle discards a playlist's explicit cover", 0, 0);
               config_get_ptr()->uints.gfx_thumbnails = PLAYLIST_THUMBNAIL_MODE_BOXARTS - 1;
               playlist_set_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT,
                     PLAYLIST_THUMBNAIL_MODE_DEFAULT);
               ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
               CHECK(node->cover->image.status == GFX_THUMBNAIL_STATUS_AVAILABLE,
                     "inheriting the same artwork type discards the cover", 0, 0);
               playlist_set_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT,
                     PLAYLIST_THUMBNAIL_MODE_BOXARTS);
               ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
               CHECK(node->cover->image.status == GFX_THUMBNAIL_STATUS_AVAILABLE,
                     "selecting the same artwork type discards the cover", 0, 0);
               {
                  size_t old_selection = menu_st->selection_ptr;
                  size_t old_index = menu_st->thumbnail_path_data->playlist_index;
                  enum playlist_thumbnail_mode old_mode = menu_st->thumbnail_path_data->playlist_right_mode;
                  menu_st->selection_ptr = 0;
                  menu_st->thumbnail_path_data->playlist_index = entries()->list[0].entry_idx;
                  menu_st->thumbnail_path_data->playlist_right_mode = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
                  CHECK(ozone_fullscreen_primary_thumbnail(ozone, menu_st,
                           PLAYLIST_THUMBNAIL_MODE_BOXARTS - 1) == &node->cover->image,
                        "fullscreen skips a ready cover with the same inherited type", 0, 0);
                  CHECK(ozone_fullscreen_primary_thumbnail(ozone, menu_st,
                           PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS - 1) == &ozone->thumbnails.right,
                        "fullscreen borrows box art for a screenshot", 0, 0);
                  menu_st->selection_ptr = old_selection;
                  menu_st->thumbnail_path_data->playlist_index = old_index;
                  menu_st->thumbnail_path_data->playlist_right_mode = old_mode;
               }
               config_get_ptr()->uints.gfx_thumbnails = old_type;
               playlist_set_thumbnail_mode(playlist, PLAYLIST_THUMBNAIL_RIGHT,
                     PLAYLIST_THUMBNAIL_MODE_DEFAULT);
               node->cover->image.status = GFX_THUMBNAIL_STATUS_MISSING;
               ozone_refresh_thumbnail_image(ozone, 0, MENU_THUMBNAIL_REFRESH_CONTENT);
               CHECK(node->cover->image.status == GFX_THUMBNAIL_STATUS_UNKNOWN,
                     "artwork refresh retains a missing-image placeholder", 0, 0);
            }
         }
         ozone->animations.scroll_y = -(float)(ozone->entries_height - 120);
         render();
         CHECK(!((ozone_node_t*)entries()->list[0].userdata)->cover,
               "scrolling retains offscreen artwork", 0, 0);
         idx = ozone->cover_first;
         if (idx < entries()->size)
         {
            ozone_node_t *node = (ozone_node_t*)entries()->list[idx].userdata;
            ozone_snapshot_visible(ozone, entries(), idx, idx);
            CHECK(!ozone->entries_old[0].node.cover && node->cover,
                  "outgoing snapshot aliases live artwork", 0, 0);
         }
         {
            unsigned saved_dims = ozone->last_dims;
            cover_cancel_count = 0;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            CHECK(!cover_cancel_count, "stable cover viewport cancels requests", 0, 0);
            cover_cancel_expected_node = (ozone_node_t*)entries()->list[ozone->cover_first].userdata;
            cover_cancel_saw_live = false;
            cover_cancel_count = 0;
            ozone->last_dims = VIDEO_SCALE_PACK(640, 16);
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            cover_cancel_expected_node = NULL;
            CHECK(cover_cancel_count == 1 && cover_cancel_saw_live,
                  "eviction does not cancel once before freeing targets", 0, 0);
            CHECK(ozone->cover_first == ozone->cover_end,
                  "short window allocates offscreen artwork", 0, 0);
            ozone->last_dims = saved_dims;
         }
         {
            size_t saved_selection = menu_st->selection_ptr;
            unsigned saved_remember = config_get_ptr()->uints.menu_remember_selection;
            ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR
                  | OZONE_FLAG_EMPTY_PLAYLIST | OZONE_FLAG_NEED_COMPUTE;
            config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_OFF;
            render();
            ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT);
            CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
                  "new cover entries retain empty state and block sidebar entry", 0, 0);
            config_get_ptr()->uints.menu_remember_selection = saved_remember;
            ozone->flags &= ~(OZONE_FLAG_CURSOR_IN_SIDEBAR | OZONE_FLAG_EMPTY_PLAYLIST);
            menu_st->selection_ptr = saved_selection;
         }
         {
            unsigned saved_flags = ozone->flags;
            unsigned saved_flags2 = ozone->flags2;
            bool collapse = config_get_ptr()->bools.ozone_collapse_sidebar;
            ozone_node_t *node;
            ozone_cover_t *art;
            ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
            node = (ozone_node_t*)entries()->list[ozone->cover_first].userdata;
            art = node->cover;
            ozone->flags2 &= ~OZONE_FLAG2_BLOCK_ANIMATION;
            ozone_list_cache(ozone, MENU_LIST_PLAIN, 0);
            CHECK(!(ozone->flags2 & OZONE_FLAG2_BLOCK_ANIMATION),
                  "cover list blocks game actions transition", 0, 0);
            CHECK(art && !node->cover && ozone->entries_old_size
                  && ozone->entries_old[0].node.cover == art,
                  "outgoing rows did not take ownership of visible covers", 0, 0);
            ozone->depth = 2;
            ozone->sidebar_offset = 0;
            ozone_list_open(ozone, collapse, true);
            anim_clock += 50000;
            gfx_animation_update(anim_clock, false, 1.0f, harness_dims);
            CHECK((ozone->flags & OZONE_FLAG_DRAW_OLD_LIST)
                  && ozone->animations.list_alpha > 0.0f
                  && ozone->animations.list_alpha < 1.0f,
                  "cover list cuts directly to game actions", 0, 0);
            advance_animations();
            CHECK(!(ozone->flags & OZONE_FLAG_DRAW_OLD_LIST)
                  && !ozone->entries_old[0].node.cover,
                  "completed transition retains cover art", 0, 0);
            ozone->depth = 1;
            ozone->flags |= OZONE_FLAG_IS_PLAYLIST;
            ozone_list_open(ozone, collapse, true);
            anim_clock += 50000;
            gfx_animation_update(anim_clock, false, 1.0f, harness_dims);
            CHECK(ozone->animations.list_alpha > 0.0f
                  && ozone->animations.list_alpha < 1.0f,
                  "game actions cut directly back to covers", 0, 0);
            advance_animations();
            ozone->reduce_motion = true;
            ozone->depth = 2;
            ozone_list_open(ozone, collapse, true);
            CHECK(!(ozone->flags & OZONE_FLAG_DRAW_OLD_LIST)
                  && ozone->animations.list_alpha == 1.0f,
                  "reduced motion still animates game actions", 0, 0);
            ozone->depth = 1;
            ozone_list_open(ozone, collapse, true);
            ozone->reduce_motion = false;
            ozone->flags = saved_flags;
            ozone->flags2 = saved_flags2;
         }
         ozone->cover_list = false;
         ozone_update_covers(ozone, entries(), menu_st, config_get_ptr());
         for (idx = 0; idx < entries()->size; idx++)
            CHECK(!((ozone_node_t*)entries()->list[idx].userdata)->cover,
                  "switching to text retains cover resources", 0, 0);
         config_get_ptr()->bools.ozone_playlist_cover_list = false;
         /* Icon Thumbnail: text rows stream icons for the visible rows only */
         {
            unsigned saved_icons = config_get_ptr()->uints.menu_icon_thumbnails;
            size_t outgoing      = 0;
            allocated            = 0;
            CHECK(menu_setting_find_enum(MENU_ENUM_LABEL_ICON_THUMBNAILS)
                  && !menu_setting_find_enum(MENU_ENUM_LABEL_XMB_VERTICAL_THUMBNAILS),
                  "Ozone settings lack Icon Thumbnail or show XMB's layout", 0, 0);
            config_get_ptr()->uints.menu_icon_thumbnails =
                  PLAYLIST_THUMBNAIL_MODE_BOXARTS - PLAYLIST_THUMBNAIL_MODE_OFF;
            ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
            render();
            for (idx = 0; idx < entries()->size; idx++)
               allocated += ((ozone_node_t*)entries()->list[idx].userdata)->cover != NULL;
            CHECK(allocated > 0 && allocated < entries()->size,
                  "icon thumbnails are not limited to visible rows",
                  allocated, entries()->size);
            CHECK(ozone->cover_end > ozone->cover_first
                  && ((ozone_node_t*)entries()->list[ozone->cover_first].userdata)->cover,
                  "first visible row has no icon thumbnail", 0, 0);
            ozone_list_cache(ozone, MENU_LIST_PLAIN, 0);
            for (idx = 0; idx < ozone->entries_old_size; idx++)
               outgoing += ozone->entries_old[idx].node.cover != NULL;
            for (idx = 0; idx < entries()->size; idx++)
               CHECK(!((ozone_node_t*)entries()->list[idx].userdata)->cover,
                     "outgoing rows share icon thumbnails with the live list", 0, 0);
            CHECK(outgoing > 0 && outgoing <= allocated,
                  "outgoing rows did not take the icon thumbnails", outgoing, allocated);
            ozone_release_old_covers(ozone);
            for (idx = 0; idx < ozone->entries_old_size; idx++)
               CHECK(!ozone->entries_old[idx].node.cover,
                     "finished transition retains icon thumbnails", 0, 0);
            render();
            config_get_ptr()->uints.menu_icon_thumbnails = 0;
            render();
            for (idx = 0; idx < entries()->size; idx++)
               CHECK(!((ozone_node_t*)entries()->list[idx].userdata)->cover,
                     "turning Icon Thumbnail off retains icons", 0, 0);
            config_get_ptr()->uints.menu_icon_thumbnails = saved_icons;
         }
         {
            size_t saved_size = entries()->size;
            size_t saved_selection = menu_st->selection_ptr;
            unsigned saved_flags = ozone->flags;
            unsigned saved_remember = config_get_ptr()->uints.menu_remember_selection;
            menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)entries()->list[0].actiondata;
            enum msg_hash_enums saved_enum = cbs->enum_idx;
            gfx_surface_t *saved_file = ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_FILE];
            gfx_surface_t *saved_info = ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO];
            entries()->size = 1;
            menu_st->selection_ptr = 0;
            cbs->enum_idx = MENU_ENUM_LABEL_PLAYLIST_ENTRY;
            ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_FILE] = NULL;
            ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO] = NULL;
            config_get_ptr()->uints.menu_remember_selection = MENU_REMEMBER_SELECTION_OFF;
            ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR | OZONE_FLAG_NEED_COMPUTE;
            render();
            ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT);
            CHECK(!(ozone->flags & (OZONE_FLAG_EMPTY_PLAYLIST | OZONE_FLAG_CURSOR_IN_SIDEBAR)),
                  "missing icons block entry into a single-game text playlist", 0, 0);
            entries()->list[0].type = MENU_INFO_MESSAGE;
            cbs->enum_idx = MENU_ENUM_LABEL_NO_PLAYLIST_ENTRIES_AVAILABLE;
            ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
            render();
            CHECK(ozone->flags & OZONE_FLAG_EMPTY_PLAYLIST,
                  "missing icons make the empty-playlist placeholder navigable", 0, 0);
            entries()->list[0].type = FILE_TYPE_RPL_ENTRY;
            entries()->size = saved_size;
            menu_st->selection_ptr = saved_selection;
            cbs->enum_idx = saved_enum;
            ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_FILE] = saved_file;
            ozone->icons_textures[OZONE_ENTRIES_ICONS_TEXTURE_CORE_INFO] = saved_info;
            config_get_ptr()->uints.menu_remember_selection = saved_remember;
            ozone->flags = saved_flags | OZONE_FLAG_NEED_COMPUTE;
         }
         ozone->flags &= ~OZONE_FLAG_IS_PLAYLIST;
         playlist_set_cached_external(NULL);
         playlist_free(playlist);
      }
   }

   check_cover_retirement();

   /* Overflow navigation never moves the covered entry. */
   {
      size_t saved_selection = menu_st->selection_ptr;
      bool saved_panel_wrap = config_get_ptr()->bools.menu_navigation_wraparound_enable;
      config_get_ptr()->bools.menu_navigation_wraparound_enable = false;
      ozone->footer_labels.more.show = true;
      ozone->more_count = 2;
      ozone->more_items[0].label = "Search";
      ozone->more_items[0].action = MENU_ACTION_SEARCH;
      ozone->more_items[1].label = "Info";
      ozone->more_items[1].action = MENU_ACTION_INFO;
      {
         bool saved_sidebar = ozone->show_sidebar;
         unsigned saved_flags = ozone->flags;
         unsigned saved_flags2 = ozone->flags2;
         unsigned saved_depth = ozone->depth;
         ozone->show_sidebar = false;
         ozone->depth = 1;
         ozone->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
         ozone->flags2 &= ~(OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
               | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS);
         menu_st->selection_ptr = entries()->size - 1;
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
               == MENU_ACTION_NOOP && ozone->more_open,
               "hidden-sidebar root endpoint cannot open More", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         menu_st->selection_ptr = 0;
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
               == MENU_ACTION_RIGHT && !ozone->more_open,
               "More replaces hidden-sidebar fast scroll before endpoint", 0, 0);
         menu_st->selection_ptr = entries()->size - 1;
         ozone->depth = 2;
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
               == MENU_ACTION_RIGHT && !ozone->more_open,
               "More replaces submenu Right action", 0, 0);
         ozone->depth = 1;
         ozone->more_dispatching = true;
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
               == MENU_ACTION_RIGHT && !ozone->more_open,
               "overflow Right recursively reopens More", 0, 0);
         ozone->more_dispatching = false;
         ozone->flags2 |= OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
               == MENU_ACTION_RIGHT && !ozone->more_open,
               "More opens during fullscreen transition", 0, 0);
         ozone->flags2 &= ~OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
         ozone->show_sidebar = true;
         menu_st->selection_ptr = 0;
         CHECK(ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT)
               == MENU_ACTION_NOOP && ozone->more_open,
               "visible-sidebar root cannot open More", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         ozone->show_sidebar = saved_sidebar;
         ozone->flags = saved_flags;
         ozone->flags2 = saved_flags2;
         ozone->depth = saved_depth;
         menu_st->selection_ptr = saved_selection;
      }
      CHECK(ozone_open_more(ozone, menu_st), "More does not open", 0, 0);
      ozone->pointer.pos = VIDEO_POS_PACK(200, 200);
      CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN) == MENU_ACTION_NOOP
            && ozone->more_selection == 1 && menu_st->selection_ptr == saved_selection,
            "panel navigation moves covered selection", 0, 0);
      CHECK(ozone->more_pointer_pos == ozone->pointer.pos,
            "keyboard navigation leaves a stale hover anchor", 0, 0);
      CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_OK) == MENU_ACTION_INFO
            && !ozone->more_open, "panel confirmation loses binding", 0, 0);
      CHECK(ozone_open_more(ozone, menu_st), "More does not reopen", 0, 0);
      CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL)
            == MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL
            && !ozone->more_open, "Back does not dismiss panel", 0, 0);
      CHECK(ozone_open_more(ozone, menu_st), "More does not reopen", 0, 0);
      menu_st->selection_ptr++;
      CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_OK) == MENU_ACTION_NOOP
            && !ozone->more_open, "changed selection dispatches old action", 0, 0);
      menu_st->selection_ptr = saved_selection;
      CHECK(ozone_open_more(ozone, menu_st), "More does not reopen", 0, 0);
      ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_TAP, NULL,
            &ozone->draw_entry.entry, 0);
      CHECK(!ozone->more_open && menu_st->selection_ptr == saved_selection,
            "outside tap reaches covered list", 0, 0);
      ozone->footer_labels.more.show = true;
      ozone->more_count = 2;
      CHECK(ozone_open_more(ozone, menu_st), "close control panel does not open", 0, 0);
      ozone_pointer_up(ozone, ozone->more_x + 1, ozone->more_y + 1, 0,
            MENU_INPUT_GESTURE_TAP, NULL, &ozone->draw_entry.entry, 0);
      CHECK(ozone->more_open, "panel title tap dismisses the actions", 0, 0);
      ozone_pointer_up(ozone, ozone->more_x + ozone->more_width - 1,
            ozone->more_y + 1, 0, MENU_INPUT_GESTURE_SHORT_PRESS, NULL,
            &ozone->draw_entry.entry, 0);
      CHECK(ozone->more_open, "holding close dismisses without a tap", 0, 0);
      ozone_pointer_up(ozone, ozone->more_x + ozone->more_width - 1,
            ozone->more_y + 1, 0, MENU_INPUT_GESTURE_TAP, NULL,
            &ozone->draw_entry.entry, 0);
      CHECK(!ozone->more_open && menu_st->selection_ptr == saved_selection,
            "header close does not dismiss without moving the covered selection", 0, 0);
      {
         unsigned saved_dims = ozone->last_dims;
         size_t idx, page;
         ozone->more_count = 14;
         for (idx = 0; idx < ozone->more_count; idx++)
         {
            ozone->more_items[idx].label = "Info";
            ozone->more_items[idx].action = MENU_ACTION_INFO;
         }
         CHECK(ozone_open_more(ozone, menu_st), "paging panel does not open", 0, 0);
         page = ozone->more_rows;
         CHECK(page && page < ozone->more_count, "paging fixture fits every row", 0, 0);
         CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_RIGHT) == MENU_ACTION_NOOP
               && ozone->more_selection == page, "Right does not advance one page", 0, 0);
         CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_UP) == MENU_ACTION_NOOP
               && !ozone->more_selection, "page up does not return to first action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_END);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_DOWN);
         CHECK(ozone->more_selection == 13, "page down passes last action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_HOME);
         ozone_more_input(ozone, menu_st, MENU_ACTION_LEFT);
         CHECK(!ozone->more_selection, "page up passes first action", 0, 0);
         CHECK(menu_st->selection_ptr == saved_selection,
               "paging moves covered selection", 0, 0);
         ozone->pointer.type = MENU_POINTER_TOUCHSCREEN;
         ozone->pointer.y_accel = 48.0f;
         menu_st->input_state.pointer.y_accel = 48.0f;
         ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_SWIPE_UP, NULL,
               &ozone->draw_entry.entry, 0);
         CHECK(ozone->more_open && ozone->more_selection == page,
               "touch swipe up does not advance panel page", 0, 0);
         CHECK(!ozone->pointer.y_accel && !menu_st->input_state.pointer.y_accel,
               "captured swipe retains underlying list momentum", 0, 0);
         ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_SWIPE_DOWN, NULL,
               &ozone->draw_entry.entry, 0);
         CHECK(ozone->more_open && !ozone->more_selection,
               "touch swipe down does not return to first panel page", 0, 0);
         ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_SWIPE_DOWN, NULL,
               &ozone->draw_entry.entry, 0);
         CHECK(!ozone->more_selection, "touch paging passes first action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_END);
         ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_SWIPE_UP, NULL,
               &ozone->draw_entry.entry, 0);
         CHECK(ozone->more_selection == 13 && menu_st->selection_ptr == saved_selection,
               "touch paging passes last action or moves covered list", 0, 0);
         ozone->pointer.y_accel = 32.0f;
         menu_st->input_state.pointer.y_accel = 32.0f;
         ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_TAP, NULL,
               &ozone->draw_entry.entry, 0);
         CHECK(!ozone->more_open && !ozone->pointer.y_accel
               && !menu_st->input_state.pointer.y_accel,
               "outside tap lends momentum to covered list", 0, 0);
         CHECK(ozone_open_more(ozone, menu_st), "More does not reopen", 0, 0);
         ozone->last_dims = VIDEO_SCALE_PACK(640, 1);
         CHECK(ozone_more_input(ozone, menu_st, MENU_ACTION_OK) == MENU_ACTION_NOOP
               && !ozone->more_open, "invisible panel retains input or dispatches", 0, 0);
         ozone->last_dims = saved_dims;
      }
      {
         settings_t *settings = config_get_ptr();
         bool saved_wrap = settings->bools.menu_navigation_wraparound_enable;
         ozone->more_count = 14;
         CHECK(ozone_open_more(ozone, menu_st), "wrap panel does not open", 0, 0);
         settings->bools.menu_navigation_wraparound_enable = false;
         ozone_more_input(ozone, menu_st, MENU_ACTION_UP);
         CHECK(!ozone->more_selection, "disabled wrap passes the first action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_END);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         CHECK(ozone->more_selection == 13, "disabled wrap passes the last action", 0, 0);
         settings->bools.menu_navigation_wraparound_enable = true;
#ifdef HAVE_AUDIOMIXER
         scroll_sound_count = 0;
#endif
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         CHECK(!ozone->more_selection, "enabled wrap does not reach the first action", 0, 0);
#ifdef HAVE_AUDIOMIXER
         CHECK(scroll_sound_count == 1 && !scroll_sound_up,
               "down wrap does not keep its sound direction", 0, 0);
#endif
         ozone_more_input(ozone, menu_st, MENU_ACTION_UP);
         CHECK(ozone->more_selection == 13, "enabled wrap does not reach the last action", 0, 0);
         ozone_more_geometry(ozone, ozone->last_dims);
         CHECK(ozone->more_first + ozone->more_rows == ozone->more_count,
               "wrapped last action is outside the viewport", 0, 0);
#ifdef HAVE_AUDIOMIXER
         CHECK(scroll_sound_count == 2 && scroll_sound_up,
               "up wrap does not keep its sound direction", 0, 0);
#endif
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_DOWN);
         CHECK(ozone->more_selection == 13, "page down wraps past the last action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_HOME);
         ozone_wheel_scroll(ozone, -1);
         CHECK(!ozone->more_selection, "wheel wraps past the first action", 0, 0);
         CHECK(menu_st->selection_ptr == saved_selection,
               "wrap navigation moves the covered selection", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         settings->bools.menu_navigation_wraparound_enable = saved_wrap;
      }
#ifdef HAVE_AUDIOMIXER
      {
         ozone->more_count = 14;
         CHECK(ozone_open_more(ozone, menu_st), "sound panel does not open", 0, 0);
         scroll_sound_count = 0;
         ozone_more_input(ozone, menu_st, MENU_ACTION_NOOP);
         ozone_more_input(ozone, menu_st, MENU_ACTION_UP);
         CHECK(!scroll_sound_count, "idle frame or endpoint requests a scroll sound", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         CHECK(scroll_sound_count == 1 && !scroll_sound_up,
               "next action does not request the down sound once", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_HOME);
         CHECK(scroll_sound_count == 2 && scroll_sound_up,
               "first action does not request the up sound once", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_HOME);
         CHECK(scroll_sound_count == 2, "Home at first action repeats the sound", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_RIGHT);
         CHECK(scroll_sound_count == 3 && !scroll_sound_up,
               "page down does not request the down sound once", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_LEFT);
         CHECK(scroll_sound_count == 4 && scroll_sound_up,
               "page up does not request the up sound once", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_END);
         CHECK(scroll_sound_count == 5 && !scroll_sound_up,
               "last action does not request the down sound once", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_SCROLL_END);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         CHECK(scroll_sound_count == 5, "endpoint or dismissal requests a scroll sound", 0, 0);
         CHECK(menu_st->selection_ptr == saved_selection,
               "audible panel navigation moves covered selection", 0, 0);
      }
#endif
#ifdef HAVE_ACCESSIBILITY
      {
         settings_t *settings = config_get_ptr();
         access_state_t *access_st = access_state_get_ptr();
         bool saved_enabled = settings->bools.accessibility_enable;
         bool saved_runtime = access_st->enabled;
         unsigned saved_rate = settings->uints.accessibility_narrator_speech_speed;
         settings->bools.accessibility_enable = true;
         access_st->enabled = false;
         settings->uints.accessibility_narrator_speech_speed = 145;
         ozone->more_count = 2;
         ozone->more_items[0].label = "Search";
         ozone->more_items[1].label = "Info";
         ozone->footer_labels.more.str = "More";
         speech_count = 0;
         CHECK(ozone_open_more(ozone, menu_st), "spoken panel does not open", 0, 0);
         CHECK(speech_count == 1 && string_is_equal(speech_text, "More. Search")
               && speech_rate == 145 && speech_priority == 10,
               "panel opening omits context or narrator preferences", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_NOOP);
         ozone_more_input(ozone, menu_st, MENU_ACTION_UP);
         CHECK(speech_count == 1, "idle frame or boundary repeats narration", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         CHECK(speech_count == 2 && string_is_equal(speech_text, "Info"),
               "navigation announces covered entry instead of action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         ozone_wheel_scroll(ozone, -1);
         CHECK(speech_count == 3 && string_is_equal(speech_text, "Search"),
               "wheel selection is not spoken once", 0, 0);
         ozone_wheel_scroll(ozone, -1);
         CHECK(speech_count == 3, "wheel boundary repeats narration", 0, 0);
         ozone->pointer.type = MENU_POINTER_MOUSE;
         ozone->more_pointer_pos = VIDEO_POS_PACK(0, 0);
         ozone->pointer.pos = VIDEO_POS_PACK(ozone->more_x + 20,
               ozone->more_y + ozone->more_header_height + ozone->more_row_height + 1);
         ozone_more_pointer(ozone);
         ozone_more_pointer(ozone);
         CHECK(speech_count == 4 && string_is_equal(speech_text, "Info"),
               "hover selection is not spoken once", 0, 0);
         ozone_pointer_up(ozone, ozone->more_x + 20,
               ozone->more_y + ozone->more_header_height + 1, 0,
               MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &ozone->draw_entry.entry, 0);
         CHECK(speech_count == 5 && string_is_equal(speech_text, "Search"),
               "short press selection is not spoken", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         settings->bools.accessibility_enable = false;
         CHECK(ozone_open_more(ozone, menu_st), "silent panel does not open", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         CHECK(speech_count == 5, "disabled narrator receives speech", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         access_st->enabled = true;
         CHECK(ozone_open_more(ozone, menu_st), "runtime narrator panel does not open", 0, 0);
         CHECK(speech_count == 6, "runtime narrator enable is ignored", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         {
            static frontend_ctx_driver_t focus_frontend;
            frontend_state_t *frontend_st = frontend_state_get_ptr();
            frontend_ctx_driver_t *saved_frontend = frontend_st->current_frontend_ctx;
            menu_entry_t *entry = &ozone->draw_entry.entry;
            const char *label;
            size_t stack_size = MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0);
            focus_frontend.accessibility_speak = ozone_harness_focus_speak;
            frontend_st->current_frontend_ctx = &focus_frontend;
            MENU_ENTRY_INITIALIZE((*entry));
            entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_RICH_LABEL_ENABLED;
            menu_entry_get(entry, 0, menu_st->selection_ptr, NULL, true);
            label = *entry->rich_label ? entry->rich_label : entry->path;
            speech_count = 0;
            CHECK(ozone_open_more(ozone, menu_st), "focus panel does not open", 0, 0);
            ozone->flags |= OZONE_FLAG_CURSOR_MODE;
            ozone_menu_entry_action(ozone, entry, saved_selection, MENU_ACTION_CANCEL);
            CHECK(!ozone->more_open && speech_count == 2 && *label
                  && strstr(speech_text, label),
                  "Back does not narrate the restored entry", 0, 0);
            CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_MODE),
                  "resting pointer can override restored keyboard focus", 0, 0);
            CHECK(menu_st->selection_ptr == saved_selection
                  && MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) == stack_size,
                  "panel Back also backs out of the covered menu", 0, 0);
            CHECK(ozone_open_more(ozone, menu_st), "focus panel does not reopen", 0, 0);
            ozone->flags |= OZONE_FLAG_CURSOR_MODE;
            ozone_pointer_up(ozone, 0, 0, 0, MENU_INPUT_GESTURE_TAP, NULL, entry, 0);
            CHECK(!ozone->more_open && speech_count == 4 && strstr(speech_text, label),
                  "outside tap does not narrate the restored entry", 0, 0);
            CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_MODE),
                  "outside pointer can override restored focus", 0, 0);
            CHECK(menu_st->selection_ptr == saved_selection
                  && MENU_LIST_GET_STACK_SIZE(menu_st->entries.list, 0) == stack_size,
                  "outside dismissal changes the covered menu", 0, 0);
            frontend_st->current_frontend_ctx = saved_frontend;
         }
         speech_count = 0;
         CHECK(ozone_open_more(ozone, menu_st), "repeat-speech panel does not open", 0, 0);
         ozone_menu_entry_action(ozone, &ozone->draw_entry.entry, saved_selection,
               MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL);
         CHECK(speech_count == 2 && string_is_equal(speech_text, "Search"),
               "repeat label does not announce the selected panel action", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_DOWN);
         ozone_menu_entry_action(ozone, &ozone->draw_entry.entry, saved_selection,
               MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL);
         CHECK(speech_count == 4 && string_is_equal(speech_text, "Info"),
               "repeat label announces the covered entry after navigation", 0, 0);
         ozone_menu_entry_action(ozone, &ozone->draw_entry.entry, saved_selection,
               MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE);
         CHECK(speech_count == 5 && string_is_equal(speech_text, "More. Info"),
               "repeat title omits the panel context", 0, 0);
         ozone_menu_entry_action(ozone, &ozone->draw_entry.entry, saved_selection,
               MENU_ACTION_ACCESSIBILITY_SPEAK_TITLE_LABEL);
         CHECK(speech_count == 6 && string_is_equal(speech_text, "More. Info"),
               "repeat title and label omits panel focus", 0, 0);
         CHECK(ozone->more_open && ozone->more_selection == 1
               && menu_st->selection_ptr == saved_selection,
               "repeat narration closes the panel or moves selection", 0, 0);
         access_st->enabled = false;
         settings->bools.accessibility_enable = false;
         ozone_more_input(ozone, menu_st, MENU_ACTION_ACCESSIBILITY_SPEAK_LABEL);
         CHECK(speech_count == 6 && ozone->more_open,
               "disabled narrator receives repeat speech", 0, 0);
         ozone_more_input(ozone, menu_st, MENU_ACTION_CANCEL);
         settings->bools.accessibility_enable = saved_enabled;
         settings->uints.accessibility_narrator_speech_speed = saved_rate;
         access_st->enabled = saved_runtime;
      }
#endif
      ozone->more_dispatching = false;
      config_get_ptr()->bools.menu_navigation_wraparound_enable = saved_panel_wrap;
   }
   /* The preference must be present in the actual Appearance list. */
   {
      menu_displaylist_info_t info;
      size_t idx;
      bool found = false;
      bool found_covers = false;
      menu_entries_clear(entries());
      menu_displaylist_info_init(&info);
      info.list = entries();
      info.path = strdup("");
      info.label = strdup(MENU_ENUM_LABEL_MENU_SETTINGS_STR);
      info.enum_idx = MENU_ENUM_LABEL_MENU_SETTINGS;
      info.type = MENU_SETTING_ACTION;
      menu_displaylist_ctl(DISPLAYLIST_MENU_SETTINGS_LIST, &info, config_get_ptr());
      menu_displaylist_process(&info);
      menu_displaylist_info_free(&info);
      for (idx = 0; idx < entries()->size; idx++)
      {
         const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
               entries()->list[idx].actiondata;
         if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_OZONE_REDUCE_MOTION)
            found = true;
         if (cbs && cbs->enum_idx == MENU_ENUM_LABEL_OZONE_PLAYLIST_COVER_LIST)
            found_covers = true;
      }
      CHECK(found, "Appearance list omits reduced motion", 0, 0);
      CHECK(found_covers, "Appearance list omits cover view", 0, 0);
   }

   {
      size_t saved_selection = menu_st->selection_ptr;
      ozone->last_dims = VIDEO_SCALE_PACK(640, 480);
      ozone->dimensions.footer_height = 80;
      ozone->footer_labels.more.show = true;
      ozone->footer_labels.more.x = 320;
      ozone->footer_labels.more.width = 80;
      ozone->more_count = 1;
      ozone->more_open = false;
      ozone->media.view.statusbars_hidden = true;
      ozone->flags2 |= OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
            | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS;
      menu_st->input_state.pointer.y_accel = 3.0f;
      CHECK(!ozone->media.controls.target.user,
            "fullscreen footer fixture unexpectedly owns media controls", 0, 0);
      ozone_pointer_up(ozone, 330, 450, 0, MENU_INPUT_GESTURE_TAP,
            NULL, &ozone->draw_entry.entry, MENU_ACTION_NOOP);
      CHECK(!(ozone->flags2 & (OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS
                  | OZONE_FLAG2_WANT_FULLSCREEN_THUMBNAILS)) && !ozone->more_open,
            "hidden More footer intercepts fullscreen artwork dismissal", 0, 0);
      CHECK(menu_st->selection_ptr == saved_selection
            && !menu_st->input_state.pointer.y_accel,
            "fullscreen footer tap changes selection or lends scroll momentum", 0, 0);
   }

   {
      size_t idx;
      unsigned bottom;
      bool clipped = false;
      menu_st->selection_ptr = 0;
      menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
      ozone->flags &= ~(OZONE_FLAG_CURSOR_IN_SIDEBAR | OZONE_FLAG_IS_PLAYLIST);
      ozone->flags |= OZONE_FLAG_NEED_COMPUTE;
      ozone->animations.scroll_y = 0;
      render();
      bottom = VIDEO_SCALE_H(harness_dims) - ozone->dimensions.footer_height;
      for (idx = 1; idx < entries()->size; idx++)
      {
         const ozone_node_t *node = (const ozone_node_t*)entries()->list[idx].userdata;
         float top = ozone->dimensions.header_height + ozone->dimensions.spacer_1px
               + ozone->dimensions.entry_padding_vertical + node->position_y
               + ozone->animations.scroll_y;
         if (top < bottom && top + OZONE_NODE_HEIGHT(node) > bottom)
         {
            clipped = true;
            break;
         }
      }
      CHECK(clipped, "footer hover fixture has no partially visible row", 0, 0);
      menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
      menu_st->input_state.pointer.flags = 0;
      menu_st->input_state.pointer.y_accel = 0;
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
            ozone->dimensions_sidebar_width + ozone->sidebar_offset
                  + ozone_get_entries_padding(ozone) + 5, bottom);
      ozone->flags |= OZONE_FLAG_CURSOR_MODE;
      render();
      CHECK(menu_st->selection_ptr == 0
            && ozone->pointer_entries_selection == OZONE_ENTRY_NONE,
            "a clipped row hover selects content beneath the footer", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(1, bottom + 1);
      render();
      CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "footer movement steals list focus for the sidebar", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(1,
            ozone->dimensions.header_height - 1);
      render();
      CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "header movement steals list focus for the sidebar", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(1,
            ozone->dimensions.header_height + 20);
      render();
      CHECK(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR,
            "entering the visible sidebar does not transfer focus", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
            VIDEO_SCALE_W(harness_dims) - 1, bottom + 1);
      render();
      CHECK((ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR)
            && !(ozone->flags2 & OZONE_FLAG2_POINTER_ON_CATEGORY),
            "footer movement changes sidebar focus or hovers a hidden category", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
            VIDEO_SCALE_W(harness_dims) - 1, ozone->dimensions.header_height - 1);
      render();
      CHECK(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR,
            "header movement changes sidebar focus", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
            VIDEO_SCALE_W(harness_dims) - 1, ozone->dimensions.header_height + 20);
      render();
      CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "entering the visible list does not transfer focus", 0, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(1,
            ozone->dimensions.header_height + 20);
      render();
      ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_RIGHT);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
            VIDEO_SCALE_W(harness_dims) - 1, bottom + 1);
      render();
      CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "footer movement restores stale sidebar focus after keyboard navigation", 0, 0);
      menu_st->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
      render();
      CHECK(!(ozone->flags & OZONE_FLAG_CURSOR_IN_SIDEBAR),
            "footer touch restores stale sidebar focus after keyboard navigation", 0, 0);
   }

#ifdef HAVE_AUDIOMIXER
   {
      static const enum menu_action actions[] = {
         MENU_ACTION_SCROLL_HOME, MENU_ACTION_SCROLL_UP,
         MENU_ACTION_SCROLL_END, MENU_ACTION_SCROLL_DOWN
      };
      unsigned saved_mode = menu_st->scroll.mode;
      size_t settings_tab, i;
      menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
      menu_st->input_state.pointer.flags = 0;
      menu_st->scroll.mode = MENU_SCROLL_PAGE;
      for (settings_tab = 0; settings_tab <= ozone->system_tab_end; settings_tab++)
         if (ozone->tabs[settings_tab] == OZONE_SYSTEM_TAB_SETTINGS)
            break;
      CHECK(settings_tab <= ozone->system_tab_end,
            "sidebar sound fixture has no Settings tab", 0, 0);
      for (i = 0; i < ARRAY_SIZE(actions); i++)
      {
         size_t target = i < 2 ? 0 : ozone->system_tab_end;
         ozone_sidebar_goto(ozone, 0);
         ozone_sidebar_goto(ozone, settings_tab);
         CHECK(target < entries()->size,
               "sidebar sound fixture lacks a matching list index", 0, 0);
         menu_st->selection_ptr = target;
         ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
         ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
         scroll_sound_count = 0;
         ozone_parse_menu_entry_action(ozone, false, false, actions[i]);
         CHECK(ozone->categories_selection_ptr == target
               && scroll_sound_count == 1 && scroll_sound_up == (i < 2),
               "sidebar jump sound depends on the covered list selection", 0, 0);
         menu_st->selection_ptr = target ? 0 : 1;
         scroll_sound_count = 0;
         ozone_parse_menu_entry_action(ozone, false, false, actions[i]);
         CHECK(ozone->categories_selection_ptr == target && !scroll_sound_count,
               "sidebar boundary repeats a scroll sound without moving", 0, 0);
      }
      menu_st->scroll.mode = saved_mode;
   }
#endif

   {
      unsigned saved_mode = menu_st->scroll.mode;
      menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
      menu_st->input_state.pointer.flags = 0;
      ozone_sidebar_goto(ozone, 0);
      ozone->flags |= OZONE_FLAG_CURSOR_IN_SIDEBAR;
      ozone->flags &= ~OZONE_FLAG_CURSOR_MODE;
      CHECK(!ozone->horizontal_list.size,
            "empty alphabet fixture unexpectedly contains playlists", 0, 0);
      ozone->sidebar_index_size = 0;
      memset(ozone->sidebar_index_list, 0, sizeof(ozone->sidebar_index_list));
      menu_st->scroll.mode = MENU_SCROLL_START_LETTER;
      ozone_parse_menu_entry_action(ozone, false, false, MENU_ACTION_SCROLL_DOWN);
      CHECK(ozone->categories_selection_ptr == ozone->system_tab_end,
            "empty alphabet navigation does not reach the last system tab", 0, 0);
      menu_st->scroll.mode = saved_mode;
   }

   {
      static const char *const written[] = {
         "harness.cfg", "retroarch-keychain.cfg", "retroarch-keychain.key"
      };
      char path[640];
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(written); i++)
      {
         fill_pathname_join_special(path, fixture_dir, written[i],
               sizeof(path));
         filestream_delete(path);
      }
      path_rmdir(fixture_dir);
   }

   if (failures)
   {
      fprintf(stderr, "FAILURES (%u)\n", failures);
      return 1;
   }
   printf("ozone_sublabel_scroll: all lanes passed\n");
   return 0;
}
