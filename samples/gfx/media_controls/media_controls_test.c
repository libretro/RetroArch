#define HAVE_HOME_PLACEMENT 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rthreads/rthreads.h>
#include "../../../gfx/gfx_media_controls.h"
#include "../../../gfx/gfx_surface.h"
#include "../../../gfx/gfx_anim_preview.h"
#include "../../../gfx/gfx_media_display.h"
#include "../../../menu/menu_media_controls.h"
#include "../../../menu/menu_media_browser.h"
#include "../../../gfx/video_defines.h"
#include "../../../configuration.h"
#include "../../../paths.h"
#include "../../../gfx/gfx_music_player.h"
#include "../../../playlist.h"
#include "../../../defaults.h"
#include "../../../tasks/task_subtitle.h"
#include "../../../frontend/clipboard.h"
#include "../../../gfx/gfx_thumbnail.h"
#include "../../../menu/menu_driver.h"

static struct menu_state test_menu;
static const char *test_menu_driver = "ozone";
const char *menu_driver_ident(void) { return test_menu_driver; }
struct menu_state *menu_state_get_ptr(void) { return &test_menu; }

static settings_t test_settings;
static gfx_display_t test_display;
gfx_display_t *disp_get_ptr(void) { return &test_display; }

settings_t *config_get_ptr(void) { return &test_settings; }

static unsigned failures;
static bool drawing;
static unsigned settings_opened, settings_hidden, settings_shown;
static bool settings_refused, settings_walk_pending;
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
/* The clipboard's side of the menu, which no test here reaches */
bool frontend_clipboard_set_image(const struct texture_image *image)
{ return image != NULL; }
const struct texture_image *gfx_spread_view(const struct gfx_spread_reader *reader)
{ (void)reader; return NULL; }
bool gfx_thumbnail_read_view(struct texture_image *image, struct rpdf *document,
      unsigned page, const char *path, const char *next_path, bool spread)
{
   (void)image; (void)document; (void)page;
   (void)path; (void)next_path; (void)spread;
   return false;
}
bool image_texture_load(struct texture_image *image, const char *path)
{ (void)image; (void)path; return false; }
void image_texture_free(struct texture_image *image) { (void)image; }
void menu_driver_release_viewer_image(void) { }
#endif
bool menu_dirwalk_pending(void) { return settings_walk_pending; }
int generic_action_ok_displaylist_push(const char *path, const char *new_path,
      const char *label, unsigned type, size_t idx, size_t entry_idx,
      unsigned action_type)
{
   (void)path; (void)new_path; (void)label; (void)type;
   (void)idx; (void)entry_idx; (void)action_type;
   settings_opened++;
   return settings_refused ? -1 : 0;
}

#define CHECK(c) do { if (!(c)) { printf("FAIL line %u: %s\n", (unsigned)__LINE__, #c); failures++; } } while (0)
static gfx_media_display_owner_t desktop_owner;
static video_display_server_t desktop_server;
static unsigned desktop_begin, desktop_end, desktop_checked;
static int desktop_data, desktop_other, desktop_token;
static bool desktop_valid = true, desktop_refused;
static void *desktop_acquire(void *data, unsigned num, unsigned den)
{
   CHECK(data && num && den);
   desktop_begin++;
   return desktop_refused ? NULL : &desktop_token;
}
static void desktop_release(void *data, void *lease)
{
   CHECK(data && lease == &desktop_token);
   desktop_end++;
}
static bool desktop_current(void *data, void *lease, unsigned num, unsigned den)
{
   CHECK(data && lease == &desktop_token);
   CHECK(num && den);
   desktop_checked++;
   return desktop_valid;
}
void video_display_server_media_refresh(unsigned num, unsigned den)
{
   gfx_media_display_owner_update(&desktop_owner, &desktop_server,
         &desktop_data, num, den, false);
}
static void display_owner_lifecycle(void)
{
   gfx_media_display_owner_t owner;
   unsigned i;
   memset(&owner, 0, sizeof(owner));
   memset(&desktop_server, 0, sizeof(desktop_server));
   desktop_server.begin_media_refresh = desktop_acquire;
   desktop_server.end_media_refresh = desktop_release;
   desktop_server.media_refresh_current = desktop_current;
   desktop_begin = desktop_end = desktop_checked = 0;
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, false);
   for (i = 0; i < 100; i++)
      gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, false);
   CHECK(desktop_begin == 1 && !desktop_end && !desktop_checked);
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, true);
   CHECK(desktop_begin == 1 && desktop_checked == 1 && !desktop_end);
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 30, 1, false);
   CHECK(desktop_begin == 1 && desktop_checked == 2 && !desktop_end);
   desktop_valid = false;
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, true);
   CHECK(desktop_begin == 2 && desktop_end == 1);
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_other, 24, 1, false);
   CHECK(desktop_begin == 3 && desktop_end == 2);
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_other, 25, 1, false);
   CHECK(desktop_begin == 4 && desktop_end == 3);
   gfx_media_display_owner_reset(&owner);
   gfx_media_display_owner_reset(&owner);
   CHECK(desktop_end == 4 && !owner.lease && !owner.server);
   desktop_refused = true;
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, false);
   for (i = 0; i < 100; i++)
      gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, false);
   CHECK(desktop_begin == 5 && desktop_end == 4);
   gfx_media_display_owner_update(&owner, &desktop_server, &desktop_data, 24, 1, true);
   CHECK(desktop_begin == 6 && desktop_end == 4);
   gfx_media_display_owner_reset(&owner);
   desktop_refused = false;
   desktop_valid = true;
}

typedef struct fake_player
{
   gfx_thumbnail_playback_state_t state;
   int64_t last_seek;
   unsigned seeks, pauses, advances;
   unsigned dvd_buttons, dvd_calls;
   int last_direction;
   bool available, pause_refused, seek_refused;
} fake_player_t;
static bool fake_state(void *p, int64_t now, gfx_thumbnail_playback_state_t *out)
{ CHECK(!drawing); (void)now; *out = ((fake_player_t*)p)->state; return ((fake_player_t*)p)->available; }
static bool fake_pause(void *p, bool paused, int64_t now)
{
   fake_player_t *f = (fake_player_t*)p;
   (void)now;
   f->pauses++;
   if (f->pause_refused) return false;
   f->state.paused = paused;
   return true;
}
static bool fake_seek(void *p, int64_t target, int64_t now)
{ fake_player_t *f = (fake_player_t*)p; (void)now; if (f->seek_refused) return false; f->last_seek = target; f->state.position_us = target; f->seeks++; return true; }
static bool fake_step(void *user, int direction)
{
   fake_player_t *f = (fake_player_t*)user;
   f->last_direction = direction;
   f->advances++;
   return true;
}
static bool fake_dvd(void *user, unsigned buttons)
{
   fake_player_t *f = (fake_player_t*)user;
   f->dvd_buttons = buttons;
   f->dvd_calls++;
   return true;
}

static bool static_thumbnail_navigation;
bool gfx_thumbnail_get_playback_state(gfx_thumbnail_t *t, retro_time_t n, gfx_thumbnail_playback_state_t *s)
{ (void)t; (void)n; (void)s; if (!static_thumbnail_navigation) abort(); return false; }
bool gfx_thumbnail_set_paused(gfx_thumbnail_t *t, bool p, retro_time_t n)
{ (void)t; (void)p; (void)n; abort(); return false; }
bool gfx_thumbnail_request_audio(gfx_thumbnail_t *t, int index)
{ (void)t; (void)index; return false; }
bool gfx_thumbnail_select_audio(gfx_thumbnail_t *t, int index, retro_time_t n)
{ (void)t; (void)index; (void)n; return false; }
bool gfx_thumbnail_seek(gfx_thumbnail_t *t, int64_t p, retro_time_t n)
{ (void)t; (void)p; (void)n; abort(); return false; }

#ifdef HAVE_MENU_DVD
#include "../../../gfx/gfx_dvd_player.h"
bool gfx_dvd_player_candidate(const char *path) { (void)path; return false; }
bool gfx_dvd_player_open(gfx_thumbnail_t *t, const char *path)
{ (void)t; (void)path; abort(); return false; }
#include <media/dvd_media.h>
static unsigned selected_chapter, choice_revision;
unsigned dvd_media_choice_revision(void) { return choice_revision; }
unsigned dvd_media_choices(enum dvd_media_choice kind, unsigned *selected)
{
   if (selected) *selected = 2;
   return kind == DVD_MEDIA_CHAPTER ? 12 : 3;
}
bool dvd_media_select(enum dvd_media_choice kind, unsigned index)
{
   if (kind == DVD_MEDIA_CHAPTER) selected_chapter = index + 1;
   return true;
}
bool dvd_media_choice_label(enum dvd_media_choice kind, unsigned index, char *out, size_t size)
{
   snprintf(out, size, "%u", index + 1);
   return true;
}
void gfx_dvd_player_target(gfx_thumbnail_t *t, struct gfx_media_target *target)
{ (void)t; (void)target; abort(); }
#endif

static int pdf_page;
void gfx_thumbnail_document_boundary(void *user, bool last) {}
void gfx_thumbnail_leave_spread(gfx_thumbnail_t *thumbnail) { (void)thumbnail; }
bool gfx_thumbnail_toggle_spread(void *user, const char *path)
{
   gfx_thumbnail_t *picture = (gfx_thumbnail_t*)user;
   if (!path || strcmp(path, "/pictures/a.png"))
      return false;
   picture->spread = !picture->spread;
   return true;
}
bool gfx_thumbnail_scroll_spread(void *user, float rows) { return false; }
void gfx_thumbnail_draw_media(const struct gfx_media_view *view, bool opaque,
      void *userdata, unsigned video_dims, gfx_thumbnail_t *thumbnail,
      float x, float y, unsigned dims, float alpha, gfx_thumbnail_shadow_t *shadow) {}
unsigned rpdf_pages(const struct rpdf *pdf) { (void)pdf; return 3; }
unsigned rpdf_chapters(const struct rpdf *pdf) { (void)pdf; return 0; }
bool gfx_thumbnail_document_chapter(void *user, bool next)
{ (void)user; pdf_page += next ? 2 : -2; return true; }
bool gfx_thumbnail_document_step(void *user, bool next)
{
   pdf_page += next ? 1 : -1;
   return true;
}

bool gfx_thumbnail_set_repeat(gfx_thumbnail_t *t, bool repeat)
{ (void)t; (void)repeat; return false; }
bool gfx_thumbnail_take_completed(gfx_thumbnail_t *t)
{ (void)t; return false; }
/* Thumbnail loads are tested in gfx_thumbnail_anim; only viewer_title
 * opens files here, and every other lane must not reach them. */
/* As menu_driver.c pops a page */
void menu_entries_pop_stack(size_t *ptr, size_t idx, bool animate)
{
   menu_rows_t *stack = MENU_LIST_GET(test_menu.entries.list, idx);
   (void)ptr;
   if (stack->size > 1)
      menu_rows_pop(stack, NULL);
   if (animate)
      test_menu.flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
}

static bool viewer_opening;
static unsigned viewer_requests;
/* The thumbnail that shows the selected file itself */
static const gfx_thumbnail_t *picture_file;
bool gfx_thumbnail_has_file(const gfx_thumbnail_t *t, const char *path)
{
   (void)path;
   if (picture_file) return t == picture_file;
   if (!viewer_opening) abort();
   return false;
}
void gfx_thumbnail_reset(gfx_thumbnail_t *t)
{ (void)t; if (!viewer_opening) abort(); }
void gfx_thumbnail_request_file(const char *path, gfx_thumbnail_t *t, unsigned n)
{ (void)path; (void)t; (void)n; if (!viewer_opening) abort(); viewer_requests++; }
bool gfx_thumbnail_set_content_image_path(gfx_thumbnail_path_data_t *p,
      const char *path)
{
   if (!viewer_opening) abort();
   strlcpy(p->content_path, path, sizeof(p->content_path));
   return true;
}
bool gfx_thumbnail_set_content_image(gfx_thumbnail_path_data_t *p,
      const char *dir, const char *name)
{
   if (!viewer_opening) abort();
   snprintf(p->content_path, sizeof(p->content_path), "%s/%s", dir, name);
   return true;
}
/* What menu_driver.c gives a file browser row: its rich label, else its
 * name. */
size_t menu_update_fullscreen_thumbnail_label(char *s, size_t len,
      bool is_quick_menu, const char *title)
{
   menu_rows_t *list = MENU_LIST_GET_SELECTION(test_menu.entries.list, 0);
   const char *name  = list->list[test_menu.selection_ptr].path;
   (void)title;
   if (!viewer_opening || is_quick_menu) abort();
   return *name ? strlcpy(s, name, len) : 0;
}
task_subtitle_catalog_t *task_subtitle_discover(const char *path)
{ (void)path; abort(); return NULL; }
int task_subtitle_catalog_status(const task_subtitle_catalog_t *catalog)
{ if (catalog) abort(); return -1; }
size_t task_subtitle_catalog_count(const task_subtitle_catalog_t *catalog)
{ if (catalog) abort(); return 0; }
const char *task_subtitle_catalog_path(const task_subtitle_catalog_t *catalog, size_t index)
{ (void)catalog; (void)index; abort(); return NULL; }
const task_subtitle_entry_t *task_subtitle_catalog_entry(const task_subtitle_catalog_t *catalog, size_t index)
{ (void)catalog; (void)index; abort(); return NULL; }
task_subtitle_request_t *task_subtitle_load_entry(const task_subtitle_entry_t *entry)
{ if (entry) abort(); return NULL; }
void task_subtitle_catalog_release(task_subtitle_catalog_t *catalog)
{ if (catalog) abort(); }
const char *msg_hash_to_str(enum msg_hash_enums msg)
{ (void)msg; return "test"; }

enum image_type_enum image_texture_get_type(const char *path)
{
   const char *ext = path ? strrchr(path, '.') : NULL;
   if (ext && !strcmp(ext, ".mp4")) return IMAGE_TYPE_MP4;
   if (ext && !strcmp(ext, ".webm")) return IMAGE_TYPE_WEBM;
   return IMAGE_TYPE_PNG;
}

#ifdef HAVE_AUDIOMIXER
struct defaults g_defaults;
bool path_is_valid(const char *path) { (void)path; abort(); return false; }
size_t fill_pathname_join(char *s, const char *dir, const char *name, size_t size)
{ return snprintf(s, size, "%s/%s", dir, name); }
struct gfx_music_player { const char *path; };
static gfx_music_player_t song = { "/album/track1.mp3" }, staged = { "/album/track2.wav" };
static unsigned preparations, discards, offers;
static gfx_music_player_t *linked;
void gfx_music_player_close(gfx_music_player_t *p)
{ CHECK(p == &staged); discards++; }
void gfx_music_player_link(gfx_music_player_t *p, gfx_music_player_t *next)
{ CHECK(p == &song); linked = next; }
void gfx_music_player_offer(gfx_music_player_t **p)
{ CHECK(*p == &staged); offers++; *p = NULL; }
bool gfx_music_player_near_end(gfx_music_player_t *p) { return true; }
gfx_music_player_t *gfx_music_player_prepare_next(const char *path)
{ CHECK(!strcmp(path, staged.path)); preparations++; return &staged; }
const char *gfx_music_player_path(const gfx_music_player_t *p) { return p->path; }
playlist_t *playlist_get_cached(void) { return NULL; }
char *playlist_get_conf_path(playlist_t *playlist) { (void)playlist; abort(); return NULL; }
void playlist_get_index(playlist_t *playlist, size_t index, const struct playlist_entry **entry)
{ (void)playlist; (void)index; (void)entry; abort(); }
const char *path_basename(const char *path)
{ const char *slash = strrchr(path, '/'); return slash ? slash + 1 : path; }
size_t fill_pathname_basedir(char *out, const char *path, size_t size)
{ (void)out; (void)path; (void)size; abort(); return 0; }
const char *path_get_archive_delim(const char *path) { (void)path; abort(); return NULL; }
const char *path_get_extension(const char *path)
{
   const char *dot = strrchr(path, '.');
   return dot ? dot + 1 : "";
}
enum rarch_content_type path_is_media_type(const char *path)
{
   const char *ext = path_get_extension(path);
   return !strcmp(ext, "flac") || !strcmp(ext, "wav") || !strcmp(ext, "mp3")
      || !strcmp(ext, "aac") ? RARCH_CONTENT_MUSIC : RARCH_CONTENT_NONE;
}
bool audio_driver_mixer_extension_supported(const char *ext)
{ return !strcmp(ext, "flac") || !strcmp(ext, "wav") || !strcmp(ext, "mp3"); }
bool gfx_thumbnail_request_music_file(const char *path, gfx_thumbnail_t *t)
{ (void)path; (void)t; if (!viewer_opening) abort(); viewer_requests++; return true; }
#endif

static unsigned navigations;
static void navigated(void *user, bool scroll)
{
   CHECK(user == &test_menu && scroll);
   navigations++;
}
static void folder_queue(void)
{
   static menu_list_t lists;
   static menu_ctx_driver_t driver;
   menu_rows_t *selection[1], *stack[1];
   menu_media_queue_t *queue;
   selection[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(selection[0] && stack[0]);
   lists.selection_buf = selection; lists.selection_buf_size = 1;
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   test_menu.entries.list = &lists;
   test_menu.driver_ctx = &driver;
   test_menu.userdata = &test_menu;
   driver.navigation_set = navigated;
   CHECK(menu_rows_append(stack[0], "/shows", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "episode10.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_rows_append(selection[0], "episode2.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_rows_append(selection[0], "cover.png", "", FILE_TYPE_IMAGE, 0, 0));
   CHECK(menu_rows_append(selection[0], "episode1.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_rows_append(selection[0], "episode3.webm", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_rows_append(selection[0], "directory4.mp4", "", FILE_TYPE_DIRECTORY, 0, 0));
   test_menu.selection_ptr = 1;
   queue = menu_media_queue_new(&test_menu);
   CHECK(queue);
   selection[0]->list[4].type = FILE_TYPE_DIRECTORY;
   CHECK(!menu_media_queue_step(queue, &test_menu, 1));
   CHECK(test_menu.selection_ptr == 1 && !navigations);
   selection[0]->list[4].type = FILE_TYPE_MOVIE;
   CHECK(menu_media_queue_step(queue, &test_menu, 1) && test_menu.selection_ptr == 4);
   CHECK(menu_rows_append(selection[0], "episode4.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_media_queue_step(queue, &test_menu, 1) && test_menu.selection_ptr == 0);
   CHECK(!menu_media_queue_step(queue, &test_menu, 1));
   CHECK(menu_media_queue_step(queue, &test_menu, -1) && test_menu.selection_ptr == 4);
   CHECK(menu_media_queue_step(queue, &test_menu, -1) && test_menu.selection_ptr == 1);
   CHECK(menu_media_queue_step(queue, &test_menu, -1) && test_menu.selection_ptr == 3);
   CHECK(!menu_media_queue_step(queue, &test_menu, -1));
   CHECK(navigations == 5);
   CHECK(!menu_media_queue_name(queue, 0) && !menu_media_queue_name(queue, 5));
   CHECK(!strcmp(menu_media_queue_name(queue, 4), "episode10.mp4"));
   CHECK(!menu_media_queue_select(queue, &test_menu, 0));
   CHECK(!menu_media_queue_select(queue, &test_menu, 5));
   CHECK(menu_media_queue_select(queue, &test_menu, 4));
   CHECK(test_menu.selection_ptr == 0 && navigations == 6);
   CHECK(!menu_media_queue_select(queue, &test_menu, 4));
   CHECK(menu_media_queue_select(queue, &test_menu, 1));
   CHECK(test_menu.selection_ptr == 3 && navigations == 7);
   test_menu.selection_ptr = 2;
   CHECK(!menu_media_queue_step(queue, &test_menu, 1));
   menu_media_queue_free(queue);
   CHECK(!menu_media_queue_new(&test_menu));
   menu_rows_free(selection[0]); menu_rows_free(stack[0]);
   test_menu.entries.list = NULL;
   test_menu.driver_ctx = NULL;
}

#ifdef HAVE_AUDIOMIXER
static void music_folder_queue(void)
{
   menu_list_t lists;
   menu_rows_t *selection[1], *stack[1];
   menu_media_queue_t *queue;
   memset(&lists, 0, sizeof(lists));
   selection[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(selection[0] && stack[0]);
   lists.selection_buf = selection; lists.selection_buf_size = 1;
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   test_menu.entries.list = &lists;
   test_settings.bools.multimedia_builtin_mediaplayer_enable = true;
   CHECK(menu_rows_append(stack[0], "/album", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "track10.flac", "", FILE_TYPE_MUSIC, 0, 0));
   CHECK(menu_rows_append(selection[0], "track2.wav", "", FILE_TYPE_MUSIC, 0, 0));
   CHECK(menu_rows_append(selection[0], "track1.mp3", "", FILE_TYPE_MUSIC, 0, 0));
   CHECK(menu_rows_append(selection[0], "track3.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_rows_append(selection[0], "track4.flac", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "track5.aac", "", FILE_TYPE_MUSIC, 0, 0));
   test_menu.selection_ptr = 1;
   queue = menu_media_queue_new(&test_menu);
   CHECK(queue && menu_media_queue_directions(queue) == 3);
   if (queue)
   {
      CHECK(menu_media_queue_step(queue, &test_menu, 1) && test_menu.selection_ptr == 3);
      CHECK(menu_media_queue_step(queue, &test_menu, 1) && test_menu.selection_ptr == 0);
      CHECK(menu_media_queue_directions(queue) == 1);
      CHECK(!menu_media_queue_step(queue, &test_menu, 1));
      CHECK(menu_media_queue_step(queue, &test_menu, -1) && test_menu.selection_ptr == 3);
      CHECK(menu_media_queue_step(queue, &test_menu, -1) && test_menu.selection_ptr == 1);
      CHECK(menu_media_queue_step(queue, &test_menu, -1) && test_menu.selection_ptr == 2);
      CHECK(menu_media_queue_directions(queue) == 2);
      CHECK(!menu_media_queue_step(queue, &test_menu, -1));
      test_settings.bools.media_player_continuous = true;
      menu_media_queue_prepare(queue, &song);
      menu_media_queue_prepare(queue, &song);
      CHECK(preparations == 1 && linked == &staged);
      test_settings.bools.media_player_continuous = false;
      menu_media_queue_prepare(queue, &song);
      CHECK(!linked && discards == 1 && !offers);
      test_settings.bools.media_player_continuous = true;
      menu_media_queue_prepare(queue, &song);
      CHECK(menu_media_queue_step(queue, &test_menu, 1));
      CHECK(offers == 1 && preparations == 2);
      menu_media_queue_prepare(queue, &staged);
      CHECK(preparations == 2); /* Next is a movie. */
      test_settings.bools.media_player_continuous = false;
      menu_media_queue_free(queue);
      CHECK(discards == 1);
   }
   test_settings.bools.multimedia_builtin_mediaplayer_enable = false;
   CHECK(!menu_media_queue_new(&test_menu));
   menu_rows_free(selection[0]); menu_rows_free(stack[0]);
   test_menu.entries.list = NULL;
}
#endif

/* The viewer's title follows the file shown.  Ozone's viewer opened with
 * OK refreshed its title only when the fullscreen view had been asked for
 * with START, so Up/Down to the next image kept the first one's name;
 * the title now belongs to menu_media_open_selected_file, which every
 * step through the viewer goes through, in Ozone and XMB alike. */
static void viewer_title(void)
{
   static menu_list_t lists;
   static gfx_thumbnail_path_data_t paths;
   gfx_thumbnail_t left, right;
   menu_rows_t *selection[1], *stack[1];
   char title[64];
   memset(&left, 0, sizeof(left));
   memset(&right, 0, sizeof(right));
   selection[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(selection[0] && stack[0]);
   lists.selection_buf = selection; lists.selection_buf_size = 1;
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   test_menu.entries.list = &lists;
   test_menu.thumbnail_path_data = &paths;
   CHECK(menu_rows_append(stack[0], "/pics", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "first.png", "", FILE_TYPE_IMAGEVIEWER, 0, 0));
   CHECK(menu_rows_append(selection[0], "second.jpg", "", FILE_TYPE_IMAGEVIEWER, 0, 0));
   CHECK(menu_rows_append(selection[0], "folder", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "third.gif", "", FILE_TYPE_IMAGEVIEWER, 0, 0));
   viewer_opening = true;
   /* OK opens the viewer on the first image */
   test_menu.selection_ptr = 0;
   strlcpy(title, "stale", sizeof(title));
   CHECK(menu_media_open_selected_file(&test_menu, &left, &right,
         title, sizeof(title)));
   CHECK(!strcmp(title, "first.png"));
   /* Down: the next image, and its name */
   test_menu.selection_ptr = 1;
   CHECK(menu_media_open_selected_file(&test_menu, &left, &right,
         title, sizeof(title)));
   CHECK(!strcmp(title, "second.jpg"));
   CHECK(!strcmp(paths.content_path, "/pics/second.jpg"));
   /* a row the viewer cannot show leaves the title of the one shown */
   test_menu.selection_ptr = 2;
   CHECK(!menu_media_open_selected_file(&test_menu, &left, &right,
         title, sizeof(title)));
   CHECK(!strcmp(title, "second.jpg"));
   /* Down again, past it */
   test_menu.selection_ptr = 3;
   CHECK(menu_media_open_selected_file(&test_menu, &left, &right,
         title, sizeof(title)));
   CHECK(!strcmp(title, "third.gif"));
   /* Up: back to the first */
   test_menu.selection_ptr = 0;
   CHECK(menu_media_open_selected_file(&test_menu, &left, &right,
         title, sizeof(title)));
   CHECK(!strcmp(title, "first.png"));
   /* truncated to the buffer, never past it */
   CHECK(menu_media_open_selected_file(&test_menu, &left, &right, title, 4));
   CHECK(!strcmp(title, "fir"));
   /* no title buffer: the file still opens */
   CHECK(menu_media_open_selected_file(&test_menu, &left, &right, NULL, 0));
   CHECK(viewer_requests == 6);
   viewer_opening = false;
   menu_rows_free(selection[0]); menu_rows_free(stack[0]);
   test_menu.entries.list = NULL;
   test_menu.thumbnail_path_data = NULL;
}

/* Loading is tested separately; this drawing oracle publishes cue views. */
task_subtitle_request_t *task_subtitle_load(const char *path)
{ (void)path; abort(); return NULL; }
int task_subtitle_status(const task_subtitle_request_t *request)
{ (void)request; abort(); return -1; }
rsubtitle_srt_t *task_subtitle_take(task_subtitle_request_t *request)
{ (void)request; abort(); return NULL; }
void task_subtitle_release(task_subtitle_request_t *request)
{ if (request) abort(); }

static uint32_t test_generation;
static unsigned counter_measures;
static const char *test_counter;

uint32_t font_driver_get_generation(void) { return test_generation; }

int font_driver_get_message_width(void *font, const char *text,
      size_t length, float scale)
{
   (void)font;
   if (text == test_counter) counter_measures++;
   return (int)(length * 8 * scale);
}

static unsigned quads, captions, seek_captions, audio_captions;
static bool dialog_open;

bool menu_input_dialog_get_display_kb(void) { return dialog_open; }

void gfx_display_draw_quad(gfx_display_t *display, void *data,
      unsigned dims, int x, int y, unsigned rect_dims,
      unsigned ref_dims, float *color, uintptr_t *texture)
{
   (void)display; (void)data; (void)ref_dims; (void)color; (void)texture;
   CHECK(x >= 0 && y >= 0);
   CHECK((unsigned)x + VIDEO_SCALE_W(rect_dims) <= VIDEO_SCALE_W(dims));
   CHECK((unsigned)y + VIDEO_SCALE_H(rect_dims) <= VIDEO_SCALE_H(dims));
   quads++;
}

void gfx_display_draw_text(const font_data_t *font, const char *text,
      float x, float y, unsigned dims, uint32_t color,
      enum text_alignment align, float scale, bool shadows,
      float offset, bool outside)
{
   (void)font; (void)color; (void)align; (void)shadows; (void)offset; (void)outside;
   if (!text || !*text || scale <= 0.0f)
      printf("draw text failure: text=%s scale=%f\n", text ? text : "(null)", scale);
   CHECK(text && *text && scale > 0.0f);
   if (!strcmp(text, "@"))
      CHECK(x == 100 && y > 45 && y < 70 && color == 0xff0000ffU);
   if (!strcmp(text, "Styled sign"))
      CHECK(x > 500 && y < 50 && color == 0x112233ffU);
   if (strcmp(text, "-12") == 0) seek_captions |= 1;
   if (strcmp(text, "+12") == 0) seek_captions |= 2;
   if (!strcmp(text, "A1")) audio_captions |= 1;
   if (strstr(text, "A1 eng")) audio_captions |= 2;
   CHECK(x >= 0.0f && x <= VIDEO_SCALE_W(dims));
   CHECK(y >= 0.0f && y <= VIDEO_SCALE_H(dims));
   captions++;
}

void gfx_display_draw_text_len(const font_data_t *font, const char *text,
      size_t len, float x, float y, unsigned dims, uint32_t color,
      enum text_alignment align, float scale, bool shadows,
      float offset, bool outside)
{
   CHECK(len == strlen(text));
   gfx_display_draw_text(font, text, x, y, dims, color, align, scale,
         shadows, offset, outside);
}

static void explicit_playback(void)
{
   gfx_media_controls_t c;
   gfx_media_target_t target;
   fake_player_t f;
   memset(&c, 0, sizeof(c));
   memset(&target, 0, sizeof(target));
   memset(&f, 0, sizeof(f));
   f.available = true;
   target.user = &f;
   target.identity = &f;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1));
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 2));
   c.focus = 3;
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PLAY, 3));
   CHECK(!f.state.paused && !f.pauses && !f.seeks);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PAUSE, 4));
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PAUSE, 5));
   CHECK(f.state.paused && f.pauses == 1 && !f.seeks);
   f.pause_refused = true;
   CHECK(!gfx_media_controls_action(&c, GFX_MEDIA_PLAY, 6));
   CHECK(f.state.paused && f.pauses == 2);
   f.pause_refused = false;
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PLAY, 7));
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PLAY, 8));
   CHECK(!f.state.paused && f.pauses == 3 && !f.seeks);
   CHECK(c.row_focus && c.focus == 3);
   f.available = false;
   CHECK(!gfx_media_controls_action(&c, GFX_MEDIA_PAUSE, 9));
   CHECK(f.pauses == 3 && !c.target.user);
}

static void failed_seek_transport(void)
{
   gfx_media_controls_t c;
   gfx_media_target_t target;
   fake_player_t f;
   memset(&c, 0, sizeof(c)); memset(&target, 0, sizeof(target));
   memset(&f, 0, sizeof(f));
   f.available = f.state.seekable = f.state.paused = true;
   f.state.position_us = 10000000;
   f.state.seek_failed = true;
   f.state.seek_target_us = 15000000;
   target.user = &f; target.identity = &f;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   gfx_media_controls_update(&c, &target, 640, 480, 1);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_SEEK_FORWARD, 2));
   CHECK(f.last_seek == 20000000);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_SEEK_BACK, 3));
   CHECK(f.last_seek == 10000000);
}

static void dvd_transport(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   fake_player_t f;
   gfx_media_target_t target;
   bool subtitles = test_settings.bools.media_player_subtitles;
   CHECK(m != NULL); if (!m) return;
   memset(&f, 0, sizeof(f)); memset(&target, 0, sizeof(target));
   f.available = true;
   f.state.duration_us = 130000000;
   target.user = target.navigation_user = &f;
   target.identity = &f;
   target.state = fake_state; target.pause = fake_pause;
   target.step = fake_step; target.directions = 3;
   target.dvd_command = fake_dvd;
   target.source_path = "cdrom://G:/drive.iso";
   test_settings.bools.media_player_subtitles = true;
   m->fullscreen = true;
   test_menu.scroll.steps = 7;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1000);
   CHECK(m->controls.target.user == &f && !m->controls.playback.seekable);
   dialog_open = true;
   CHECK(!menu_media_controls_action(m, MENU_ACTION_OK, 1000) && !f.dvd_calls);
   dialog_open = false;
   CHECK(menu_media_controls_action(m, MENU_ACTION_DOWN, 1001));
   CHECK(f.dvd_buttons == (1u << RETRO_DEVICE_ID_JOYPAD_DOWN));
   CHECK(menu_media_controls_action(m, MENU_ACTION_OK, 1002));
   CHECK(f.dvd_buttons == (1u << RETRO_DEVICE_ID_JOYPAD_B));
   CHECK(menu_media_controls_action(m, MENU_ACTION_START, 1003) && m->controls.row_focus);
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_ACTIVATE, 1004));
   CHECK(f.state.paused);
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_NEXT, 1004));
   CHECK(m->controls.focus == 3); /* DVD menu remains available without seeking. */
#ifdef HAVE_MENU_DVD
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_ACTIVATE, 1004));
   CHECK(m->picker == GFX_PICK_DVD);
   CHECK(menu_media_controls_action(m, MENU_ACTION_DOWN, 1004));
   CHECK(menu_media_controls_action(m, MENU_ACTION_OK, 1004));
   CHECK(m->picker == GFX_PICK_CHAPTER && m->pick_focus == 2);
   CHECK(menu_media_controls_action(m, MENU_ACTION_RIGHT, 1004));
   menu_media_controls_update(m, &target, 640, 480, NULL, 1004);
   CHECK(m->pick_first == 7 && m->pick_panel.w > 0);
   menu_media_controls_press(m, 320, 240, 1004);
   CHECK(menu_media_controls_release(m, 320, 240, 1004));
   CHECK(selected_chapter == 10 && !m->picker);
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_ACTIVATE, 1004));
   CHECK(menu_media_controls_action(m, MENU_ACTION_DOWN, 1004));
   CHECK(menu_media_controls_action(m, MENU_ACTION_OK, 1004));
   CHECK(m->picker == GFX_PICK_CHAPTER);
   choice_revision++;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1004);
   CHECK(!m->picker && selected_chapter == 10);
#endif
   CHECK(menu_media_controls_action(m, MENU_ACTION_START, 1005) && !m->controls.row_focus);
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_STOP, 1006));
   CHECK(f.dvd_buttons == (1u << RETRO_DEVICE_ID_JOYPAD_Y));
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_NEXT_FILE, 1007));
   CHECK(f.advances == 1 && f.last_direction == 1);
   m->controls.subtitle_requested = true;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1008);
   CHECK(f.dvd_buttons == (1u << RETRO_DEVICE_ID_JOYPAD_R3));
   CHECK(menu_media_controls_action(m, MENU_ACTION_INFO, 1009));
   CHECK(f.dvd_buttons == (1u << RETRO_DEVICE_ID_JOYPAD_L3));
   target.seek = fake_seek;
   f.state.seekable = true;
   f.state.paused = false;
   f.state.position_us = 10000000;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1010);
   CHECK(m->controls.playback.seekable);
   CHECK(gfx_media_controls_action(&m->controls, GFX_MEDIA_SEEK_FORWARD, 1011));
   CHECK(f.seeks == 1 && f.last_seek > 10000000);
   CHECK(!menu_media_controls_action(m, MENU_ACTION_CANCEL, 1010));
   CHECK(!m->controls.row_focus && !m->controls.held);
   test_settings.bools.media_player_subtitles = subtitles;
   test_menu.scroll.steps = 0;
   free(m);
}

static unsigned icon_attempts;
static bool queued_icons;
#ifdef HAVE_THREADS
bool video_driver_thread_wrapper_active(void) { return queued_icons; }
#endif

static void menu_transport(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   fake_player_t f;
   gfx_media_target_t target;
   menu_input_pointer_t pointer;
   font_data_t font;
   unsigned before, old_quads;
   int x, y;
   CHECK(m != NULL); if (!m) return;
   menu_media_icons_init(m);
   CHECK(icon_attempts == 0);
   memset(&f, 0, sizeof(f)); memset(&target, 0, sizeof(target));
   memset(&pointer, 0, sizeof(pointer)); memset(&font, 0, sizeof(font));
   font.size = 20.0f;
   f.available = f.state.seekable = true;
   f.state.duration_us = 100000000;
   f.state.position_us = 10000000;
   target.user = &f; target.identity = &f;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   pointer.type = MENU_POINTER_DISABLED;
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1000);
   CHECK(icon_attempts == MEDIA_ICON_BASE_COUNT);
   CHECK(menu_media_controls_action(m, MENU_ACTION_OK, 1001));
   CHECK(f.state.paused);
   CHECK(menu_media_controls_action(m, MENU_ACTION_DOWN, 1002));
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1003);
   CHECK(m->controls.row_focus);
   before = f.seeks;
   CHECK(menu_media_controls_action(m, MENU_ACTION_RIGHT, 1004));
   CHECK(f.seeks == before && m->controls.focus == 1);
   CHECK(menu_media_controls_action(m, MENU_ACTION_OK, 1005));
   CHECK(f.last_seek == 5000000);
   CHECK(menu_media_controls_action(m, MENU_ACTION_UP, 1006));
   CHECK(!m->controls.row_focus);
   CHECK(menu_media_controls_action(m, MENU_ACTION_INFO, 1007)); /* no browser fall-through */
   dialog_open = true;
   before = f.pauses;
   CHECK(!menu_media_controls_action(m, MENU_ACTION_OK, 1008));
   CHECK(f.pauses == before);
   dialog_open = false;
   pointer.type = MENU_POINTER_MOUSE;
   pointer.pos = VIDEO_POS_PACK(0, 0);
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1009);
   x = m->controls.layout.timeline.x + m->controls.layout.timeline.w / 2;
   y = m->controls.layout.timeline.y + 1;
   pointer.pos = VIDEO_POS_PACK(x, y);
   pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   before = f.seeks;
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1010);
   CHECK(m->controls.dragging && f.seeks == before);
   CHECK(menu_media_controls_release(m, (unsigned)x, (unsigned)y, 1011));
   CHECK(f.seeks == before + 1 && f.last_seek == 50000000);
   pointer.flags = 0;
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1012);
   quads = captions = 0;
   drawing = true;
   menu_media_controls_frame(m, false);
   menu_media_controls_draw(m, &test_display, NULL, VIDEO_SCALE_PACK(640,480), &font);
   drawing = false;
   /* Seven text buttons, playback time and the timeline hover time. */
   CHECK(menu_media_view(m)->mouse_tip && quads >= 9 && captions == 9);
   old_quads = quads;
   menu_media_controls_cancel(m);
   CHECK(!menu_media_controls_release(m, (unsigned)x, (unsigned)y, 1013));
   drawing = true;
   menu_media_controls_frame(m, false);
   menu_media_controls_draw(m, &test_display, NULL, VIDEO_SCALE_PACK(640,480), &font);
   drawing = false;
   CHECK(quads == old_quads);
   pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1014);
   before = f.seeks;
   CHECK(menu_media_controls_release(m, (unsigned)x, (unsigned)y, 1015));
   CHECK(f.seeks == before); /* reset/entry held release is consumed */
   CHECK(!menu_media_controls_action(m, MENU_ACTION_CANCEL, 1016));
   CHECK(icon_attempts == MEDIA_ICON_BASE_COUNT);
   test_settings.uints.media_control_appearance[MEDIA_SLOT_PLAY] = 0x4000;
   test_settings.uints.media_control_appearance[MEDIA_SLOT_BACK] = 0x8000;
   test_settings.uints.media_control_appearance[MEDIA_SLOT_FORWARD] = 0xc000;
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1017);
   CHECK(icon_attempts == MEDIA_ICON_COUNT);
   test_settings.uints.media_control_appearance[MEDIA_SLOT_PLAY] = 0;
   test_settings.uints.media_control_appearance[MEDIA_SLOT_BACK] = 0;
   test_settings.uints.media_control_appearance[MEDIA_SLOT_FORWARD] = 0;
   menu_media_icons_free(m);
#ifdef HAVE_THREADS
   queued_icons = true;
   icon_attempts = 0;
   menu_media_icons_init(m);
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1018);
   CHECK(icon_attempts == MEDIA_ICON_BASE_COUNT);
   CHECK(retro_atomic_load_acquire_int(&m->uploading_icon_styles) == 1);
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1019);
   CHECK(retro_atomic_load_acquire_int(&m->uploading_icon_styles) == 1);
   for (before = 0; before < MEDIA_ICON_BASE_COUNT; before++)
      m->icons[before]->inflight = 0;
   menu_media_controls_update(m, &target, 640, 480, &pointer, 1020);
   CHECK(!retro_atomic_load_acquire_int(&m->uploading_icon_styles));
   CHECK(icon_attempts == MEDIA_ICON_BASE_COUNT);
   menu_media_icons_free(m);
   queued_icons = false;
#endif
   free(m);
}

/* Exercise the text fallback when no GPU surfaces are available. */
enum texture_filter_type gfx_display_texture_filter(void)
{
   return TEXTURE_FILTER_LINEAR;
}

gfx_surface_t *gfx_surface_still(gfx_surface_t **slot,
      enum texture_filter_type filter)
{
   CHECK(slot && !*slot && filter == TEXTURE_FILTER_LINEAR);
   if (queued_icons)
      return *slot = (gfx_surface_t*)calloc(1, sizeof(**slot));
   return NULL;
}

bool gfx_surface_submit_image_now_borrowed(gfx_surface_t *surface,
      struct texture_image *image)
{
   CHECK(!surface && image && image->pixels && image->width && image->height);
   if (image && image->pixels)
   {
      unsigned i, partial = 0, solid = 0;
      CHECK(image->width == (icon_attempts < MEDIA_ICON_BASE_COUNT ? 192 : 96) && image->height == image->width);
      for (i = 0; i < image->width * image->height; i++)
      {
         unsigned alpha = image->pixels[i] >> 24;
         CHECK((image->pixels[i] & 0xffffffu) == 0xffffffu);
         if (alpha == 255)
            solid++;
         else if (alpha)
            partial++;
      }
      CHECK(partial && solid && solid < image->width * image->height * (icon_attempts < MEDIA_ICON_BASE_COUNT ? 2 : 3) / 4);
   }
   icon_attempts++;
   return false;
}

bool gfx_surface_take_image(gfx_surface_t *surface, struct texture_image *image)
{
   CHECK(queued_icons && surface && image->pixels && !surface->inflight);
   surface->inflight = 1;
   surface->img = *image;
   image->pixels = NULL;
   icon_attempts++;
   return true;
}

void gfx_surface_free(gfx_surface_t *surface)
{
   if (surface)
   {
      CHECK(queued_icons && !surface->inflight);
      free(surface->img.pixels);
      free(surface);
   }
}

static void pointer_focus_handoff(void)
{
   fake_player_t f;
   gfx_media_controls_t c;
   gfx_media_target_t target;
   int x, y;
   memset(&f, 0, sizeof(f)); memset(&target, 0, sizeof(target));
   gfx_media_controls_reset(&c);
   f.available = f.state.seekable = true;
   f.state.duration_us = 100000000;
   f.state.position_us = 10000000;
   target.user = &f;
   target.identity = &f;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1000));
   CHECK(c.visible && c.layout.timeline.w > 0);
   gfx_media_controls_configure(&c, 5, 3);
   gfx_media_controls_pointer(&c, 1, 1, false, true, 4000011);
   CHECK(c.visible);
   /* A parked mouse yields to the controller until the user moves
    * over the toolbar or presses a button at the same coordinates. */
   x = c.layout.buttons[2].x + 1;
   y = c.layout.buttons[2].y + 1;
   gfx_media_controls_pointer(&c, x, y, false, true, 4000011);
   CHECK(c.hover == 2);
   c.mouse_tip = true;
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 4000011));
   gfx_media_controls_pointer(&c, x, y, false, true, 4000011);
   CHECK(c.row_focus && c.hover == -1 && !c.mouse_tip);
   gfx_media_controls_pointer(&c, x + 1, y, false, true, 4000011);
   CHECK(!c.row_focus && c.hover == 2);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 4000011));
   gfx_media_controls_pointer(&c, x + 1, y, true, true, 4000011);
   CHECK(c.row_focus && c.press_target == 2);
   gfx_media_controls_release(&c, 1, 1, 4000011);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000011);
   CHECK(!c.row_focus && c.hover == 2);
   gfx_media_controls_pointer(&c, 1, 1, false, true, 4000011);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 8000012));
   CHECK(!c.visible);
   /* Split the first gap without allowing a drag across the boundary
    * to activate either control. */
   x = c.layout.buttons[0].x + c.layout.buttons[0].w;
   CHECK(c.layout.buttons[1].x - x >= 2);
   gfx_media_controls_pointer(&c, x, y, true, true, 8000013);
   CHECK(c.hover == 0 && c.press_target == 0);
   gfx_media_controls_release(&c, c.layout.buttons[1].x - 1, y, 8000014);
   CHECK(!f.pauses && !f.seeks);
   gfx_media_controls_pointer(&c, x, y, true, true, 8000015);
   gfx_media_controls_release(&c, x, y, 8000016);
   CHECK(f.pauses == 1);
   gfx_media_controls_pointer(&c, c.layout.buttons[1].x - 1, y, false, true, 8000017);
   CHECK(c.hover == 1);
   gfx_media_controls_pointer(&c, c.layout.buttons[0].x - 1, y, false, true, 8000018);
   CHECK(c.hover == (int)c.layout.button_count);
   /* The lower half of the vertical gap belongs to Play. A scrub
    * starting above it stays captured even when crossing the row. */
   x = c.layout.buttons[0].x + 1;
   y = (c.layout.timeline.y + c.layout.timeline.h + c.layout.buttons[0].y) / 2;
   gfx_media_controls_pointer(&c, x, y, true, true, 8000019);
   CHECK(c.press_target == 0 && !c.dragging);
   gfx_media_controls_release(&c, x, y, 8000020);
   CHECK(f.pauses == 2 && !f.seeks);
   gfx_media_controls_pointer(&c, x, y - 1, true, true, 8000021);
   CHECK(c.dragging && c.press_target == -1);
   gfx_media_controls_pointer(&c, x, y + 1, true, true, 8000022);
   gfx_media_controls_release(&c, x, y + 1, 8000023);
   CHECK(f.seeks == 1 && f.pauses == 2);
   gfx_media_controls_pointer(&c, x - 2, y, true, true, 8000024);
   CHECK(c.dragging && c.press_target == -1);
   gfx_media_controls_release(&c, x - 2, y, 8000025);
   CHECK(f.seeks == 2 && f.pauses == 2);
   /* Use the inner half of empty bottom padding, never the caption row. */
   y = (c.layout.buttons[0].y + c.layout.buttons[0].h +
         c.layout.panel.y + c.layout.panel.h) / 2;
   gfx_media_controls_pointer(&c, x, y - 1, true, true, 8000026);
   CHECK(c.press_target == 0);
   gfx_media_controls_release(&c, x, y - 1, 8000027);
   CHECK(f.pauses == 3 && f.seeks == 2);
   gfx_media_controls_pointer(&c, x, y, false, true, 8000028);
   CHECK(c.hover == (int)c.layout.button_count);
   target.subtitle_tracks = true;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 8000029));
   x = c.layout.buttons[0].x + 1;
   y = c.layout.buttons[0].y + c.layout.buttons[0].h;
   gfx_media_controls_pointer(&c, x, y, false, true, 8000030);
   CHECK(c.hover == (int)c.layout.button_count);
   target.compact_captions = true;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 8000031));
   y = c.layout.buttons[0].y + c.layout.buttons[0].h;
   gfx_media_controls_pointer(&c, x, y, false, true, 8000032);
   CHECK(c.hover == 0);
}

static void transport(void)
{
   fake_player_t f;
   gfx_media_controls_t c;
   gfx_media_target_t target;
   unsigned before;
   int x, y;
   memset(&f, 0, sizeof(f)); memset(&target, 0, sizeof(target));
   gfx_media_controls_reset(&c);
   f.available = f.state.seekable = true;
   f.state.duration_us = 100000000;
   f.state.position_us = 10000000;
   target.user = &f;
   target.identity = &f;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1000));
   CHECK(c.visible && c.layout.timeline.w > 0);
   gfx_media_controls_pointer(&c, c.layout.timeline.x + 2,
         c.layout.timeline.y + 1, true, true, 1000);
   gfx_media_controls_release(&c, c.layout.timeline.x + 2,
         c.layout.timeline.y + 1, 1000);
   CHECK(f.seeks == 0); /* held opener cannot seek */
   CHECK(!c.held && c.press_target == -1);
   gfx_media_controls_pointer(&c, 0, 0, false, true, 1000);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_ACTIVATE, 1001));
   CHECK(f.state.paused && f.pauses == 1);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_NEXT, 1002));
   CHECK(f.last_seek == 15000000);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_NEXT, 1003));
   CHECK(f.last_seek == 20000000); /* refresh state between repeats */
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 1004));
   gfx_media_controls_pointer(&c, 0, 0, false, false, 1004);
   CHECK(c.row_focus); /* gamepad focus survives a disabled mouse */
   gfx_media_controls_pointer(&c, 2, 2, false, true, 1004);
   gfx_media_controls_pointer(&c, 2, 2, true, true, 1004);
   gfx_media_controls_pointer(&c, 2, 2, false, true, 1004);
   CHECK(c.row_focus && !c.held); /* lost pointer release */
   gfx_media_controls_pointer(&c, 2, 2, false, true, 1004);
   gfx_media_controls_pointer(&c, 2, 2, true, true, 1004);
   CHECK(gfx_media_controls_update(&c, &target, 480, 640, 1004));
   CHECK(c.row_focus && !c.held && c.visible);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1004));
   before = f.seeks;
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_NEXT, 1005));
   CHECK(c.focus == 1 && f.seeks == before);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_ACTIVATE, 1006));
   CHECK(f.last_seek == 15000000);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_STOP, 1007));
   CHECK(f.state.paused && f.last_seek == 0);
   gfx_media_controls_action(&c, GFX_MEDIA_UNFOCUS, 1008);
   gfx_media_controls_action(&c, GFX_MEDIA_ACTIVATE, 1009);
   CHECK(!f.state.paused);
   /* A stationary pointer must not pin the old toolbar after rotation. */
   gfx_media_controls_pointer(&c, c.layout.buttons[0].x + 1,
         c.layout.buttons[0].y + 1, false, true, 1010);
   CHECK(gfx_media_controls_update(&c, &target, 480, 640, 1011));
   CHECK(c.hover == -1 && c.visible);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1012));
   CHECK(c.hover == 0 && c.visible);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000010));
   CHECK(c.hover == 0 && c.visible);
   CHECK(gfx_media_controls_update(&c, &target, 480, 640, 4000010));
   CHECK(c.hover == -1 && !c.visible && !c.release_inhibit);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000010));
   CHECK(!c.visible && c.hover == -1);
   gfx_media_controls_pointer(&c, 1, 1, false, true, 4000011);
   CHECK(c.visible);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000012));
   x = c.layout.timeline.x + c.layout.timeline.w / 2;
   y = c.layout.timeline.y + 1;
   before = f.seeks;
   gfx_media_controls_pointer(&c, x, y, true, true, 4000013);
   CHECK(c.dragging && f.seeks == before);
   /* Duration estimates can change without another pointer sample. */
   CHECK(c.drag_us == 50000000);
   f.state.duration_us = 120000000;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000013));
   CHECK(c.dragging && c.drag_us == 60000000 && f.seeks == before);
   f.state.duration_us = 100000000;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000014));
   CHECK(c.dragging && c.drag_us == 50000000 && f.seeks == before);
   gfx_media_controls_pointer(&c, x + 30, y, true, true, 4000014);
   CHECK(f.seeks == before); /* drag is local until release */
   gfx_media_controls_release(&c, x, y, 4000015);
   CHECK(f.seeks == before + 1 && f.last_seek == 50000000);
   gfx_media_controls_pointer(&c, x, y, true, true, 4000016);
   gfx_media_controls_cancel(&c);
   before = f.seeks;
   gfx_media_controls_release(&c, x, y, 4000017);
   CHECK(f.seeks == before && !c.dragging);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000018);
   gfx_media_controls_pointer(&c, x, y, true, true, 4000019);
   gfx_media_controls_release(&c, -1000, y, 4000020);
   CHECK(f.last_seek == 0); /* captured drag clamps outside the bar */
   /* A newer transport command supersedes an unfinished drag. */
   before = f.seeks;
   gfx_media_controls_pointer(&c, x, y, true, true, 4000020);
   CHECK(c.dragging);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_SEEK_FORWARD, 4000020));
   CHECK(!c.dragging && c.release_inhibit);
   gfx_media_controls_release(&c, x, y, 4000020);
   CHECK(f.seeks == before + 1 && f.last_seek == 5000000);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000020);
   gfx_media_controls_pointer(&c, x, y, true, true, 4000020);
   CHECK(c.dragging);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_STOP, 4000020));
   gfx_media_controls_release(&c, x, y, 4000020);
   CHECK(f.seeks == before + 2 && f.last_seek == 0 && f.state.paused);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000020);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PLAY, 4000020));
   before = f.pauses;
   gfx_media_controls_pointer(&c, 1, 1, true, true, 4000021);
   gfx_media_controls_release(&c, c.layout.buttons[0].x + 1,
         c.layout.buttons[0].y + 1, 4000022);
   CHECK(f.pauses == before); /* a picture drag is not a button click */
   before = f.seeks;
   gfx_media_controls_pointer(&c, 1, 1, true, true, 4000022);
   gfx_media_controls_release(&c, x, y, 4000022);
   CHECK(f.seeks == before); /* picture drag cannot acquire the timeline */
   /* A temporary loss of the timeline must not revive an old drag. */
   gfx_media_controls_pointer(&c, x, y, true, true, 4000022);
   CHECK(c.dragging);
   f.state.seekable = false;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000022));
   CHECK(!c.dragging && c.release_inhibit);
   f.state.seekable = true;
   gfx_media_controls_release(&c, x, y, 4000022);
   CHECK(f.seeks == before);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000022));
   gfx_media_controls_pointer(&c, x, y, false, true, 4000022);
   gfx_media_controls_pointer(&c, x, y, true, true, 4000022);
   CHECK(c.dragging);
   f.state.duration_us = 0;
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 4000022));
   CHECK(!c.dragging && c.row_focus);
   f.state.duration_us = 100000000;
   gfx_media_controls_release(&c, x, y, 4000022);
   CHECK(f.seeks == before);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000022);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_UNFOCUS, 4000022));
   /* A held gesture belongs to the layout where it started. */
   gfx_media_controls_pointer(&c, x, y, true, true, 4000022);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000022));
   CHECK(c.dragging);
   CHECK(gfx_media_controls_update(&c, &target, 480, 640, 4000022));
   gfx_media_controls_pointer(&c, x, y, true, true, 4000022);
   gfx_media_controls_release(&c, x, y, 4000022);
   CHECK(!c.dragging && f.seeks == before);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000022);
   CHECK(!c.release_inhibit); /* One up sample must rearm input. */
   before = f.pauses;
   gfx_media_controls_pointer(&c, c.layout.buttons[0].x + 1,
         c.layout.buttons[0].y + 1, true, true, 4000022);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 4000022));
   x = c.layout.buttons[0].x + 1;
   y = c.layout.buttons[0].y + 1;
   gfx_media_controls_release(&c, x, y, 4000022);
   CHECK(f.pauses == before);
   gfx_media_controls_pointer(&c, x, y, false, true, 4000022);
   gfx_media_controls_pointer(&c, x, y, true, true, 4000022);
   gfx_media_controls_release(&c, x, y, 4000022);
   CHECK(f.pauses == before + 1);
   f.available = false;
   CHECK(!gfx_media_controls_update(&c, &target, 640, 480, 4000023));
   CHECK(!c.target.user && !c.dragging);
   f.available = true;
   target.identity = &c;
   CHECK(gfx_media_controls_update(&c, &target, 320, 240, 4000024));
   CHECK(c.focus == 0 && c.visible); /* framebuffer-sized backend */
   CHECK(!gfx_media_controls_update(&c, &target, 1, 1, 4000025));
   CHECK(!c.target.user);
}

#ifdef HAVE_THREADS
typedef struct mailbox_test
{
   gfx_media_mailbox_t mailbox;
   retro_atomic_int_t done, bad, seen;
} mailbox_test_t;
static void mailbox_reader(void *user)
{
   mailbox_test_t *t = (mailbox_test_t*)user;
   gfx_media_view_t v;
   int64_t previous = 0;
   do
   {
      if (gfx_media_controls_consume(&t->mailbox, &v))
      {
         if (v.playback.position_us <= previous
               || v.playback.duration_us != v.playback.position_us + 12345
               || v.drag_us != v.playback.position_us + 17
               || v.layout.panel.x != (int)v.playback.position_us)
            retro_atomic_store_release_int(&t->bad, 1);
         previous = v.playback.position_us;
         retro_atomic_fetch_add_int(&t->seen, 1);
      }
   } while (!retro_atomic_load_acquire_int(&t->done));
}
static void mailbox_races(void)
{
   mailbox_test_t *t = (mailbox_test_t*)calloc(1, sizeof(*t));
   gfx_media_controls_t c;
   sthread_t *thread;
   unsigned i;
   CHECK(t != NULL); if (!t) return;
   gfx_media_controls_reset(&c);
   c.target.user = &c;
   thread = sthread_create(mailbox_reader, t);
   CHECK(thread != NULL); if (!thread) { free(t); return; }
   for (i = 1; i <= 50000; i++)
   {
      c.playback.position_us = i;
      c.playback.duration_us = i + 12345;
      c.drag_us = i + 17;
      c.layout.panel.x = (int)i;
      gfx_media_controls_publish(&c, &t->mailbox);
   }
   retro_atomic_store_release_int(&t->done, 1);
   sthread_join(thread);
   CHECK(!retro_atomic_load_acquire_int(&t->bad));
   CHECK(retro_atomic_load_acquire_int(&t->seen) > 0);
   {
      gfx_media_view_t view;
      const gfx_media_view_t *held;
      c.playback.position_us = 50001;
      gfx_media_controls_publish(&c, &t->mailbox);
      CHECK(gfx_media_controls_consume(&t->mailbox, &view));
      held = &t->mailbox.views[gfx_media_read_slot(&t->mailbox.slots)];
      CHECK(!gfx_media_controls_consume(&t->mailbox, &view));
      for (i = 50002; i <= 50100; i++)
      {
         c.playback.position_us = i;
         gfx_media_controls_publish(&c, &t->mailbox);
         CHECK(held->playback.position_us == 50001);
      }
      CHECK(gfx_media_controls_consume(&t->mailbox, &view));
      CHECK(view.playback.position_us == 50100);
      CHECK(!gfx_media_controls_consume(&t->mailbox, &view));
      CHECK(view.playback.position_us == 50100);
   }
   free(t);
}
#endif

static void menu_preferences(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   gfx_media_target_t target;
   fake_player_t f;
   font_data_t font;
   CHECK(m != NULL); if (!m) return;
   memset(&target, 0, sizeof(target));
   memset(&f, 0, sizeof(f));
   memset(&font, 0, sizeof(font));
   font.size = 20.0f;
   f.available = f.state.seekable = true;
   target.user = &f; target.identity = &f;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   test_settings.uints.media_player_seek_seconds = 12;
   test_settings.uints.media_player_controls_timeout = 0;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1);
   CHECK(menu_media_controls_action(m, MENU_ACTION_RIGHT, 2));
   CHECK(f.last_seek == 12000000);
   drawing = true;
   menu_media_controls_frame(m, false);
   menu_media_controls_draw(m, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
   drawing = false;
   CHECK(seek_captions == 3);
   test_settings.uints.media_player_seek_seconds = 2;
   menu_media_controls_update(m, &target, 640, 480, NULL, 3);
   CHECK(menu_media_controls_action(m, MENU_ACTION_LEFT, 4));
   CHECK(f.last_seek == 10000000);
   CHECK(m->controls.hide_seconds == 0);
   CHECK(m->controls.layout.unit == 20);
   test_settings.uints.media_player_controls_scale = 150;
   menu_media_controls_update(m, &target, 640, 480, NULL, 5);
   CHECK(m->controls.layout.unit == 30);
   CHECK(m->controls.layout.buttons[0].h == 30);
   CHECK(m->controls.layout.timeline.h == 15);
   m->controls.held = m->controls.dragging = true;
   m->controls.scale_percent = 155;
   CHECK(gfx_media_controls_update(&m->controls, &target, 640, 480, 6));
   CHECK(m->controls.layout.unit == 31);
   CHECK(!m->controls.held && !m->controls.dragging && m->controls.release_inhibit);
   m->controls.scale_percent = 200;
   CHECK(gfx_media_controls_update(&m->controls, &target, 320, 960, 7));
   CHECK(m->controls.layout.buttons[m->controls.layout.button_count - 1].x +
         m->controls.layout.buttons[m->controls.layout.button_count - 1].w <= 320);
   CHECK(gfx_media_controls_update(&m->controls, &target, 640, 96, 8));
   CHECK(m->controls.layout.panel.y >= 0);
   test_settings.uints.media_player_controls_scale = 100;
   test_settings.uints.media_player_seek_seconds = 5;
   test_settings.uints.media_player_controls_timeout = 3;
   free(m);
}

static void playback_shortcuts(void)
{
   gfx_media_controls_t c;
   gfx_media_target_t target;
   fake_player_t f;
   gfx_media_rect_t r;
   memset(&c, 0, sizeof(c));
   memset(&target, 0, sizeof(target));
   memset(&f, 0, sizeof(f));
   f.available = f.state.seekable = true;
   f.state.position_us = 20000000;
   target.user = &f;
   target.identity = &f;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   target.placement[MEDIA_SLOT_FORWARD] = MEDIA_SLOT_HIDDEN;
   target.placement[MEDIA_SLOT_SHORTCUT_3] = (20u << 24) | (20u << 18) | 511u;
   target.shortcut[2] = MEDIA_SLOT_FORWARD | (30u << 4);
   gfx_media_controls_configure(&c, 5, 1);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1));
   CHECK(c.layout.button_count == 4 && GFX_MEDIA_COUNT(c.layout) == 7);
   r = c.layout.buttons[6];
   CHECK(r.w && r.h && !c.layout.buttons[4].w && !c.layout.buttons[5].w);
   gfx_media_controls_pointer(&c, r.x+1, r.y+1, false, true, 2);
   gfx_media_controls_pointer(&c, r.x+1, r.y+1, true, true, 3);
   CHECK(c.press_target == 6);
   gfx_media_controls_release(&c, r.x+1, r.y+1, 4);
   CHECK(f.last_seek == 50000000 && c.seek_seconds == 5);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 5));
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PREVIOUS, 6));
   CHECK(c.focus == 6);
   target.subtitle_tracks = true;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 7));
   CHECK(c.focus == 7 && GFX_MEDIA_BINDING(c.layout, c.focus) == MEDIA_SLOT_FORWARD);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_ACTIVATE, 8));
   CHECK(f.last_seek == 80000000);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_SEEK_FORWARD, 9));
   CHECK(f.last_seek == 85000000);
   target.shortcut[2] = MEDIA_SLOT_SETTINGS;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 10));
   CHECK(GFX_MEDIA_COUNT(c.layout) == 5);
   target.shortcut[2] = MEDIA_SLOT_CC;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 11));
   CHECK(GFX_MEDIA_BINDING(c.layout, 7u) == 4);
   c.row_focus = true;
   c.focus = 7;
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_ACTIVATE, 12));
   CHECK(c.subtitle_requested);
   target.subtitle_tracks = false;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 13));
   CHECK(GFX_MEDIA_COUNT(c.layout) == 4);
}

static void playback_preferences(void)
{
   gfx_media_controls_t c;
   gfx_media_target_t target;
   fake_player_t f;
   memset(&c, 0, sizeof(c));
   memset(&target, 0, sizeof(target));
   memset(&f, 0, sizeof(f));
   f.available = f.state.seekable = true;
   f.state.position_us = 20000000;
   target.user = &f;
   target.identity = &f;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   gfx_media_controls_configure(&c, 12, 1);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1));
   CHECK(c.seek_seconds == 12 && c.hide_seconds == 1);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_SEEK_FORWARD, 2));
   CHECK(f.last_seek == 32000000);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_SEEK_BACK, 3));
   CHECK(f.last_seek == 20000000);
   /* The editor keeps its geometry while the simulated clock advances. */
   gfx_media_controls_visibility(&c, 1000003);
   CHECK(c.visible);
   c.hover = 0;
   gfx_media_controls_visibility(&c, 1000004);
   CHECK(c.visible);
   c.hover = -1;
   gfx_media_controls_visibility(&c, 1000004);
   CHECK(!c.visible);
   c.row_focus = true;
   gfx_media_controls_visibility(&c, 1000004);
   CHECK(c.visible);
   c.row_focus = false;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1000004));
   CHECK(!c.visible);
   gfx_media_controls_configure(&c, 12, 0);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1000005));
   CHECK(c.visible);
   target.identity = &target;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1000006));
   CHECK(c.seek_seconds == 12 && c.hide_seconds == 0);
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 100000000));
   CHECK(c.visible);
   gfx_media_controls_configure(&c, 0, 61);
   CHECK(c.seek_seconds == 5 && c.hide_seconds == 3);
   gfx_media_controls_configure(&c, 601, 3);
   CHECK(c.seek_seconds == 5);
}

static void file_buttons(void)
{
   gfx_media_controls_t controls;
   gfx_media_target_t target;
   fake_player_t player;
   const gfx_media_rect_t *button;
   memset(&controls, 0, sizeof(controls));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   player.available = true;
   target.user = &player; target.identity = &player;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   target.navigation_user = &player; target.step = fake_step; target.directions = 3;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
   CHECK(controls.layout.button_count == 6);
   controls.row_focus = true; controls.focus = 3;
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 2));
   CHECK(controls.focus == 4);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 3));
   CHECK(player.last_direction == -1 && player.advances == 1);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 4));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 5));
   CHECK(player.last_direction == 1 && player.advances == 2);
   target.directions = 1;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 6));
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_NEXT_FILE, 7));
   CHECK(player.advances == 2);
   /* Skip the missing next file in both directions. */
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_FOCUS, 7));
   CHECK(controls.focus == 0);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_PREVIOUS, 7));
   CHECK(controls.focus == 4);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 7));
   CHECK(controls.focus == 0 && player.advances == 2);
   target.directions = 0;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 7));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 7));
   CHECK(controls.focus == 0); /* Play is the only available control. */
   target.directions = 2;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 7));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 7));
   CHECK(controls.focus == 5 && player.advances == 2);
   target.directions = 3;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 8));
   button = &controls.layout.buttons[5];
   gfx_media_controls_pointer(&controls, 0, 0, false, true, 9);
   gfx_media_controls_pointer(&controls, button->x + 1, button->y + 1, true, true, 10);
   gfx_media_controls_release(&controls, button->x + 1, button->y + 1, 11);
   CHECK(player.last_direction == 1 && player.advances == 3);
   /* A file step can complete before the next target is published. */
   player.state.seekable = true;
   player.state.duration_us = 1000000;
   target.directions = 1;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 11));
   gfx_media_controls_pointer(&controls, 0, 0, false, true, 11);
   gfx_media_controls_pointer(&controls, 320, controls.layout.timeline.y + 1,
         true, true, 11);
   CHECK(controls.dragging);
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_NEXT_FILE, 11));
   CHECK(controls.dragging && player.advances == 3);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_PREVIOUS_FILE, 11));
   CHECK(!controls.dragging && controls.row_focus && player.advances == 4);
   gfx_media_controls_release(&controls, 320, controls.layout.timeline.y + 1, 11);
   CHECK(!player.seeks);
   player.state.paused = true;
   player.state.duration_us = player.state.position_us = 1000000;
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_PLAY, 12));
   CHECK(player.seeks == 1 && player.last_seek == 0 && !player.state.paused);
}

static void settings_hide(void *user)
{
   CHECK(user == &test_menu);
   settings_hidden++;
}

static void settings_show(void *user)
{
   CHECK(user == &test_menu);
   settings_shown++;
}

static void settings_button(void)
{
   static menu_media_controls_t media;
   gfx_media_target_t target;
   gfx_media_view_t view;
   fake_player_t player;
   menu_list_t lists;
   menu_rows_t *stack[1];
   unsigned paused;
   memset(&media, 0, sizeof(media));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   memset(&lists, 0, sizeof(lists));
   memset(&view, 0, sizeof(view));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(stack[0]);
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   test_menu.entries.list = &lists;
   CHECK(menu_rows_append(stack[0], "/shows", "", FILE_TYPE_DIRECTORY, 0, 0));
   player.available = player.state.seekable = true;
   player.state.duration_us = 10000000;
   media.settings_hide = settings_hide;
   media.settings_show = settings_show;
   media.settings_user = &test_menu;
   target.user = target.navigation_user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   for (paused = 0; paused < 2; paused++)
   {
      player.state.paused = paused != 0;
      player.pause_refused = true;
      menu_media_controls_update(&media, &target, 640, 480, NULL, 1);
      CHECK(media.controls.layout.button_count == 7);
      if (!paused)
      {
         gfx_media_controls_pointer(&media.controls, 0, 0, false, true, 1);
         gfx_media_controls_pointer(&media.controls, 320,
               media.controls.layout.timeline.y + 1, true, true, 1);
         CHECK(media.controls.dragging);
         media.controls.row_focus = true;
         media.controls.focus = 6;
         CHECK(gfx_media_controls_action(&media.controls, GFX_MEDIA_ACTIVATE, 2));
      }
      else
      {
         gfx_media_rect_t button = media.controls.layout.buttons[6];
         gfx_media_controls_pointer(&media.controls, 0, 0, false, true, 2);
         gfx_media_controls_pointer(&media.controls, button.x + 1, button.y + 1,
               true, true, 3);
         gfx_media_controls_release(&media.controls, button.x + 1, button.y + 1, 4);
      }
      CHECK(settings_opened == paused + 1 && settings_hidden == paused + 1);
      CHECK(player.state.paused == (paused != 0));
      CHECK(!media.controls.held && !media.controls.row_focus);
      CHECK(!media.controls.dragging && !player.seeks);
      CHECK(gfx_media_controls_consume(&media.mailbox, &view));
      CHECK(view.settings_preview && !view.visible);
      menu_media_controls_context_reset(&media, true);
      CHECK(gfx_media_controls_consume(&media.mailbox, &view));
      CHECK(view.settings_preview && !view.visible);
      CHECK(menu_rows_append(stack[0], "/settings", "", 0, 0, 0));
      menu_media_controls_settings_iterate(&media);
      CHECK(media.settings_open && !media.settings_returning);
      CHECK(!menu_media_controls_update(&media, &target, 640, 480, NULL, 3));
      CHECK(menu_rows_append(stack[0], "/nested", "", 0, 0, 0));
      menu_media_controls_settings_iterate(&media);
      CHECK(media.settings_open);
      menu_rows_pop(stack[0], NULL);
      menu_media_controls_settings_iterate(&media);
      CHECK(media.settings_open);
      menu_rows_pop(stack[0], NULL);
      settings_walk_pending = true;
      menu_media_controls_settings_iterate(&media);
      CHECK(media.settings_open && settings_shown == paused);
      settings_walk_pending = false;
      test_menu.flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      menu_media_controls_settings_iterate(&media);
      CHECK(media.settings_open && settings_shown == paused);
      test_menu.flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      menu_media_controls_settings_iterate(&media);
      CHECK(!media.settings_open && media.settings_returning);
      CHECK(settings_shown == paused + 1);
      menu_media_controls_update(&media, &target, 640, 480, NULL, 4);
      CHECK(!menu_media_controls_settings_active(&media));
      CHECK(player.state.paused == (paused != 0));
      CHECK(gfx_media_controls_consume(&media.mailbox, &view));
      CHECK(!view.settings_preview && view.visible);
   }
   menu_media_controls_update(&media, &target, 640, 480, NULL, 4000000);
   CHECK(media.statusbars_active && media.controls.statusbars_hidden);
   settings_refused = true;
   CHECK(!gfx_media_controls_action(&media.controls, GFX_MEDIA_SETTINGS, 4000000));
   CHECK(settings_opened == 3 && settings_hidden == 2 && player.state.paused);
   CHECK(!menu_media_controls_settings_active(&media));
   menu_media_controls_update(&media, &target, 640, 480, NULL, 4000001);
   CHECK(media.statusbars_active && media.controls.statusbars_hidden);
   settings_refused = false;
   menu_media_controls_cancel(&media);
   menu_rows_free(stack[0]);
   test_menu.entries.list = NULL;
}

static void desktop_refresh_lifecycle(void)
{
   static menu_media_controls_t media, other;
   gfx_media_target_t target;
   fake_player_t player;
   memset(&media, 0, sizeof(media));
   memset(&other, 0, sizeof(other));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   player.available = true;
   player.state.dims = VIDEO_SCALE_PACK(320, 240);
   player.state.cadence_num = 24;
   player.state.cadence_den = 1;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   desktop_begin = desktop_end = 0;
   test_settings.bools.media_player_refresh_rate = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 1);
   CHECK(desktop_begin == 1 && !desktop_end);
   player.state.seeking = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 2);
   CHECK(desktop_begin == 1 && !desktop_end);
   player.state.seeking = false;
   test_settings.bools.media_player_refresh_rate = false;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(desktop_end == 1);
   test_settings.bools.media_player_refresh_rate = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 4);
   CHECK(desktop_begin == 2);
   test_settings.uints.crt_switch_resolution = 1;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 5);
   CHECK(desktop_end == 2);
   test_settings.uints.crt_switch_resolution = 0;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 6);
   CHECK(desktop_begin == 3);
   target.identity = &target;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 7);
   CHECK(desktop_end == 3 && desktop_begin == 4);
   menu_media_controls_cancel(&other);
   CHECK(desktop_end == 3);
   menu_media_controls_cancel(&media);
   CHECK(desktop_end == 4 && !desktop_owner.lease);
   test_settings.bools.media_player_refresh_rate = false;
}

static void display_source(void)
{
   static menu_media_controls_t media, other;
   gfx_media_target_t target;
   fake_player_t player;
   unsigned dims;
   float hz;
   memset(&media, 0, sizeof(media));
   memset(&other, 0, sizeof(other));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   player.available = true;
   player.state.dims = VIDEO_SCALE_PACK(320, 240);
   player.state.cadence_num = 24000;
   player.state.cadence_den = 1001;
   target.user = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   CHECK(!gfx_media_display_source(NULL, &dims, &hz) && !dims && !hz);
   menu_media_controls_update(&media, &target, 640, 480, NULL, 1);
   CHECK(!menu_media_controls_display(&dims, &hz));
   test_settings.bools.media_player_crt_switch = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 2);
   CHECK(menu_media_controls_display(&dims, &hz)
         && dims == player.state.dims && hz > 23.97f && hz < 23.98f);
   player.state.paused = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(menu_media_controls_display(&dims, &hz));
   player.state.cadence_num = 23988;
   player.state.cadence_den = 1000;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(menu_media_controls_display(&dims, &hz) && hz > 23.97f && hz < 23.98f);
   player.state.cadence_num = 24;
   player.state.cadence_den = 1;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(menu_media_controls_display(&dims, &hz) && hz == 24.0f);
   player.state.cadence_unstable = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(!menu_media_controls_display(&dims, &hz));
   player.state.cadence_unstable = false;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(menu_media_controls_display(&dims, &hz));
   player.state.seeking = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 4);
   CHECK(menu_media_controls_display(&dims, &hz)
         && dims == player.state.dims);
   CHECK(!gfx_media_display_source(&player.state, &dims, &hz));
   player.state.seeking = false;
   player.state.seek_failed = true;
   CHECK(!gfx_media_display_source(&player.state, &dims, &hz));
   player.state.seek_failed = false;
   player.state.dims = VIDEO_SCALE_PACK(640, 360);
   menu_media_controls_update(&other, &target, 640, 480, NULL, 5);
   menu_media_controls_cancel(&media);
   CHECK(menu_media_controls_display(&dims, &hz)
         && dims == player.state.dims);
   menu_media_controls_update(&other, NULL, 640, 480, NULL, 6);
   CHECK(!menu_media_controls_display(&dims, &hz));
   menu_media_controls_update(&media, &target, 640, 480, NULL, 7);
   CHECK(menu_media_controls_display(&dims, &hz));
   CHECK(!menu_media_controls_action(&media, MENU_ACTION_CANCEL, 8));
   CHECK(!menu_media_controls_display(&dims, &hz));
   player.state.dims = VIDEO_SCALE_PACK(320, 4);
   CHECK(!gfx_media_display_source(&player.state, &dims, &hz));
   player.state.dims = VIDEO_SCALE_PACK(320, 240);
   player.state.cadence_den = 0;
   CHECK(!gfx_media_display_source(&player.state, &dims, &hz));
   player.state.cadence_den = 1;
   player.state.cadence_num = 241;
   CHECK(!gfx_media_display_source(&player.state, &dims, &hz));
   test_settings.bools.media_player_crt_switch = false;
   menu_media_controls_cancel(&media);
   menu_media_controls_cancel(&other);
}

static void queued_display_source(void)
{
   static menu_media_controls_t media;
   menu_list_t lists;
   menu_rows_t *selection[1], *stack[1];
   gfx_media_target_t target;
   fake_player_t players[2];
   unsigned dims;
   float hz;
   memset(&media, 0, sizeof(media));
   memset(&lists, 0, sizeof(lists));
   memset(&target, 0, sizeof(target));
   memset(players, 0, sizeof(players));
   selection[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(selection[0] && stack[0]);
   lists.selection_buf = selection; lists.selection_buf_size = 1;
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   test_menu.entries.list = &lists;
   test_menu.selection_ptr = 0;
   CHECK(menu_rows_append(stack[0], "/shows", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "episode1.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   CHECK(menu_rows_append(selection[0], "episode2.mp4", "", FILE_TYPE_MOVIE, 0, 0));
   media.queue = menu_media_queue_new(&test_menu);
   CHECK(media.queue);
   players[0].available = true;
   players[0].state.dims = VIDEO_SCALE_PACK(320, 240);
   players[0].state.cadence_num = 25;
   players[0].state.cadence_den = 1;
   target.user = &players[0];
   target.identity = &players[0];
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   test_settings.bools.media_player_crt_switch = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 1);
   CHECK(menu_media_controls_display(&dims, &hz) && hz == 25.0f);
   /* Completion may precede the next episode's first frame. */
   players[0].state.seekable = true;
   players[0].state.duration_us = 10000000;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 1);
   gfx_media_controls_pointer(&media.controls, 0, 0, false, true, 1);
   gfx_media_controls_pointer(&media.controls, 320,
         media.controls.layout.timeline.y + 1, true, true, 1);
   CHECK(media.controls.dragging);
   test_settings.bools.media_player_continuous = false;
   CHECK(!menu_media_controls_complete(&media) && media.controls.dragging);
   test_settings.bools.media_player_continuous = true;
   CHECK(menu_media_controls_complete(&media) && test_menu.selection_ptr == 1);
   CHECK(!media.controls.dragging && media.controls.release_inhibit);
   gfx_media_controls_release(&media.controls, 320,
         media.controls.layout.timeline.y + 1, 1);
   CHECK(!players[0].seeks);
   test_settings.bools.media_player_continuous = false;
   menu_media_controls_update(&media, NULL, 640, 480, NULL, 2);
   CHECK(menu_media_controls_display(&dims, &hz) && hz == 25.0f);
   players[1].available = true;
   players[1].state.dims = VIDEO_SCALE_PACK(640, 360);
   target.user = &players[1];
   target.identity = &players[1];
   menu_media_controls_update(&media, &target, 640, 480, NULL, 3);
   CHECK(menu_media_controls_display(&dims, &hz) && hz == 25.0f
         && dims == players[0].state.dims);
   players[1].state.cadence_num = 25;
   players[1].state.cadence_den = 1;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 4);
   CHECK(menu_media_controls_display(&dims, &hz) && hz == 25.0f
         && dims == players[1].state.dims);
   players[1].state.cadence_unstable = true;
   menu_media_controls_update(&media, &target, 640, 480, NULL, 5);
   CHECK(!menu_media_controls_display(&dims, &hz));
   menu_media_controls_cancel(&media);
   menu_rows_free(selection[0]); menu_rows_free(stack[0]);
   test_menu.entries.list = NULL;
   test_settings.bools.media_player_crt_switch = false;
}

#ifdef HAVE_THREADS
static void display_reader(void *user)
{
   mailbox_test_t *t = (mailbox_test_t*)user;
   unsigned dims;
   float hz;
   do
   {
      if (menu_media_controls_display(&dims, &hz))
      {
         if (VIDEO_SCALE_H(dims) != 240
               || (float)VIDEO_SCALE_W(dims) != hz)
            retro_atomic_store_release_int(&t->bad, 1);
         retro_atomic_fetch_add_int(&t->seen, 1);
      }
   } while (!retro_atomic_load_acquire_int(&t->done));
}

static void display_races(void)
{
   mailbox_test_t *t = (mailbox_test_t*)calloc(1, sizeof(*t));
   static menu_media_controls_t media;
   gfx_media_target_t target;
   fake_player_t player;
   sthread_t *thread;
   unsigned i;
   CHECK(t != NULL);
   if (!t) return;
   memset(&media, 0, sizeof(media));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   player.available = true;
   player.state.cadence_den = 1;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   test_settings.bools.media_player_crt_switch = true;
   thread = sthread_create(display_reader, t);
   CHECK(thread != NULL);
   if (thread)
   {
      for (i = 1; i <= 20000; i++)
      {
         unsigned rate = 24 + (i & 1);
         player.state.cadence_num = rate;
         player.state.dims = VIDEO_SCALE_PACK(rate, 240);
         menu_media_controls_update(&media, &target, 640, 480, NULL, i);
      }
      retro_atomic_store_release_int(&t->done, 1);
      sthread_join(thread);
      CHECK(!retro_atomic_load_acquire_int(&t->bad)
            && retro_atomic_load_acquire_int(&t->seen));
   }
   /* Supersede unread updates, then keep reading the current mode. */
   {
      unsigned dims;
      float hz;
      for (i = 30; i <= 60; i++)
      {
         player.state.cadence_num = i;
         player.state.dims = VIDEO_SCALE_PACK(i, 240);
         menu_media_controls_update(&media, &target, 640, 480, NULL, 20000 + i);
      }
      CHECK(menu_media_controls_display(&dims, &hz)
            && dims == VIDEO_SCALE_PACK(60, 240) && hz == 60.0f);
      CHECK(menu_media_controls_display(NULL, NULL));
      player.state.cadence_num = 50;
      menu_media_controls_update(&media, &target, 640, 480, NULL, 20061);
      test_settings.bools.media_player_crt_switch = false;
      menu_media_controls_cancel(&media);
      CHECK(!menu_media_controls_display(&dims, &hz) && !dims && hz == 0.0f);
   }
   free(t);
}
#endif

static void display_rates(void)
{
   static const float rates[] = {24.0f, 48.0f, 50.0f, 59.94f,
      60.0f, 71.928f, 72.0f, 119.88f, 120.0f};
   video_display_config_t modes[9];
   unsigned i, dims = VIDEO_SCALE_PACK(1920, 1080);
   float rate;
   memset(modes, 0, sizeof(modes));
   for (i = 0; i < 9; i++)
   {
      modes[i].dims = dims;
      modes[i].bpp = 32;
      modes[i].refreshrate_float = rates[i];
   }
   rate = gfx_media_display_rate(modes, 9, dims, 32, 24000, 1001, 60.0f);
   CHECK(rate > 71.927f && rate < 71.929f);
   CHECK(gfx_media_display_rate(modes, 9, dims, 32, 24, 1, 60.0f) == 48.0f);
   CHECK(gfx_media_display_rate(modes, 9, dims, 32, 25, 1, 60.0f) == 50.0f);
   CHECK(gfx_media_display_rate(modes, 9, dims, 32, 30, 1, 60.0f) == 60.0f);
   rate = gfx_media_display_rate(modes, 9, dims, 32, 24000, 1001, 119.88f);
   CHECK(rate > 119.879f && rate < 119.881f);
   CHECK(!gfx_media_display_rate(modes + 4, 1, dims, 32, 24, 1, 60.0f));
   CHECK(!gfx_media_display_rate(modes, 9, dims, 16, 30, 1, 60.0f));
   CHECK(!gfx_media_display_rate(modes, 9, VIDEO_SCALE_PACK(1280, 720),
            32, 30, 1, 60.0f));
   CHECK(!gfx_media_display_rate(modes, 9, dims, 32, 30, 0, 60.0f));
   CHECK(!gfx_media_display_rate(NULL, 9, dims, 32, 30, 1, 60.0f));
   modes[4].interlaced = true;
   CHECK(!gfx_media_display_rate(modes + 4, 1, dims, 32, 30, 1, 60.0f));
   modes[4].interlaced = false;
   modes[4].dblscan = true;
   CHECK(!gfx_media_display_rate(modes + 4, 1, dims, 32, 30, 1, 60.0f));
   modes[4].dblscan = false;
   modes[4].refreshrate_float = 0.0f;
   modes[4].refreshrate = 60;
   CHECK(gfx_media_display_rate(modes + 4, 1, dims, 32, 30, 1, 60.0f) == 60.0f);
}

static bool toolbar_settings(void *user)
{
   unsigned *opened = (unsigned*)user;
   (*opened)++;
   return true;
}

static int audio_selected;
static unsigned audio_calls;
static bool audio_refused;
static bool fake_audio_select(void *user, int index, int64_t now)
{
   fake_player_t *player = (fake_player_t*)user;
   CHECK(player && now > 0);
   audio_calls++;
   if (audio_refused) return false;
   audio_selected = index;
   return true;
}

static void audio_toolbar(bool shaders)
{
   static gfx_media_mailbox_t mailbox;
   gfx_media_view_t view;
   static gfx_media_controls_t controls;
   gfx_media_target_t target;
   fake_player_t player;
   gfx_anim_preview_t *session = (gfx_anim_preview_t*)calloc(1, sizeof(*session));
   const gfx_media_rect_t *button;
   unsigned opened = 0;
   menu_media_controls_t *menu;
   font_data_t font;
   audio_calls = audio_captions = 0;
   CHECK(session != NULL);
   if (!session) return;
   memset(&controls, 0, sizeof(controls));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   memset(&mailbox, 0, sizeof(mailbox));
   session->audio_track_count = 3;
   session->audio_tracks[0].supported = session->audio_tracks[2].supported = true;
   session->audio_tracks[0].info.index = 1;
   session->audio_tracks[1].info.index = 3;
   session->audio_tracks[2].info.index = 6;
   strcpy(session->audio_tracks[0].language, "eng");
   strcpy(session->audio_tracks[2].language, "jpn");
   player.available = player.state.seekable = true;
   player.state.paused = true;
   player.state.position_us = 25000000;
   target.user = &player; target.identity = &player;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   target.step = fake_step; target.navigation_user = &player;
   target.settings = toolbar_settings; target.settings_user = &opened;
   {
      gfx_media_layout_t preview;
      CHECK(!gfx_media_preview_layout(&preview, 0, 480, 150, false));
      CHECK(gfx_media_preview_layout(&preview, 640, 480, 150, false));
      controls.scale_percent = 150;
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
      CHECK(preview.button_count == 7 && preview.unit == 30);
      CHECK(!memcmp(&preview.panel, &controls.layout.panel, sizeof(preview.panel)));
      CHECK(!memcmp(&preview.timeline, &controls.layout.timeline, sizeof(preview.timeline)));
      CHECK(!memcmp(preview.buttons, controls.layout.buttons, 7 * sizeof(preview.buttons[0])));
      controls.held = controls.dragging = true;
      target.controls_top = true;
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
      CHECK(!controls.held && !controls.dragging && controls.release_inhibit);
      CHECK(gfx_media_preview_layout(&preview, 640, 480, 150, true));
      CHECK(controls.layout.top && controls.layout.panel.y == 40);
      CHECK(!memcmp(preview.buttons, controls.layout.buttons, 7 * sizeof(preview.buttons[0])));
      CHECK(controls.layout.timeline.y == preview.timeline.y);
      target.placement[MEDIA_SLOT_PLAY] = (20u << 24) | (10u << 18) | 511u;
      target.placement[MEDIA_SLOT_BACK] = MEDIA_SLOT_HIDDEN;
      target.placement[MEDIA_SLOT_TIMELINE] = (20u << 24) | (10u << 18) | (511u << 9);
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
      CHECK(controls.layout.buttons[0].x + controls.layout.buttons[0].w == 640);
      CHECK(!controls.layout.buttons[1].w && !controls.layout.buttons[1].h);
      CHECK(controls.layout.timeline.y + controls.layout.timeline.h == 480);
      gfx_media_controls_pointer(&controls, 639, 10, false, true, 1);
      CHECK(controls.hover == 0);
      player.state.duration_us = 60000000;
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
      gfx_media_controls_pointer(&controls, 10, 479, true, true, 1);
      player.state.duration_us = 0;
      CHECK(controls.dragging);
      gfx_media_controls_cancel_pointer(&controls);
      memset(target.placement, 0, sizeof(target.placement));
      target.controls_top = false;
      controls.scale_percent = 100;
   }
   target.subtitle_tracks = true;
   target.shaders = shaders ? toolbar_settings : NULL;
   gfx_media_controls_audio_target(&target, session, fake_audio_select, NULL);
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
   CHECK(controls.layout.button_count == 9 + (shaders ? 1u : 0u));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_FOCUS, 2));
   controls.focus = 7;
   player.state.seekable = false;
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 2));
   CHECK(!audio_calls && !opened && !controls.subtitle_requested);
   /* Subtitles and Shaders follow the optional audio selector. */
   controls.focus = 8;
   player.state.seekable = false;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
   CHECK(controls.focus == 7);
   /* A state refresh during input must not turn Settings into Audio. */
   player.state.seekable = true;
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_SETTINGS, 2));
   CHECK(opened == 1 && !audio_calls);
   opened = 0;
   gfx_media_controls_publish(&controls, &mailbox);
   CHECK(gfx_media_controls_consume(&mailbox, &view));
   CHECK(!view.audio_tracks);
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
   CHECK(controls.focus == 8);
   if (shaders)
   {
      controls.focus = 9;
      target.subtitle_tracks = false;
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
      CHECK(controls.focus == 8);
      target.subtitle_tracks = true;
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
      CHECK(controls.focus == 9);
   }
   /* Replace Audio with Subtitles without changing the button count. */
   target.subtitle_tracks = false;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
   controls.focus = 7;
   button = &controls.layout.buttons[7];
   gfx_media_controls_pointer(&controls, 0, 0, false, true, 2);
   gfx_media_controls_pointer(&controls, button->x + 1, button->y + 1, true, true, 2);
   player.state.seekable = false;
   target.subtitle_tracks = true;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
   CHECK(!controls.focus && !controls.held && controls.release_inhibit);
   gfx_media_controls_release(&controls, button->x + 1, button->y + 1, 2);
   CHECK(!controls.subtitle_requested);
   player.state.seekable = true;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
   controls.focus = 6;
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 3));
   CHECK(controls.focus == 7);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 4));
   CHECK(audio_selected == 6 && audio_calls == 1 && !opened
         && !controls.subtitle_requested && player.state.paused
         && player.state.position_us == 25000000);
   audio_refused = true;
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 5));
   CHECK(controls.target.audio_track_index == 6);
   audio_refused = false;
   button = &controls.layout.buttons[7];
   controls.release_inhibit = false;
   gfx_media_controls_pointer(&controls, button->x + 1, button->y + 1, true, true, 6);
   gfx_media_controls_release(&controls, button->x + 1, button->y + 1, 7);
   CHECK(audio_selected == 1 && audio_calls == 3);
   gfx_media_controls_pointer(&controls, controls.layout.panel.x + 1,
         controls.layout.panel.y + 1, false, true, 8);
   gfx_media_controls_pointer(&controls, controls.layout.panel.x + 1,
         controls.layout.panel.y + 1, true, true, 9);
   CHECK(controls.press_target == -1);
   button = &controls.layout.buttons[8];
   gfx_media_controls_release(&controls, button->x + 1, button->y + 1, 10);
   CHECK(!controls.subtitle_requested);
   controls.focus = 8;
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 8));
   CHECK(controls.subtitle_requested);
   gfx_media_controls_publish(&controls, &mailbox);
   CHECK(gfx_media_controls_consume(&mailbox, &view));
   CHECK(view.audio_tracks && view.audio_track_number == 1
         && !strcmp(view.audio_language, "eng") && view.layout.button_count == 9 + (shaders ? 1u : 0u));
   menu = (menu_media_controls_t*)calloc(1, sizeof(*menu));
   CHECK(menu != NULL);
   if (menu)
   {
      gfx_media_view_t *preview = &menu->mailbox.views[gfx_media_read_slot(&menu->mailbox.slots)];
      *preview = view;
      menu->subtitle_mailbox.views[gfx_media_read_slot(
            &menu->subtitle_mailbox.slots)].discovering = true;
      memset(&font, 0, sizeof(font));
      font.size = 20.0f;
      drawing = true;
      menu_media_controls_frame(menu, false);
      menu_media_controls_draw(menu, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
      drawing = false;
      CHECK(audio_captions == 3);
      {
         unsigned frame;
         unsigned dims = VIDEO_SCALE_PACK(640, 480);
         test_counter = menu->labels.caption;
         counter_measures = 0;
         preview->playback.duration_us = 60000000;
         preview->dragging = false;
         for (frame = 0; frame < 60; frame++)
         {
            preview->playback.position_us = 2000000 + frame * 16000;
            menu_media_controls_draw(menu, &test_display, NULL, dims, &font);
         }
         CHECK(counter_measures == 1);
         CHECK(!strcmp(test_counter, "0:00:02 / 0:01:00 | A1 eng"));
         preview->dragging = true;
         preview->drag_us = 3000000;
         menu_media_controls_draw(menu, &test_display, NULL, dims, &font);
         CHECK(!strcmp(test_counter, "0:00:03 / 0:01:00 | A1 eng"));
         strcpy(preview->audio_language, "fra");
         menu_media_controls_draw(menu, &test_display, NULL, dims, &font);
         CHECK(strstr(test_counter, "A1 fra") != NULL);
         test_generation++;
         menu_media_controls_draw(menu, &test_display, NULL, dims, &font);
         CHECK(counter_measures == 4);
         preview->playback.duration_us = 500000;
         preview->drag_us = 0;
         menu_media_controls_draw(menu, &test_display, NULL, dims, &font);
         CHECK(strstr(test_counter, "0:00:00.000 / 0:00:00.500") != NULL);
         preview->drag_us = 1;
         menu_media_controls_draw(menu, &test_display, NULL, dims, &font);
         CHECK(strstr(test_counter, "0:00:00.001 / 0:00:00.500") != NULL);
         test_counter = NULL;
      }
      free(menu);
   }
   if (shaders)
   {
      controls.focus = 9;
      CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 12));
      CHECK(opened == 1 && audio_calls == 3);
      CHECK(gfx_media_controls_update(&controls, &target, 320, 240, 13));
      CHECK(controls.layout.buttons[0].w >= controls.layout.unit);
      CHECK(controls.layout.buttons[9].w > controls.layout.buttons[0].w);
      CHECK(controls.layout.buttons[9].x + controls.layout.buttons[9].w <= 320);
      gfx_media_controls_pointer(&controls, controls.layout.buttons[9].x
            + controls.layout.buttons[9].w - 1, controls.layout.buttons[9].y + 1,
            false, true, 14);
      CHECK(controls.hover == 9);
      {
         static const unsigned widths[] = {96, 240, 360};
         unsigned i, k;
         for (k = 0; k < 3; k++)
         {
            int right = 0;
            CHECK(gfx_media_controls_update(&controls, &target, widths[k], 1920, 15));
            CHECK(controls.layout.timeline.w > 0);
            for (i = 0; i < controls.layout.button_count; i++)
            {
               button = &controls.layout.buttons[i];
               CHECK(button->w > 4 && button->x >= right);
               right = button->x + button->w;
               CHECK(right <= (int)widths[k]);
               gfx_media_controls_pointer(&controls, button->x + button->w / 2,
                     button->y + 1, false, true, 16);
               CHECK(controls.hover == (int)i);
               if (i > 0)
               {
                  int edge = controls.layout.buttons[i-1].x
                        + controls.layout.buttons[i-1].w;
                  int split = edge + (button->x - edge) / 2;
                  gfx_media_controls_pointer(&controls, split - 1,
                        button->y, false, true, 16);
                  CHECK(controls.hover == (int)i - 1);
                  gfx_media_controls_pointer(&controls, split,
                        button->y, false, true, 16);
                  CHECK(controls.hover == (int)i);
               }
            }
         }
      }
   }
   gfx_media_controls_reset(&controls);
   free(session);
}

static int audio_requested;
static bool audio_request_refused;
static bool fake_audio_request(void *user, int index)
{
   CHECK(user != NULL);
   if (audio_request_refused) return false;
   audio_requested = index;
   return true;
}

static void audio_context_resume(void)
{
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   gfx_anim_preview_audio_track_t tracks[2];
   gfx_media_target_t target;
   fake_player_t player;
   CHECK(media != NULL);
   if (!media) return;
   memset(tracks, 0, sizeof(tracks));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   tracks[0].supported = tracks[1].supported = true;
   tracks[0].info.index = 1; tracks[1].info.index = 6;
   player.available = player.state.seekable = player.state.paused = true;
   player.state.position_us = 25000000;
   target.user = &player; target.identity = &player;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   target.source_path = "/audio-track.mp4";
   target.audio_tracks = tracks; target.audio_track_count = 2;
   target.audio_track_index = 6;
   target.request_audio = fake_audio_request;
   target.select_audio = fake_audio_select;
   test_settings.bools.menu_thumbnail_preview_audio = true;
   audio_refused = false;
   menu_media_controls_update(media, &target, 640, 480, NULL, 1);
   media->controls.row_focus = true;
   media->controls.focus = 7;
   CHECK(gfx_media_controls_action(&media->controls, GFX_MEDIA_ACTIVATE, 1));
   CHECK(media->picker == GFX_PICK_AUDIO && media->pick_focus == 1);
   CHECK(menu_media_controls_action(media, MENU_ACTION_UP, 1));
   CHECK(menu_media_controls_action(media, MENU_ACTION_OK, 1));
   CHECK(!media->picker && audio_selected == 1);
   CHECK(gfx_media_controls_update(&media->controls, &target, 640, 480, 1));
   menu_media_controls_context_reset(media, true);
   CHECK(media->resume_path && media->resume_audio_track == 7);
   player.state.position_us = 0;
   player.state.paused = false;
   target.audio_track_index = -1;
   audio_request_refused = true;
   menu_media_controls_resume(media, &target, 2);
   CHECK(media->resume_path && !player.seeks);
   audio_request_refused = false;
   menu_media_controls_resume(media, &target, 3);
   CHECK(!media->resume_path && audio_requested == 6 && player.seeks == 1
         && player.last_seek == 25000000 && player.state.paused);
   menu_media_controls_cancel(media);
   free(media);
}

static void combined_subtitle_toolbar(void)
{
   static gfx_media_mailbox_t mailbox;
   gfx_media_view_t view;
   static gfx_media_controls_t controls;
   gfx_media_target_t target;
   fake_player_t player;
   unsigned variant;
   for (variant = 0; variant < 3; variant++)
   {
      unsigned opened = 0;
      unsigned base = variant == 2 ? 7 : variant == 1 ? 6 : 4;
      const gfx_media_rect_t *button;
      memset(&controls, 0, sizeof(controls));
      memset(&target, 0, sizeof(target));
      memset(&player, 0, sizeof(player));
      memset(&mailbox, 0, sizeof(mailbox));
      player.available = true;
      target.user = target.navigation_user = &player;
      target.identity = &player;
      target.state = fake_state;
      target.pause = fake_pause;
      target.seek = fake_seek;
      target.subtitle_tracks = true;
      if (variant)
      {
         target.step = fake_step;
         target.directions = 3;
      }
      if (variant == 2)
      {
         target.settings = toolbar_settings;
         target.settings_user = &opened;
      }
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
      CHECK(controls.layout.button_count == base + 1);
      controls.row_focus = true;
      controls.focus = base;
      CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 2));
      CHECK(controls.subtitle_requested && !opened && !player.advances);
      controls.subtitle_requested = false;
      if (variant)
      {
         controls.focus = 4;
         CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 3));
         CHECK(player.advances == 1 && player.last_direction == -1);
      }
      if (variant == 2)
      {
         controls.focus = 6;
         CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 4));
         CHECK(opened == 1);
      }
      gfx_media_controls_publish(&controls, &mailbox);
      CHECK(gfx_media_controls_consume(&mailbox, &view));
      CHECK(view.subtitle_tracks && view.layout.button_count == base + 1);
      button = &controls.layout.buttons[base];
      gfx_media_controls_pointer(&controls, 0, 0, false, true, 5);
      gfx_media_controls_pointer(&controls, button->x + 1, button->y + 1, true, true, 6);
      gfx_media_controls_release(&controls, button->x + 1, button->y + 1, 7);
      CHECK(controls.subtitle_requested);
      CHECK(opened == (variant == 2 ? 1u : 0u));
      CHECK(player.advances == (variant ? 1u : 0u));
      controls.subtitle_requested = false;
      if (!variant)
      {
         CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_PREVIOUS_FILE, 8));
         CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_NEXT_FILE, 8));
         CHECK(!controls.subtitle_requested);
      }
      if (variant < 2)
      {
         CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_SETTINGS, 8));
         CHECK(!controls.subtitle_requested);
      }
      target.subtitle_tracks = false;
      controls.focus = base;
      CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 8));
      CHECK(controls.layout.button_count == base && !controls.focus);
   }
}

static void subtitle_button(void)
{
   gfx_media_controls_t c;
   gfx_media_target_t target;
   fake_player_t player;
   const gfx_media_rect_t *button;
   memset(&c, 0, sizeof(c));
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   player.available = true;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   target.subtitle_tracks = true;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 1));
   CHECK(c.layout.button_count == 5);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 2));
   /* Unseekable playback leaves Play and CC reachable in one step. */
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_NEXT, 3));
   CHECK(c.focus == 4);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_ACTIVATE, 4));
   CHECK(c.subtitle_requested && !player.seeks && !player.pauses);
   c.subtitle_requested = false;
   button = &c.layout.buttons[4];
   gfx_media_controls_pointer(&c, button->x + 1, button->y + 1, false, true, 5);
   gfx_media_controls_pointer(&c, button->x + 1, button->y + 1, true, true, 6);
   gfx_media_controls_release(&c, button->x + 1, button->y + 1, 7);
   CHECK(c.subtitle_requested && !player.seeks && !player.pauses);
   target.identity = &target;
   CHECK(gfx_media_controls_update(&c, &target, 640, 480, 8));
   CHECK(!c.subtitle_requested);
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_FOCUS, 9));
   CHECK(gfx_media_controls_action(&c, GFX_MEDIA_PREVIOUS, 10));
   CHECK(c.focus == 4);
}

static int capture_caption_y(void *user, const char *text, int x, int y,
      int size, uint32_t color, unsigned flags, int paint)
{
   if (paint)
      *(int*)user = y;
   return 10;
}

static void caption_rect(void *user, int x, int y, int w, int h, uint32_t color)
{
}

static void subtitles_without_transport(void)
{
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   gfx_media_subtitle_view_t view;
   font_data_t font;
   unsigned before;
   CHECK(media != NULL);
   if (!media)
      return;
   memset(&view, 0, sizeof(view));
   memset(&font, 0, sizeof(font));
   font.size = 20.0f;
   strcpy(view.text, "First line\nSecond line");
   gfx_media_subtitle_publish(&media->subtitle_mailbox, &view);
   before = captions;
   drawing = true;
   menu_media_controls_frame(media, false);
   menu_media_controls_draw(media, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
   drawing = false;
   CHECK(!menu_media_view(media)->visible && captions == before + 2);
   strcpy(view.text, "Styled sign");
   view.alignment = 9;
   view.argb = 0xff112233U;
   gfx_media_subtitle_publish(&media->subtitle_mailbox, &view);
   drawing = true;
   menu_media_controls_draw(media, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
   drawing = false;
   CHECK(captions == before + 3);
   {
      static const char script[] = "[Script Info]\nPlayResX: 640\nPlayResY: 480\n"
         "[Events]\nFormat: Start,End,Text\n"
         "Dialogue: 0:00:00.00,0:00:02.00,{\\an7\\pos(100,40)\\fs20\\c&HFF&}@\n"
         "Dialogue: 0:00:02.00,0:00:04.00,{\\an8}A";
      gfx_media_view_t *preview = &media->mailbox.views[gfx_media_read_slot(&media->mailbox.slots)];
      int caption_y = -1;
      rsubtitle_ass_target_t target;
      char *input = (char*)malloc(sizeof(script));
      int status;
      CHECK(input != NULL);
      memcpy(input, script, sizeof(script));
      view.ass = rsubtitle_ass_begin(input, sizeof(script)-1);
      do { status = rsubtitle_srt_iterate(view.ass, 64); } while (!status);
      CHECK(status == 1);
      view.ass_time = 500000;
      gfx_media_subtitle_publish(&media->subtitle_mailbox, &view);
      drawing = true;
      menu_media_controls_draw(media, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
      menu_media_controls_draw(media, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
      drawing = false;
      CHECK(captions == before + 5);
      target.user = &caption_y;
      target.width = 640;
      target.height = 480;
      target.glyph = capture_caption_y;
      target.rect = caption_rect;
      view.ass_time = 2500000;
      gfx_media_subtitle_publish(&media->subtitle_mailbox, &view);
      rsubtitle_srt_free(view.ass);
      view.ass = NULL;
      CHECK(gfx_media_preview_layout(&preview->layout, 640, 480, 150, true));
      preview->visible = true;
      CHECK(menu_media_ass_draw(media, &target));
      CHECK(caption_y >= preview->layout.panel.y + preview->layout.panel.h);
      preview->visible = false;
      CHECK(menu_media_ass_draw(media, &target));
      CHECK(caption_y == 24);
   }
   gfx_media_subtitle_publish(&media->subtitle_mailbox, NULL);
   before = captions;
   drawing = true;
   menu_media_controls_frame(media, false);
   menu_media_controls_draw(media, &test_display, NULL, VIDEO_SCALE_PACK(640, 480), &font);
   drawing = false;
   CHECK(captions == before);
   menu_media_controls_cancel(media);
   free(media);
}

static void context_resume(void)
{
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   fake_player_t player;
   gfx_media_target_t target;
   char path[] = "movie.mp4";
   CHECK(media != NULL);
   if (!media) return;
   memset(&player, 0, sizeof(player));
   memset(&target, 0, sizeof(target));
   player.available = true;
   player.state.seekable = true;
   player.state.duration_us = 10000000;
   player.state.position_us = 3000000;
   player.state.paused = true;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   target.source_path = path;
   menu_media_controls_update(media, &target, 640, 480, NULL, 1);
   menu_media_controls_context_reset(media, true);
   CHECK(media->resume_path && media->resume.position_us == 3000000);
   menu_media_controls_context_reset(media, true);
   path[0] = 'X';
   target.source_path = "movie.mp4";
   player.available = false;
   player.state.position_us = 0;
   player.state.paused = false;
   menu_media_controls_update(media, &target, 640, 480, NULL, 2);
   CHECK(media->resume_path && !player.seeks);
   player.available = true;
   player.pause_refused = true;
   menu_media_controls_update(media, &target, 640, 480, NULL, 3);
   CHECK(media->resume_path && !player.seeks);
   player.pause_refused = false;
   player.seek_refused = true;
   menu_media_controls_update(media, &target, 640, 480, NULL, 4);
   CHECK(media->resume_path && !player.seeks);
   player.seek_refused = false;
   media->settings_open = true;
   menu_media_controls_update(media, &target, 640, 480, NULL, 5);
   CHECK(!media->resume_path && player.seeks == 1);
   CHECK(player.state.paused && player.state.position_us == 3000000);
   media->settings_open = false;
   player.state.seeking = true;
   player.state.seek_target_us = 7000000;
   menu_media_controls_context_reset(media, true);
   CHECK(media->resume_path && media->resume.position_us == 7000000);
   player.state.seeking = false;
   target.source_path = "other.mp4";
   menu_media_controls_update(media, &target, 640, 480, NULL, 6);
   CHECK(!media->resume_path && player.seeks == 1);
   menu_media_controls_context_reset(media, true);
   CHECK(media->resume_path != NULL);
   menu_media_controls_context_reset(media, false);
   CHECK(!media->resume_path);
   menu_media_controls_update(media, &target, 640, 480, NULL, 7);
   menu_media_controls_context_reset(media, true);
   CHECK(media->resume_path != NULL);
   menu_media_controls_cancel(media);
   CHECK(!media->resume_path);
   free(media);
}

static void shader_toolbar(void)
{
   static gfx_media_controls_t controls;
   gfx_media_target_t target;
   static gfx_media_mailbox_t mailbox;
   gfx_media_view_t view;
   fake_player_t player;
   unsigned opened = 0;
   memset(&controls, 0, sizeof(controls));
   memset(&target, 0, sizeof(target));
   memset(&mailbox, 0, sizeof(mailbox));
   memset(&view, 0, sizeof(view));
   memset(&player, 0, sizeof(player));
   player.available = true;
   player.state.paused = true;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.image = true;
   /* An image has no transport callbacks. */
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 1));
   target.shaders = toolbar_settings;
   target.settings_user = &opened;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 2));
   CHECK(controls.layout.button_count == 3);
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_PLAY, 3));
   {
      const gfx_media_rect_t *b = &controls.layout.buttons[2];
      int pad = (b->y - controls.layout.panel.y) / 2;
      gfx_media_controls_pointer(&controls, b->x, b->y - pad, false, true, 3);
      CHECK(controls.hover == 2);
      gfx_media_controls_pointer(&controls, b->x, b->y + b->h + pad - 1, false, true, 3);
      CHECK(controls.hover == 2);
      gfx_media_controls_pointer(&controls, b->x, b->y + b->h + pad, false, true, 3);
      CHECK(controls.hover == 3);
   }
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_STOP, 3));
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_SEEK_FORWARD, 3));
   /* Confirm on the picture keeps the viewer: Shaders only from its
    * focused toolbar */
   CHECK(!gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 3));
   CHECK(opened == 0);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_FOCUS, 4));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 4));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 4));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 4));
   CHECK(controls.image_zoom == 1);
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_NEXT, 4));
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 4));
   CHECK(opened == 1 && player.seeks == 0);
   gfx_media_controls_publish(&controls, &mailbox);
   CHECK(gfx_media_controls_consume(&mailbox, &view));
   CHECK(view.image && view.shaders && view.layout.button_count == 3);
   CHECK(view.layout.panel.h < 2 * view.layout.unit);
   target.image = false;
   target.pause = fake_pause;
   target.seek = fake_seek;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 5));
   CHECK(controls.layout.button_count == 5);
   controls.row_focus = true;
   controls.focus = 4;
   CHECK(gfx_media_controls_action(&controls, GFX_MEDIA_ACTIVATE, 6));
   CHECK(opened == 2 && player.state.paused);
   target.shaders = NULL;
   CHECK(gfx_media_controls_update(&controls, &target, 640, 480, 7));
   CHECK(controls.layout.button_count == 4 && controls.focus == 0);
}

static void media_panel_fill(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   gfx_media_target_t target;
   fake_player_t player;
   unsigned mode;
   int right;
   CHECK(m != NULL); if (!m) return;
   memset(&target, 0, sizeof(target)); memset(&player, 0, sizeof(player));
   player.available = player.state.seekable = player.state.paused = true;
   player.state.duration_us = 100000000;
   target.user = &player; target.identity = &player;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   m->fullscreen = true;
   m->statusbar_width = 24; m->statusbar_height = 40;
   for (mode = 1; mode <= 2; mode++)
   {
      const gfx_media_layout_t *layout = &m->controls.layout;
      test_settings.uints.media_player_statusbars = mode;
      menu_media_controls_update(m, &target, 640, 480, NULL, 1000);
      if (mode == 1)
      {
         CHECK(layout->panel.x > 0);
         CHECK(layout->panel.x + layout->panel.w < 640 - 24);
         CHECK(layout->panel.y + layout->panel.h < 480 - 40);
      }
      else
      {
         CHECK(layout->panel.x == 0 && layout->panel.w == 640);
         CHECK(layout->panel.y + layout->panel.h == 480);
         CHECK(layout->timeline.x == 2 * (layout->unit / 3));
         CHECK(layout->timeline.w == 640 - 2 * layout->timeline.x);
         CHECK(layout->buttons[0].x > 0);
         CHECK(layout->buttons[0].w <= 3 * layout->unit);
         CHECK(layout->buttons[layout->button_count - 1].x
               + layout->buttons[layout->button_count - 1].w < 640);
      }
   }
   target.identity = m;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1001);
   CHECK(m->controls.layout.panel.y + m->controls.layout.panel.h == 480);
   CHECK(m->controls.layout.panel.x == 0 && m->controls.layout.panel.w == 640);
   right = m->controls.layout.timeline.x + m->controls.layout.timeline.w - 1;
   gfx_media_controls_pointer(&m->controls, right, m->controls.layout.timeline.y + 1,
         false, true, 1002);
   right = m->controls.layout.timeline.x + m->controls.layout.timeline.w - 1;
   gfx_media_controls_pointer(&m->controls, right, m->controls.layout.timeline.y + 1,
         true, true, 1003);
   CHECK(m->controls.dragging);
   CHECK(menu_media_controls_release(m, right, m->controls.layout.timeline.y + 1, 1004));
   CHECK(player.seeks == 1 && player.last_seek > 99000000);
   test_settings.uints.media_player_statusbars = 1;
   menu_media_controls_update(m, &target, 640, 480, NULL, 1005);
   CHECK(m->controls.layout.panel.y + m->controls.layout.panel.h < 440);
   test_settings.uints.media_player_statusbars = 0;
   menu_media_controls_cancel(m); free(m);
}

static void windowed_statusbars(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   gfx_media_target_t target;
   fake_player_t player;
   unsigned mode, kind;
   CHECK(m != NULL); if (!m) return;
   memset(&target, 0, sizeof(target)); memset(&player, 0, sizeof(player));
   player.available = true;
   target.user = &player; target.identity = &player; target.state = fake_state;
   test_settings.bools.media_player_statusbars_windowed_hide = true;
   m->fullscreen = true;
   for (kind = 0; kind < 3; kind++)
   {
      target.image = kind == 1;
      for (mode = 0; mode < 3; mode++)
      {
         test_settings.uints.media_player_statusbars = mode;
         test_settings.bools.video_fullscreen = false;
         m->statusbars_activity = 1000;
         menu_media_controls_update(m, kind == 2 ? NULL : &target, 640, 480, NULL, 1000);
         CHECK(m->controls.statusbars_hidden == (mode != 1));
         menu_media_controls_action(m, MENU_ACTION_INFO, 2000);
         menu_media_controls_update(m, kind == 2 ? NULL : &target, 640, 480, NULL, 2000);
         CHECK(m->controls.statusbars_hidden == (mode != 1));
         test_settings.bools.video_fullscreen = true;
         menu_media_controls_update(m, kind == 2 ? NULL : &target, 640, 480, NULL, 2001);
         CHECK(m->controls.statusbars_hidden == (mode == 2));
      }
   }
   test_settings.uints.media_player_statusbars = 0;
   test_settings.bools.video_fullscreen = false;
   target.image = true;
   test_menu.external_image_row = test_menu.selection_ptr + 1;
   m->statusbars_activity = 3000;
   menu_media_controls_update(m, &target, 640, 480, NULL, 3000);
   CHECK(m->controls.external_image && m->controls.visible && !m->controls.statusbars_hidden);
   menu_media_controls_update(m, &target, 640, 480, NULL, 3003000);
   CHECK(m->controls.statusbars_hidden);
   m->fullscreen = false;
   menu_media_controls_update(m, NULL, 640, 480, NULL, 3003001);
   CHECK(!m->controls.external_image && !test_menu.external_image_row);
   m->fullscreen = true;
   test_settings.bools.media_player_statusbars_windowed_hide = false;
   m->statusbars_activity = 3000;
   menu_media_controls_update(m, NULL, 640, 480, NULL, 3000);
   CHECK(!m->controls.statusbars_hidden);
   menu_media_controls_update(m, NULL, 640, 480, NULL, 3003000);
   CHECK(m->controls.statusbars_hidden);
   menu_media_controls_cancel(m); free(m);
}

static void held_file_navigation(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   gfx_media_target_t target;
   fake_player_t player;
   unsigned direction, kind;
   static const enum menu_action actions[] = { MENU_ACTION_UP, MENU_ACTION_DOWN };
   CHECK(m != NULL); if (!m) return;
   memset(&target, 0, sizeof(target)); memset(&player, 0, sizeof(player));
   player.available = player.state.seekable = true;
   target.user = &player; target.identity = &player;
   target.state = fake_state; target.pause = fake_pause; target.seek = fake_seek;
   player.state.duration_us = 10000000;
   m->fullscreen = true;
   for (kind = 0; kind < 3; kind++)
   {
      target.image = kind == 1;
      menu_media_controls_update(m, kind == 2 ? NULL : &target, 640, 480, NULL, 1000);
      for (direction = 0; direction < 2; direction++)
      {
         if (!kind)
         {
            gfx_media_controls_pointer(&m->controls, 0, 0, false, true, 1000);
            gfx_media_controls_pointer(&m->controls, 320,
                  m->controls.layout.timeline.y + 1, true, true, 1000);
            CHECK(m->controls.dragging);
         }
         test_menu.scroll.steps = 7;
         m->controls.row_focus = true;
         m->controls.statusbars_hidden = true;
         m->statusbars_activity = 100;
         CHECK(!menu_media_controls_action(m, actions[direction], 2000));
         if (!kind)
         {
            CHECK(!m->controls.dragging);
            gfx_media_controls_release(&m->controls, 320,
                  m->controls.layout.timeline.y + 1, 2000);
         }
         CHECK(test_menu.scroll.steps == 1);
         CHECK(!m->controls.row_focus);
         CHECK(m->statusbars_activity == 100);
         CHECK(!player.seeks && !player.pauses);
      }
   }
   test_menu.scroll.steps = 0;
   menu_media_controls_update(m, &target, 640, 480, NULL, 3000);
   CHECK(menu_media_controls_action(m, MENU_ACTION_DOWN, 3001));
   CHECK(m->controls.row_focus);
   CHECK(menu_media_controls_action(m, MENU_ACTION_UP, 3002));
   CHECK(!m->controls.row_focus);
   m->fullscreen = false;
   test_menu.scroll.steps = 1;
   CHECK(menu_media_controls_action(m, MENU_ACTION_DOWN, 3003));
   CHECK(m->controls.row_focus);
   test_menu.scroll.steps = 0;
   menu_media_controls_cancel(m); free(m);
}

static void image_navigation(void)
{
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   gfx_media_target_t target;
   fake_player_t player;
   unsigned opened = 0;
   unsigned focused;
   CHECK(media != NULL);
   if (!media) return;
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   player.available = true;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.image = true;
   target.shaders = toolbar_settings;
   target.settings_user = &opened;
   CHECK(gfx_media_controls_update(&media->controls, &target, 640, 480, 1));
   for (focused = 0; focused < 2; focused++)
   {
      const gfx_media_rect_t *button = &media->controls.layout.buttons[0];
      media->controls.row_focus = focused != 0;
      gfx_media_controls_pointer(&media->controls, 0, 0, false, true, 1);
      gfx_media_controls_pointer(&media->controls, button->x + 1,
            button->y + 1, true, true, 1);
      CHECK(media->controls.press_target == 0);
      CHECK(!menu_media_controls_action(media, MENU_ACTION_UP, 2));
      CHECK(!menu_media_controls_action(media, MENU_ACTION_DOWN, 2));
      CHECK(!menu_media_controls_action(media, MENU_ACTION_LEFT, 2));
      CHECK(!menu_media_controls_action(media, MENU_ACTION_RIGHT, 2));
      gfx_media_controls_release(&media->controls, button->x + 1,
            button->y + 1, 2);
      CHECK(media->controls.row_focus == (focused != 0));
   }
   CHECK(opened == 0 && !player.seeks && !player.pauses);
   media->controls.focus = 2;
   CHECK(menu_media_controls_action(media, MENU_ACTION_OK, 3));
   CHECK(opened == 1);
   target.document_page = gfx_thumbnail_document_step;
   CHECK(gfx_media_page_directions(0, 1, false) == 0);
   CHECK(gfx_media_page_directions(0, 2, true) == 0);
   CHECK(gfx_media_page_directions(0, 3, true) == 2);
   CHECK(gfx_media_page_directions(2, 4, true) == 1);
   CHECK(gfx_media_page_directions(2, 3, false) == 1);
   target.directions = gfx_media_page_directions(1, 3, false);
   CHECK(target.directions == 3);
   target.shaders = NULL;
   media->fullscreen = true;
   CHECK(gfx_media_controls_update(&media->controls, &target, 640, 480, 4));
   CHECK(media->controls.layout.button_count == 4);
   media->controls.row_focus = false;
   media->controls.focus = 0;
   CHECK(menu_media_controls_action(media,MENU_ACTION_RIGHT,5) && pdf_page == 1);
   CHECK(menu_media_controls_action(media,MENU_ACTION_DOWN,6));
   CHECK(menu_media_controls_action(media,MENU_ACTION_RIGHT,7) && pdf_page == 1);
   CHECK(menu_media_controls_action(media,MENU_ACTION_OK,8) && media->controls.image_zoom == 1);
   CHECK(menu_media_controls_action(media,MENU_ACTION_LEFT,9));
   CHECK(menu_media_controls_action(media,MENU_ACTION_OK,10) && media->controls.image_zoom == 0);
   CHECK(menu_media_controls_action(media,MENU_ACTION_UP,11));
   CHECK(menu_media_controls_action(media,MENU_ACTION_LEFT,12) && pdf_page == 0);
   target.directions = gfx_media_page_directions(0, 3, false);
   CHECK(gfx_media_controls_update(&media->controls, &target, 640, 480, 12));
   media->controls.row_focus = true;
   media->controls.focus = 1;
   CHECK(menu_media_controls_action(media,MENU_ACTION_RIGHT,12));
   CHECK(media->controls.focus == 3);
   target.directions = 3;
   target.chapter = gfx_thumbnail_document_chapter;
   CHECK(gfx_media_controls_update(&media->controls, &target, 640, 480, 13));
   CHECK(media->controls.layout.button_count == 6);
   media->controls.row_focus = true;
   media->controls.focus = 3;
   CHECK(menu_media_controls_action(media,MENU_ACTION_OK,14) && pdf_page == 1);
   media->controls.focus = 2;
   CHECK(menu_media_controls_action(media,MENU_ACTION_OK,15) && pdf_page == 0);
   media->controls.focus = 5;
   CHECK(menu_media_controls_action(media,MENU_ACTION_OK,16) && pdf_page == 2);
   media->controls.focus = 4;
   CHECK(menu_media_controls_action(media,MENU_ACTION_OK,17) && pdf_page == 0);
   /* The same pointer gesture pans a page or still image. At a limit,
    * reversing direction must move immediately. A release over the
    * toolbar must not activate its button. */
   for (focused = 0; focused < 2; focused++)
   {
      int bx, by;
      target.document_page = focused ? gfx_thumbnail_document_step : NULL;
      target.chapter = NULL;
      target.image_dims = VIDEO_SCALE_PACK(640, 480);
      CHECK(gfx_media_controls_update(&media->controls, &target, 640, 480, 18));
      media->controls.image_zoom = 2;
      gfx_media_controls_pointer(&media->controls, 20, 20, false, true, 19);
      gfx_media_controls_pointer(&media->controls, 20, 20, true, true, 20);
      gfx_media_controls_pointer(&media->controls, 600, 400, true, true, 21);
      CHECK(media->controls.pan_x == 1 && media->controls.pan_y == 1);
      gfx_media_controls_pointer(&media->controls, 440, 280, true, true, 22);
      CHECK(media->controls.pan_x == 0.5f && media->controls.pan_y == 0.5f);
      bx = media->controls.layout.buttons[0].x + 1;
      by = media->controls.layout.buttons[0].y + 1;
      CHECK(menu_media_controls_release(media, bx, by, 23));
      CHECK(media->controls.image_zoom == 2 && !media->controls.pan_capture);
      CHECK(media->controls.pan_x == 0.5f && media->controls.pan_y == 0.5f);
      gfx_media_controls_pointer(&media->controls, 200, 200, false, true, 24);
      gfx_media_controls_pointer(&media->controls, 200, 200, true, true, 25);
      gfx_media_controls_pointer(&media->controls, 201, 202, true, true, 26);
      CHECK(media->controls.pan_x > 0.50f && media->controls.pan_x < 0.51f);
      CHECK(media->controls.pan_y > 0.50f && media->controls.pan_y < 0.51f);
      gfx_media_controls_pointer(&media->controls, 0, 0, false, true, 27);
      CHECK(menu_media_controls_release(media, 200, 200, 28));
      CHECK(media->controls.pan_x > 0.50f && media->controls.pan_y > 0.50f);
      media->controls.pan_x = media->controls.pan_y = 0;
   }
   {
      menu_list_t lists = {0};
      struct menu_row pdfs[2] = {{0}};
      menu_rows_t files = {0};
      menu_rows_t *selection[1];
      selection[0] = &files;
      pdfs[0].path = "first.pdf";
      pdfs[1].path = "second.pdf";
      pdfs[0].type = pdfs[1].type = FILE_TYPE_IMAGEVIEWER;
      files.list = pdfs;
      files.size = 2;
      lists.selection_buf = selection;
      lists.selection_buf_size = 1;
      test_menu.entries.list = &lists;
      test_menu.selection_ptr = 0;
      /* Initial Down focuses the PDF toolbar. Each repeat belongs to
       * the browser, even with focus still on a toolbar button. */
      media->controls.row_focus = false;
      test_menu.scroll.steps = 0;
      CHECK(menu_media_controls_action(media, MENU_ACTION_DOWN, 30));
      CHECK(media->controls.row_focus);
      test_menu.scroll.steps = 4;
      CHECK(!menu_media_controls_action(media, MENU_ACTION_DOWN, 31));
      CHECK(test_menu.scroll.steps == 1 && !media->controls.row_focus);
      CHECK(menu_media_step_viewer(media, &test_menu, MENU_ACTION_DOWN, false));
      CHECK(test_menu.selection_ptr == 1);
      test_menu.scroll.steps = 4;
      CHECK(!menu_media_controls_action(media, MENU_ACTION_UP, 32));
      CHECK(menu_media_step_viewer(media, &test_menu, MENU_ACTION_UP, false));
      CHECK(test_menu.selection_ptr == 0);
      test_menu.scroll.steps = 0;
      test_menu.entries.list = NULL;
   }
   free(media);
}

static bool thumbnail_shader_draw(void *data, uintptr_t texture,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
   (void)data; (void)texture; (void)source_dims;
   (void)video_dims; (void)pos; (void)dims;
   return false;
}

static void still_thumbnail_navigation(void)
{
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   gfx_thumbnail_t *primary = (gfx_thumbnail_t*)calloc(1, sizeof(*primary));
   gfx_thumbnail_t *secondary = (gfx_thumbnail_t*)calloc(1, sizeof(*secondary));
   static gfx_display_ctx_driver_t context;
   unsigned i, side;
   const enum menu_action actions[] = {
      MENU_ACTION_SCAN, MENU_ACTION_INFO,
      MENU_ACTION_UP, MENU_ACTION_DOWN, MENU_ACTION_LEFT,
      MENU_ACTION_RIGHT, MENU_ACTION_OK, MENU_ACTION_CANCEL
   };
   CHECK(media && primary && secondary);
   if (!media || !primary || !secondary)
      goto cleanup;
   /* MaterialUI renders its first frame with the viewer hidden and
    * neither thumbnail set. Other layouts may supply just one. */
   menu_media_controls_thumbnail(media, NULL, NULL, false, 640, 480, NULL, 0);
   menu_media_controls_thumbnail(media, primary, NULL, false, 640, 480, NULL, 0);
   menu_media_controls_thumbnail(media, NULL, secondary, false, 640, 480, NULL, 0);
   CHECK(!media->fullscreen && !media->controls.target.user);
   context.media_shader_draw = thumbnail_shader_draw;
   test_display.dispctx = &context;
   static_thumbnail_navigation = true;
   for (side = 0; side < 2; side++)
   {
      gfx_thumbnail_t *image = side ? secondary : primary;
      retro_atomic_store_release_int(&primary->status, GFX_THUMBNAIL_STATUS_UNKNOWN);
      retro_atomic_store_release_int(&secondary->status, GFX_THUMBNAIL_STATUS_UNKNOWN);
      retro_atomic_store_release_int(&image->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      image->texture = 1;
      image->dims = VIDEO_SCALE_PACK(320, 240);
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 1);
      CHECK(!media->controls.target.user);
      CHECK(!media->controls.layout.button_count);
      for (i = 0; i < sizeof(actions) / sizeof(actions[0]); i++)
         CHECK(!menu_media_controls_action(media, actions[i], 2));
      menu_media_controls_thumbnail(media, primary, secondary, false,
            640, 480, NULL, 3);
      CHECK(!media->controls.target.user);
   }
   menu_media_controls_cancel(media);
cleanup:
   test_display.dispctx = NULL;
   static_thumbnail_navigation = false;
   free(primary);
   free(secondary);
   free(media);
}

/* A picture shown as itself has a Shaders toolbar that takes nothing
 * from its viewer but a confirm on it and the clicks that land on it. */
/* The menu toggle on a movie: into its shader options where the driver
 * draws media through the shader, and back from any page it opened. */
static void movie_toggle(void)
{
   static gfx_display_ctx_driver_t context;
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   gfx_media_target_t target;
   fake_player_t player;
   menu_list_t lists;
   menu_rows_t *stack[1];
   unsigned opened = settings_opened;
   memset(&target, 0, sizeof(target));
   memset(&player, 0, sizeof(player));
   memset(&lists, 0, sizeof(lists));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(media && stack[0]);
   if (!media || !stack[0])
      goto cleanup;
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   test_menu.entries.list = &lists;
   CHECK(menu_rows_append(stack[0], "/shows", "", FILE_TYPE_DIRECTORY, 0, 0));
   player.available = true;
   media->settings_hide = settings_hide;
   media->settings_show = settings_show;
   media->settings_user = &test_menu;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   /* no shader draw: the toggle is left to dismiss the viewer */
   test_display.dispctx = NULL;
   menu_media_controls_update(media, &target, 640, 480, NULL, 1);
   CHECK(!menu_media_controls_toggle_shaders(media));
   CHECK(settings_opened == opened && !media->settings_open);
   context.media_shader_draw = thumbnail_shader_draw;
   test_display.dispctx = &context;
   menu_media_controls_update(media, &target, 640, 480, NULL, 2);
   CHECK(menu_media_controls_toggle_shaders(media));
   CHECK(settings_opened == ++opened && media->settings_open);
   CHECK(!player.pauses && !player.seeks);
   CHECK(menu_rows_append(stack[0], "/shaders", "", 0, 0, 0));
   CHECK(menu_rows_append(stack[0], "/presets", "", 0, 0, 0));
   CHECK(menu_media_controls_preset_applied(media));
   CHECK(stack[0]->size == 1 && settings_opened == opened);
   test_menu.flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   /* and from the page its Settings button opened */
   media->settings_open = false;
   menu_media_controls_update(media, &target, 640, 480, NULL, 3);
   media->controls.row_focus = true;
   media->controls.focus = 6;
   CHECK(gfx_media_controls_action(&media->controls, GFX_MEDIA_ACTIVATE, 4));
   CHECK(settings_opened == ++opened && media->settings_open);
   CHECK(menu_rows_append(stack[0], "/settings", "", 0, 0, 0));
   CHECK(!menu_media_controls_preset_applied(media));
   CHECK(menu_media_controls_toggle_shaders(media));
   CHECK(stack[0]->size == 1 && settings_opened == opened);
   test_menu.flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
   media->settings_open = false;
   menu_media_controls_cancel(media);
cleanup:
   test_display.dispctx = NULL;
   test_menu.entries.list = NULL;
   if (stack[0])
      menu_rows_deinitialize(stack[0]);
   free(stack[0]);
   free(media);
}

static void picture_shaders(void)
{
   static gfx_thumbnail_path_data_t paths;
   static gfx_display_ctx_driver_t context;
   menu_media_controls_t *media = (menu_media_controls_t*)calloc(1, sizeof(*media));
   gfx_thumbnail_t *primary = (gfx_thumbnail_t*)calloc(1, sizeof(*primary));
   gfx_thumbnail_t *secondary = (gfx_thumbnail_t*)calloc(1, sizeof(*secondary));
   menu_list_t lists;
   menu_rows_t *stack[1], *selection[1];
   gfx_media_rect_t button;
   unsigned i, side, opened = settings_opened;
   const enum menu_action viewer_keys[] = {
      MENU_ACTION_SCAN, MENU_ACTION_INFO,
      MENU_ACTION_SCROLL_UP, MENU_ACTION_SCROLL_DOWN,
      MENU_ACTION_UP, MENU_ACTION_DOWN, MENU_ACTION_LEFT,
      MENU_ACTION_RIGHT, MENU_ACTION_OK, MENU_ACTION_CANCEL
   };
   memset(&lists, 0, sizeof(lists));
   stack[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   selection[0] = (menu_rows_t*)calloc(1, sizeof(menu_rows_t));
   CHECK(media && primary && secondary && stack[0] && selection[0]);
   if (!media || !primary || !secondary || !stack[0] || !selection[0])
      goto cleanup;
   lists.menu_stack = stack; lists.menu_stack_size = 1;
   lists.selection_buf = selection; lists.selection_buf_size = 1;
   test_menu.entries.list = &lists;
   test_menu.selection_ptr = 0;
   CHECK(menu_rows_append(stack[0], "/pictures", "", FILE_TYPE_DIRECTORY, 0, 0));
   CHECK(menu_rows_append(selection[0], "a.png", "", FILE_TYPE_IMAGEVIEWER, 0, 0));
   snprintf(paths.content_path, sizeof(paths.content_path), "/pictures/a.png");
   test_menu.thumbnail_path_data = &paths;
   context.media_shader_draw = thumbnail_shader_draw;
   test_display.dispctx = &context;
   test_settings.uints.media_player_controls_timeout = 3;
   static_thumbnail_navigation = true;
   media->settings_hide = settings_hide;
   media->settings_show = settings_show;
   media->settings_user = &test_menu;
   for (side = 0; side < 2; side++)
   {
      gfx_thumbnail_t *picture = side ? secondary : primary;
      gfx_thumbnail_t *other = side ? primary : secondary;
      retro_atomic_store_release_int(&picture->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      retro_atomic_store_release_int(&other->status, GFX_THUMBNAIL_STATUS_UNKNOWN);
      picture->texture = 1;
      picture->dims = VIDEO_SCALE_PACK(320, 240);
      /* Artwork for an entry: no target, whatever the driver draws */
      picture_file = other;
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 1000000);
      CHECK(!media->controls.target.user);
      CHECK(!menu_media_controls_toggle_shaders(media));
      /* The picture itself */
      picture_file = picture;
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 1000000);
      CHECK(media->controls.target.user == picture);
      CHECK(media->controls.target.image);
      CHECK(media->controls.layout.button_count == 4);
      CHECK(media->controls.visible);
      media->settings_open = true;
      CHECK(!menu_media_controls_action(media, MENU_ACTION_SEARCH, 1000001));
      CHECK(!picture->spread);
      media->settings_open = false;
      media->controls.row_focus = true;
      CHECK(menu_media_controls_action(media, MENU_ACTION_SEARCH, 1000001));
      CHECK(picture->spread && !media->controls.row_focus);
      CHECK(menu_media_controls_action(media, MENU_ACTION_SEARCH, 1000001));
      CHECK(!picture->spread);
      for (i = 0; i < sizeof(viewer_keys) / sizeof(viewer_keys[0]); i++)
         CHECK(!menu_media_controls_action(media, viewer_keys[i], 1000001));
      CHECK(settings_opened == opened);
      /* A click off the toolbar is the viewer's, one on Shaders is not */
      button = media->controls.layout.buttons[3];
      CHECK(!menu_media_controls_release(media, 320, 100, 1000002));
      gfx_media_controls_pointer(&media->controls, 0, 0, false, true, 1000003);
      gfx_media_controls_pointer(&media->controls, button.x + 1, button.y + 1,
            true, true, 1000004);
      CHECK(menu_media_controls_release(media, button.x + 1, button.y + 1,
               1000005));
      CHECK(settings_opened == ++opened && media->settings_open);
      media->settings_open = false;
      /* The toolbar goes with the status bars and stays away from one
       * picture to the next */
      media->statusbars_active = false;
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 2000000);
      CHECK(media->controls.visible);
      /* A stationary mouse must outlast the three-second auto-hide. */
      {
         menu_input_pointer_t mouse;
         memset(&mouse, 0, sizeof(mouse));
         mouse.type = MENU_POINTER_MOUSE;
         button = media->controls.layout.buttons[2];
         mouse.pos = VIDEO_POS_PACK(button.x + button.w / 2, button.y + button.h / 2);
         menu_media_controls_thumbnail(media, primary, secondary, true,
               640, 480, &mouse, 2100000);
         CHECK(!media->controls.mouse_tip);
         menu_media_controls_thumbnail(media, primary, secondary, true,
               640, 480, &mouse, 2500000);
         CHECK(media->controls.mouse_tip);
         menu_media_controls_thumbnail(media, primary, secondary, true,
               640, 480, &mouse, 5500000);
         menu_media_controls_frame(media, false);
         CHECK(menu_media_view(media)->visible && menu_media_view(media)->mouse_tip && menu_media_view(media)->hover == 2);
         CHECK(menu_media_tip_label(menu_media_view(media), 2) == MENU_ENUM_LABEL_VALUE_MEDIA_MULTI_VIEW);
         mouse.pos = VIDEO_POS_PACK(0, 0);
         menu_media_controls_thumbnail(media, primary, secondary, true,
               640, 480, &mouse, 5500001);
         CHECK(!media->controls.mouse_tip);
      }
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 9000000);
      CHECK(!media->controls.visible);
      picture->texture = 2;
      picture->file_hash = 2;
      menu_media_controls_action(media, MENU_ACTION_DOWN, 9000001);
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 9000002);
      CHECK(media->controls.target.identity == (const void*)2);
      CHECK(!media->controls.visible);
      /* The menu toggle's way in, toolbar on screen or not, and its
       * way back from any page under the shader options */
      CHECK(menu_media_controls_toggle_shaders(media));
      CHECK(settings_opened == ++opened && media->settings_open);
      CHECK(!menu_media_controls_toggle_shaders(media));
      CHECK(menu_rows_append(stack[0], "/shaders", "", 0, 0, 0));
      CHECK(menu_rows_append(stack[0], "/parameters", "", 0, 0, 0));
      CHECK(menu_media_controls_toggle_shaders(media));
      CHECK(stack[0]->size == 1 && settings_opened == opened);
      CHECK(test_menu.flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH);
      test_menu.flags &= ~MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      menu_media_controls_settings_iterate(media);
      CHECK(media->settings_returning);
      /* A restored picture can be ready without a shader toolbar. */
      context.media_shader_draw = NULL;
      retro_atomic_store_release_int(&picture->status, GFX_THUMBNAIL_STATUS_UNKNOWN);
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 6000002);
      CHECK(media->settings_returning);
      retro_atomic_store_release_int(&picture->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
      menu_media_controls_thumbnail(media, primary, secondary, true,
            640, 480, NULL, 6000003);
      CHECK(!menu_media_controls_settings_active(media));
      CHECK(media->controls.target.image && media->controls.layout.button_count == 3);
      CHECK(!menu_media_controls_toggle_shaders(media));
      context.media_shader_draw = thumbnail_shader_draw;
      menu_media_controls_thumbnail(media, primary, secondary, false,
            640, 480, NULL, 6000004);
      CHECK(!media->controls.target.user);
   }
   menu_media_controls_cancel(media);
cleanup:
   picture_file = NULL;
   static_thumbnail_navigation = false;
   test_display.dispctx = NULL;
   test_menu.thumbnail_path_data = NULL;
   test_menu.entries.list = NULL;
   if (stack[0])
      menu_rows_deinitialize(stack[0]);
   if (selection[0])
      menu_rows_deinitialize(selection[0]);
   free(stack[0]);
   free(selection[0]);
   free(primary);
   free(secondary);
   free(media);
}

static void statusbars(void)
{
   menu_media_controls_t *m = (menu_media_controls_t*)calloc(1, sizeof(*m));
   menu_input_pointer_t pointer;
   gfx_media_target_t target;
   fake_player_t player;
   unsigned kind;
   CHECK(m != NULL);
   if (!m) return;
   memset(&pointer, 0, sizeof(pointer));
   memset(&target, 0, sizeof(target));
   /* A still picture has no transport target, but does have status bars. */
   m->fullscreen = true;
   test_settings.uints.media_player_statusbars = 0;
   menu_media_controls_update(m, &target, 640, 480, NULL, 100);
   CHECK(!m->controls.statusbars_hidden);
   CHECK(!menu_media_controls_update(m, &target, 640, 480, NULL, 3000099));
   CHECK(menu_media_controls_update(m, &target, 640, 480, NULL, 3000100));
   menu_media_controls_frame(m, false);
   CHECK(menu_media_view(m)->statusbars_hidden && !menu_media_view(m)->visible);
   /* Image navigation must not wake hidden bars, with or without a
    * shader toolbar target. These keys still belong to file navigation. */
   for (kind = 0; kind < 2; kind++)
   {
      static const enum menu_action directions[] = {
         MENU_ACTION_UP, MENU_ACTION_DOWN, MENU_ACTION_LEFT, MENU_ACTION_RIGHT
      };
      unsigned dir;
      for (dir = 0; dir < sizeof(directions) / sizeof(directions[0]); dir++)
      {
         m->controls.target.user = kind ? m : NULL;
         m->controls.target.image = kind != 0;
         CHECK(!menu_media_controls_action(m, directions[dir], 4000000));
         menu_media_controls_update(m, &target, 640, 480, NULL, 4000000);
         CHECK(m->controls.statusbars_hidden);
         CHECK(m->statusbars_activity == 100);
      }
   }
   /* Other input still wakes the bars. */
   menu_media_controls_action(m, MENU_ACTION_INFO, 4000000);
   CHECK(menu_media_controls_update(m, &target, 640, 480, NULL, 4000000));
   CHECK(!m->controls.statusbars_hidden);
   menu_media_controls_update(m, &target, 640, 480, NULL, 7000000);
   CHECK(m->controls.statusbars_hidden);
   test_settings.uints.media_player_statusbars = 1;
   menu_media_controls_update(m, &target, 640, 480, NULL, 8000000);
   CHECK(!m->controls.statusbars_hidden);
   menu_media_controls_update(m, &target, 640, 480, NULL, 80000000);
   CHECK(!m->controls.statusbars_hidden);
   test_settings.uints.media_player_statusbars = 2;
   menu_media_controls_update(m, &target, 640, 480, NULL, 80000001);
   CHECK(m->controls.statusbars_hidden);
   menu_media_controls_action(m, MENU_ACTION_UP, 80000002);
   menu_media_controls_update(m, &target, 640, 480, NULL, 80000002);
   CHECK(m->controls.statusbars_hidden);
   m->fullscreen = false;
   menu_media_controls_update(m, &target, 640, 480, NULL, 80000003);
   CHECK(!m->controls.statusbars_hidden);
   test_settings.uints.media_player_statusbars = 0;
   m->fullscreen = true;
   pointer.type = MENU_POINTER_MOUSE;
   pointer.pos = VIDEO_POS_PACK(100, 100);
   menu_media_controls_update(m, &target, 640, 480, &pointer, 90000000);
   menu_media_controls_update(m, &target, 640, 480, &pointer, 93000000);
   CHECK(m->controls.statusbars_hidden); /* stationary mouse is idle */
   pointer.pos = VIDEO_POS_PACK(101, 100);
   menu_media_controls_update(m, &target, 640, 480, &pointer, 93000001);
   CHECK(!m->controls.statusbars_hidden);
   menu_media_controls_cancel(m);
   CHECK(!m->statusbars_active);
   /* The first PDF page arrives after the original idle deadline. */
   m->fullscreen = true;
   memset(&target, 0, sizeof(target));
   menu_media_controls_update(m, &target, 640, 480, NULL, 94000000);
   memset(&player, 0, sizeof(player));
   player.available = true;
   target.user = &player;
   target.identity = &player;
   target.image = true;
   target.state = fake_state;
   menu_media_controls_update(m, &target, 640, 480, NULL, 98000000);
   CHECK(!m->controls.statusbars_hidden);
   menu_media_controls_update(m, &target, 640, 480, NULL, 100999999);
   CHECK(!m->controls.statusbars_hidden);
   menu_media_controls_update(m, &target, 640, 480, NULL, 101000000);
   CHECK(m->controls.statusbars_hidden);
   menu_media_controls_cancel(m);
   memset(&target, 0, sizeof(target));
   /* The old picture stays on screen across a gap in input targets. */
   m->controls.target.user = &player;
   m->controls.target.image = true;
   m->controls.visible = true;
   m->controls.layout.button_count = 4;
   gfx_media_controls_publish(&m->controls, &m->mailbox);
   menu_media_controls_frame(m, false);
   {
      const gfx_media_view_t *held = menu_media_view(m);
      CHECK(held == &m->mailbox.views[gfx_media_read_slot(&m->mailbox.slots)]);
      gfx_media_controls_publish(NULL, &m->mailbox);
      menu_media_controls_frame(m, true);
      CHECK(menu_media_view(m) == held);
      CHECK(held->image && held->visible && held->layout.button_count == 4);
   }
   m->controls.layout.button_count = 3;
   gfx_media_controls_publish(&m->controls, &m->mailbox);
   menu_media_controls_frame(m, false);
   CHECK(menu_media_view(m)->image && menu_media_view(m)->layout.button_count == 3);
   menu_media_controls_cancel(m);
   /* Movies and music use the same policy even while paused. */
   for (kind = 0; kind < 2; kind++)
   {
      memset(&player, 0, sizeof(player));
      player.available = player.state.seekable = player.state.paused = true;
      player.state.duration_us = 60000000;
      target.user = &player;
      target.identity = &player;
      target.state = fake_state;
      target.pause = fake_pause;
      target.seek = fake_seek;
      target.source_path = kind ? "music.flac" : "movie.mp4";
      m->fullscreen = true;
      menu_media_controls_update(m, &target, 640, 480, NULL, 100000000);
      CHECK(!m->controls.statusbars_hidden);
      menu_media_controls_update(m, &target, 640, 480, NULL, 103000000);
      CHECK(m->controls.statusbars_hidden && m->controls.visible);
      menu_media_controls_frame(m, false);
      CHECK(menu_media_view(m)->statusbars_hidden && menu_media_view(m)->playback.paused);
      /* Movie/music transport navigation keeps its normal wake behavior. */
      menu_media_controls_action(m, MENU_ACTION_RIGHT, 103000001);
      menu_media_controls_update(m, &target, 640, 480, NULL, 103000001);
      CHECK(!m->controls.statusbars_hidden);
      /* Drag away from Play and return before lifting. */
      pointer.type = kind ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
      pointer.flags = 0;
      menu_media_controls_update(m, &target, 640, 480, &pointer, 103000001);
      pointer.pos = VIDEO_POS_PACK(m->controls.layout.buttons[0].x + 1,
            m->controls.layout.buttons[0].y + 1);
      pointer.flags = MENU_INP_PTR_FLG_PRESSED;
      menu_media_controls_update(m, &target, 640, 480, &pointer, 103000002);
      CHECK(m->controls.press_target == 0);
      pointer.flags |= MENU_INP_PTR_FLG_DRAGGED;
      pointer.pos = VIDEO_POS_PACK(1, 1);
      menu_media_controls_update(m, &target, 640, 480, &pointer, 103000003);
      pointer.pos = VIDEO_POS_PACK(m->controls.layout.buttons[0].x + 1,
            m->controls.layout.buttons[0].y + 1);
      menu_media_controls_update(m, &target, 640, 480, &pointer, 103000004);
      menu_media_controls_release(m, VIDEO_POS_X(pointer.pos),
            VIDEO_POS_Y(pointer.pos), 103000005);
      CHECK(!player.pauses && player.state.paused);
      menu_media_controls_cancel(m);
   }
   free(m);
}

static void short_movie_time(void)
{
   static gfx_media_view_t view;
   char text[24];
   int center;
   view.visible = true;
   view.playback.duration_us = 583333;
   menu_media_controls_time(text, sizeof(text), 583333, 583333);
   CHECK(!strcmp(text, "0:00:00.583"));
   view.dragging = true;
   view.drag_us = 291666;
   CHECK(menu_media_tip(&view, text, sizeof(text), &center) == text);
   CHECK(!strcmp(text, "0:00:00.291"));
   view.dragging = false;
   view.mouse_tip = true;
   view.hover_us = 42000;
   CHECK(menu_media_tip(&view, text, sizeof(text), &center) == text);
   CHECK(!strcmp(text, "0:00:00.042"));
   menu_media_controls_time(text, sizeof(text), 583333, 1000000);
   CHECK(!strcmp(text, "0:00:00"));
   menu_media_controls_time(text, sizeof(text), 0, 0);
   CHECK(!strcmp(text, "0:00:00"));
}

/* Drive the actual widget canvas with pointer edges, including release
 * at (0,0), as reported by some touchscreens. */
static bool widget_latched, settings_redraw;
static struct { bool closing; unsigned *draft; } color_grid;
static retro_atomic_int_t widget_anchor;
static int overlay_canvas_bar(int h) { return MAX(18, h / 12); }
#include "../../../settings/widget_defaults.h"
#include "../../../gfx/gfx_widgets.h"
const gfx_volume_sample_t gfx_volume_samples[8] = { { "50%", 0.5f } };
bool menu_grid_open(unsigned *draft)
{
   color_grid.draft = draft;
   return true;
}
static void grid_input(struct menu_state *menu_st, enum menu_action action, unsigned dims)
{
   if (action == MENU_ACTION_OK)
      *color_grid.draft = 0x123456;
   color_grid.draft = NULL;
}
#include "../../../menu/menu_widget_placement.inc"

static void edit_pointer(int x, int y, bool down)
{
   int draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, down,
         VIDEO_POS_PACK(x,y), draft, 1234, false, false, false);
}

static void edit_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   CHECK(x >= 0 && y >= 0 && x + w <= 640 && y + h <= 480);
}

static void edit_label(void *ctx, unsigned dims, int x, int y,
      int size, const char *text, uint32_t color)
{
   CHECK(text && x >= 0 && x < 640 && y >= 0 && y < 480);
}

#include "../../../menu/menu_overlay_blend.h"

static uint16_t edit_rgb565(uint32_t color)
{
   return (uint16_t)(((color >> 8) & 0xf800) | ((color >> 5) & 0x7e0)
         | ((color >> 3) & 31));
}

static void edit_blend_row(void *ctx, unsigned dims, int x, int y,
      unsigned w, uint32_t color)
{
   CHECK(x >= 0 && y >= 0 && x+w <= 4 && y < 2);
   if (x >= 0 && y >= 0 && x+w <= 4 && y < 2)
      menu_overlay_blend((uint16_t*)ctx + 4*y + x, w, color, edit_rgb565);
}

static void edit_software_opacity(void)
{
   unsigned dims = VIDEO_SCALE_PACK(4, 2);
   uint16_t pixels[8] = {31,31,31,31,31,31,31,31};
   /* A half-red button over blue, clipped on three sides. */
   media_edit_fill(pixels, dims, NULL, edit_blend_row, -1, -1, 4, 4, 0x80ff0000);
   CHECK(pixels[0] == 0x800f && pixels[6] == 0x800f);
   CHECK(pixels[3] == 31 && pixels[7] == 31);
   media_edit_fill(pixels, dims, NULL, edit_blend_row, 0, 0, 4, 2, 0x00ff0000);
   CHECK(pixels[0] == 0x800f && pixels[7] == 31);
}

static void edit_bitmap_label(void *ctx, unsigned dims, int x, int y,
      int size, const char *text, uint32_t color)
{
   unsigned *count = (unsigned*)ctx;
   CHECK(size >= 11);
   (*count)++;
}

static void edit_bitmap_span(void *ctx, unsigned dims, int x, int y,
      unsigned w, uint32_t color)
{
   CHECK(x >= 0 && y >= 0 && x+w <= 320 && y < 240);
}

static void edit_icon_span(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   unsigned *edges = (unsigned*)ctx;
   CHECK((color & 0xffffffu) == 0xffffffu);
   if ((color >> 24) && (color >> 24) < 255)
      (*edges)++;
}

static void widget_action(enum menu_action action, int x, int y, bool down)
{
   test_menu.input_pointer_hw_state.pos = VIDEO_POS_PACK(x, y);
   test_menu.input_pointer_hw_state.flags = down ? MENU_INP_PTR_FLG_PRESS_SELECT : 0;
   widget_placement_input(&test_menu, action, VIDEO_SCALE_PACK(640, 480), 0);
}

#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
static void playback_pencil_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   const gfx_media_rect_t *r = (const gfx_media_rect_t*)ctx;
   CHECK(x >= r->x && y >= r->y && x + (int)w <= r->x + r->w
         && y + (int)h <= r->y + r->h);
   CHECK(color == 0xff00ffff);
}

static void playback_editor_rect(void *ctx, unsigned dims, int x, int y,
      unsigned w, unsigned h, uint32_t color)
{
   if (w == VIDEO_SCALE_W(dims) && h > VIDEO_SCALE_H(dims)/2)
      *(bool*)ctx = true;
}

static void playback_editor_shortcuts(void)
{
   static menu_media_controls_t media;
   fake_player_t player = {0};
   gfx_media_target_t target = {0};
   menu_input_pointer_t pointer = {0};
   gfx_media_rect_t *edit = &media.controls.layout.edit;
   unsigned i;
   player.available = player.state.seekable = true;
   player.state.duration_us = 100000000;
   target.user = &player;
   target.identity = &player;
   target.state = fake_state;
   target.pause = fake_pause;
   target.seek = fake_seek;
   media.fullscreen = true;
   for (i = 0; i < 2; i++)
   {
      int x, y;
      pointer.type = i ? MENU_POINTER_TOUCHSCREEN : MENU_POINTER_MOUSE;
      pointer.flags = 0;
      menu_media_controls_update(&media, &target, 640, 480, &pointer, 1000 + i * 10);
      CHECK(edit->w > 0 && edit->y > 0);
      menu_media_controls_frame(&media, false);
      CHECK(menu_media_view(&media)->layout.edit.w == edit->w);
      menu_media_draw_edit(menu_media_view(&media), edit, VIDEO_SCALE_PACK(640, 480),
            playback_pencil_rect);
      x = edit->x + edit->w / 2;
      y = edit->y + edit->h / 2;
      pointer.pos = VIDEO_POS_PACK(x, y);
      pointer.flags = MENU_INP_PTR_FLG_PRESSED;
      if (i)
         menu_media_controls_press(&media, x, y, 1010);
      menu_media_controls_update(&media, &target, 640, 480, &pointer, 1001 + i * 10);
      CHECK(menu_media_controls_release(&media, x, y, 1002 + i * 10));
      CHECK(menu_media_placement_active());
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(!menu_media_placement_active());
   }
   pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
   menu_media_controls_update(&media, &target, 640, 480, &pointer, 1030);
   menu_media_controls_release(&media, VIDEO_POS_X(pointer.pos), VIDEO_POS_Y(pointer.pos), 1031);
   CHECK(!menu_media_placement_active());
   CHECK(menu_media_controls_action(&media, MENU_ACTION_INFO, 1040));
   CHECK(menu_media_placement_active() && !player.pauses && !player.seeks);
   {
      bool covered = false;
      unsigned dims = VIDEO_SCALE_PACK(640, 480);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      CHECK(widget_placement_draw(&covered, dims, playback_editor_rect, edit_label, NULL));
      CHECK(!covered);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(menu_media_placement_open(NULL, NULL, 0, 0, 0) == 0);
      CHECK(widget_placement_draw(&covered, dims, playback_editor_rect, edit_label, NULL));
      CHECK(covered);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   }
   menu_media_controls_cancel(&media);
   menu_media_controls_free_extras(&media);
}
#endif

static void image_edits(void)
{
   static gfx_media_controls_t c;
   gfx_media_rect_t *r = c.layout.buttons;
   unsigned saved;
   c.layout.button_count = 2;
   r->x = 100;
   r->y = 400;
   r->w = 80;
   r->h = 30;
   test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   menu_image_placement_layout(&c, 640, 450);
   menu_image_placement_open();
   widget_action(MENU_ACTION_SCROLL_END, 0, 0, false);
   CHECK(image_values[9] == IMAGE_ROUNDED);
   widget_action(MENU_ACTION_NOOP, 500, 90, true);
   widget_action(MENU_ACTION_NOOP, 500, 90, false);
   CHECK(image_values[9] == IMAGE_SQUARE);
   test_menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   widget_action(MENU_ACTION_NOOP, 500, 90, true);
   widget_action(MENU_ACTION_NOOP, 500, 90, false);
   CHECK(image_values[9] == IMAGE_CIRCLE);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(image_values[9] == IMAGE_SQUARE);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   menu_image_placement_layout(&c, 640, 450);
   CHECK(r->x == 125 && r->w == 30 && c.layout.button_style[0] == (10 << 8));
   CHECK(!c.layout.button_style[1]);
   menu_image_placement_open();
   widget_action(MENU_ACTION_SCROLL_END, 0, 0, false);
   CHECK(!image_values[9]);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(test_settings.uints.ozone_image_layout[9] == IMAGE_CIRCLE);
   menu_image_placement_open();
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(!test_settings.uints.ozone_image_layout[9]);
   test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   r->x = 100;
   r->w = 80;
   menu_image_placement_layout(&c, 640, 450);
   menu_image_placement_open();
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
   widget_action(MENU_ACTION_LEFT, 0, 0, false);
   widget_action(MENU_ACTION_INFO, 0, 0, false);
   menu_image_placement_layout(&c, 640, 450);
   CHECK(r->w == 88 && r->x < 96 && c.layout.image_hidden_bars == 1);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(!test_settings.uints.ozone_image_layout[0] && !test_settings.uints.ozone_image_layout[8]);
   menu_image_placement_open();
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   widget_action(MENU_ACTION_NOOP, 110, 410, true);
   widget_action(MENU_ACTION_NOOP, 210, 310, true);
   widget_action(MENU_ACTION_NOOP, 210, 310, false);
   saved = image_values[0];
   CHECK(saved != 0);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(!image_values[0]);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_SCAN, 0, 0, false);
   widget_action(MENU_ACTION_SEARCH, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.uints.ozone_image_layout[0] == (saved | MEDIA_SLOT_HIDDEN));
   menu_image_placement_layout(&c, 640, 450);
   CHECK(!r->w && c.layout.image_hidden_bars == 2);
   menu_image_placement_open();
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(!test_settings.uints.ozone_image_layout[0] && !test_settings.uints.ozone_image_layout[8]);
   color_grid.closing = settings_redraw = false;
}

static void home_edits(void)
{
   menu_home_card_t cards[MENU_HOME_SHORTCUTS];
   unsigned i;
   memset(cards, 0, sizeof(cards));
   for (i = 0; i < MENU_HOME_SHORTCUTS; i++)
   {
      cards[i].label = i < 9 ? MENU_ENUM_LABEL_VALUE_SETTINGS_TAB : MSG_UNKNOWN;
      cards[i].visible = true;
   }
   test_menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   test_settings.uints.ozone_home_thumbnail_size = 100;
   test_settings.arrays.ozone_home_shortcuts[0] = '\0';
   menu_home_placement_open(cards, "0123456789k", 40, 40);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   widget_action(MENU_ACTION_NOOP, 41, 352, true);
   widget_action(MENU_ACTION_NOOP, 165, 352, true);
   widget_action(MENU_ACTION_NOOP, 165, 352, false);
   CHECK(!strcmp(home_order, "1203456789k") && widget_cursor == 1);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(!strcmp(home_order, "0123456789k"));
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   CHECK(!strcmp(home_order, "1203456789k"));
   widget_action(MENU_ACTION_NOOP, 280, 60, true);
   widget_action(MENU_ACTION_NOOP, 280, 60, false);
   CHECK(home_scale == 110 && test_settings.uints.ozone_home_thumbnail_size == 100);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(home_scale == 100);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   CHECK(home_scale == 110);
   CHECK(!menu_home_preview_detailed());
   widget_action(MENU_ACTION_NOOP, 480, 60, true);
   widget_action(MENU_ACTION_NOOP, 480, 60, false);
   CHECK(menu_home_preview_detailed() && !test_settings.bools.ozone_home_detailed_landscapes);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(!menu_home_preview_detailed());
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   CHECK(menu_home_preview_detailed());
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(!test_settings.arrays.ozone_home_shortcuts[0]);
   CHECK(test_settings.uints.ozone_home_thumbnail_size == 100);
   CHECK(!test_settings.bools.ozone_home_detailed_landscapes);
   menu_home_placement_open(cards, "0123456789k", 40, 40);
   widget_action(MENU_ACTION_SCAN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_SCAN, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   widget_action(MENU_ACTION_NOOP, 590, 12, true);
   widget_action(MENU_ACTION_NOOP, 590, 12, false);
   CHECK(!strcmp(test_settings.arrays.ozone_home_shortcuts, "1a23456789k"));
   menu_home_placement_open(cards, "0123456789k", 40, 40);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   widget_action(MENU_ACTION_LEFT, 0, 0, false);
   widget_action(MENU_ACTION_NOOP, 590, 12, true);
   widget_action(MENU_ACTION_NOOP, 590, 12, false);
   CHECK(test_settings.uints.ozone_home_thumbnail_size == 90);
   menu_home_placement_open(cards, "1203456789k", 40, 40);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   CHECK(menu_home_preview_detailed());
   widget_action(MENU_ACTION_NOOP, 590, 12, true);
   widget_action(MENU_ACTION_NOOP, 590, 12, false);
   CHECK(test_settings.bools.ozone_home_detailed_landscapes);
   menu_home_placement_open(cards, "1203456789k", 40, 40);
   CHECK(menu_home_preview_detailed());
   widget_action(MENU_ACTION_START, 0, 0, false);
   CHECK(!menu_home_preview_detailed());
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(test_settings.bools.ozone_home_detailed_landscapes);
   test_settings.bools.ozone_home_detailed_landscapes = false;
   /* Preview, cancel, then apply a shape after reordering the dock. */
   menu_home_placement_open(cards, "1203456789k", 40, 40);
   widget_action(MENU_ACTION_INFO, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   CHECK(home_view.shape_choice == MENU_HOME_ROUNDED && home_view.shapes == 4);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(!home_shapes && !home_view.shapes && home_view.shape_choice < 0);
   test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   test_menu.input_pointer_hw_state.pos = VIDEO_POS_PACK(165, 352);
   test_menu.input_pointer_hw_state.flags = MENU_INP_PTR_FLG_PRESS_CANCEL;
   widget_placement_input(&test_menu, MENU_ACTION_NOOP, VIDEO_SCALE_PACK(640, 480), 0);
   CHECK(home_view.focus == 2 && home_view.shape_choice == MENU_HOME_CIRCLE);
   widget_action(MENU_ACTION_NOOP, 320, 232, true);
   widget_action(MENU_ACTION_NOOP, 320, 232, false);
   CHECK(home_shapes == MENU_HOME_SQUARE && !test_settings.uints.ozone_home_button_shapes);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(!home_shapes);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   CHECK(home_shapes == MENU_HOME_SQUARE);
   test_menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   widget_action(MENU_ACTION_NOOP, 41, 352, true);
   widget_placement_input(&test_menu, MENU_ACTION_NOOP, VIDEO_SCALE_PACK(640, 480),
         MENU_INPUT_PRESS_TIME_LONG);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   CHECK(home_view.focus == 0 && home_view.shape_choice == MENU_HOME_CIRCLE);
   widget_action(MENU_ACTION_NOOP, 320, 184, true);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   CHECK(home_shapes == 6 && !strcmp(home_order, "1203456789k"));
   widget_action(MENU_ACTION_START, 0, 0, false);
   CHECK(!home_shapes);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   widget_action(MENU_ACTION_NOOP, 590, 12, true);
   widget_action(MENU_ACTION_NOOP, 590, 12, false);
   CHECK(test_settings.uints.ozone_home_button_shapes == 6);
   test_settings.uints.ozone_home_button_shapes = 0;
   color_grid.closing = false;
   settings_redraw = false;
}

static void widget_edits(void)
{
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   test_menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   test_settings.uints.widget_volume_position = 1;
   test_settings.uints.widget_volume_height = 80;
   menu_widget_placement_open(NULL, NULL, 0, 0, 0);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   widget_action(MENU_ACTION_NOOP, 620, 60, true);
   widget_action(MENU_ACTION_NOOP, 620, 450, true);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   CHECK(widget_cursor == 1 && (widget_history[1].style & 15) == 8);
   CHECK(widget_placement_draw(NULL, dims, edit_rect, edit_label, NULL));
   widget_action(MENU_ACTION_NOOP, 240, 15, true);
   widget_action(MENU_ACTION_NOOP, 400, 15, true);
   CHECK(widget_cursor == 0);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   widget_action(MENU_ACTION_NOOP, 400, 15, true);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   CHECK(widget_cursor == 1);
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(VOLUME_HEIGHT(retro_atomic_load_acquire_int(&widget_anchor)) == 80);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.uints.widget_volume_position == 8);
   test_settings.uints.widget_load_title_color = 0xabcdef;
   menu_load_placement_open(NULL, NULL, 0, 0, 0);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(widget_panel_rgb == 0x123456);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(widget_panel_rgb == 0xabcdef);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   CHECK(widget_panel_rgb == 0x123456);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(test_settings.uints.widget_load_title_color == 0xabcdef);
   {
      static video_frame_info_t panel;
      test_settings.uints.widget_playback_position = 3;
      test_settings.uints.widget_playback_color = 0x112233;
      menu_playback_placement_open(NULL, NULL, 0, 0, 0);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      CHECK(menu_widget_placement_preview(&panel) && panel.widget_playback_placing);
      CHECK(panel.widget_playback_position == 6 && panel.widget_playback_color == 0x112233);
      CHECK(!panel.widget_load_placing && !panel.video_st_flags);
      widget_action(MENU_ACTION_DOWN, 0, 0, false);
      for (i = 1; i <= 4; i++)
      {
         widget_action(MENU_ACTION_RIGHT, 0, 0, false);
         CHECK(menu_widget_placement_preview(&panel) && panel.widget_preview_sample == i % 4);
      }
      widget_action(MENU_ACTION_NOOP, 620, 450, true);
      widget_action(MENU_ACTION_NOOP, 620, 450, false);
      CHECK(menu_widget_placement_preview(&panel) && panel.widget_playback_position == 8);
      widget_action(MENU_ACTION_OK, 0, 0, false);
      CHECK(test_settings.uints.widget_playback_position == 8);
      menu_playback_placement_open(NULL, NULL, 0, 0, 0);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(test_settings.uints.widget_playback_position == 8);
      test_settings.uints.widget_status_position = 3;
      test_settings.uints.widget_stats_position = 1;
      menu_status_placement_open(NULL, NULL, 0, 0, 0);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      CHECK(menu_widget_placement_preview(&panel));
      CHECK(panel.widget_status_placing && !panel.widget_notification_placing);
      CHECK(panel.widget_status_position == 4 && !panel.fps_show && !panel.memory_show);
      widget_action(MENU_ACTION_DOWN, 0, 0, false);
      widget_action(MENU_ACTION_LEFT, 0, 0, false);
      CHECK(menu_widget_placement_preview(&panel) && panel.widget_preview_sample == 2);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      CHECK(menu_widget_placement_preview(&panel) && panel.widget_preview_sample == 0);
      widget_action(MENU_ACTION_OK, 0, 0, false);
      CHECK(test_settings.uints.widget_status_position == 4);
      menu_stats_placement_open(NULL, NULL, 0, 0, 0);
      widget_action(MENU_ACTION_LEFT, 0, 0, false);
      CHECK(menu_widget_placement_preview(&panel));
      CHECK(panel.widget_stats_placing && !panel.widget_shot_placing);
      CHECK(panel.widget_stats_position == 3);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(test_settings.uints.widget_stats_position == 1);
   }
   test_settings.uints.widget_tracker_position = 5;
   test_settings.uints.widget_tracker_score_color = 0xabcdef;
   test_settings.uints.widget_tracker_progress_color = 0x654321;
   menu_tracker_placement_open(NULL, NULL, 0, 0, 0);
   for (i = 0; i < 6; i++)
   {
      static video_frame_info_t tracker;
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      CHECK(menu_widget_placement_preview(&tracker));
      CHECK(tracker.widget_tracker_preview && !tracker.widget_unlock_preview);
      CHECK(tracker.widget_tracker_position == i);
      CHECK(tracker.widget_tracker_score_color == 0xabcdef);
      CHECK(tracker.widget_tracker_progress_color == 0x654321);
      CHECK(widget_placement_draw(NULL, dims, edit_rect, edit_label, NULL));
   }
   widget_action(MENU_ACTION_NOOP, 20, 60, true);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(test_settings.uints.widget_tracker_position == 5);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.uints.widget_tracker_position == 0);
   CHECK(test_settings.uints.widget_tracker_progress_color == 0x123456);
   CHECK(test_settings.uints.widget_tracker_score_color == 0xabcdef);
   test_settings.uints.cheevos_appearance_anchor = 0;
   test_settings.uints.widget_unlock_title_color = 0x112233;
   test_settings.uints.widget_unlock_name_color = 0x445566;
   menu_unlock_placement_open(NULL, NULL, 0, 0, 0);
   for (i = 0; i < 6; i++)
   {
      static video_frame_info_t frame;
      CHECK(menu_widget_placement_preview(&frame));
      CHECK(frame.widget_unlock_preview == i + 1);
      CHECK(frame.widget_unlock_title_color == 0x112233 && frame.widget_unlock_name_color == 0x445566);
      CHECK(widget_placement_draw(NULL, dims, edit_rect, edit_label, NULL));
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   }
   widget_action(MENU_ACTION_NOOP, 620, 465, true);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.uints.cheevos_appearance_anchor == 5);
   CHECK(test_settings.uints.widget_unlock_title_color == 0x112233);
   menu_unlock_placement_open(NULL, NULL, 0, 0, 0);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(test_settings.uints.widget_unlock_title_color == 0x112233);
   menu_unlock_placement_open(NULL, NULL, 0, 0, 0);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.uints.widget_unlock_title_color == 0x112233);
   CHECK(test_settings.uints.widget_unlock_name_color == 0x123456);
   test_settings.uints.widget_shot_position = 1;
   test_settings.uints.widget_shot_title_color = 0x334455;
   test_settings.uints.widget_shot_name_color = 0xffffff;
   menu_shot_placement_open(NULL, NULL, 0, 0, 0);
   widget_action(MENU_ACTION_LEFT, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   {
      static video_frame_info_t frame;
      CHECK(menu_widget_placement_preview(&frame) && frame.widget_shot_placing);
      CHECK(frame.widget_shot_position == 3 && frame.widget_shot_title_color == 0x334455);
      CHECK(frame.widget_shot_name_color == 0x123456);
      CHECK(test_settings.uints.widget_shot_name_color == 0xffffff);
   }
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.uints.widget_shot_name_color == 0x123456);
   CHECK(test_settings.uints.widget_shot_position == 3);
   menu_notification_placement_open(NULL, NULL, 0, 0, 0);
   CHECK(!widget_cursor && !widget_last);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   CHECK(!widget_cursor);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   menu_core_message_placement_open(NULL, NULL, 0, 0, 0);
   for (i = 0; i < 50; i++)
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   for (i = 0; i < 50; i++)
      widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(widget_cursor == widget_first && widget_last - widget_first == 31);
   widget_action(MENU_ACTION_LEFT, 0, 0, false);
   CHECK(widget_last == widget_cursor);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   test_menu.input_state.pointer.type = MENU_POINTER_DISABLED;
}

static void edit_timeline(void)
{
   gfx_media_rect_t bar, box, thumb, painted;
   int state, draft;
   unsigned style;
   int64_t now = 100000;
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   bar = media_demo.layout.timeline;
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_CANCEL, 640, 480, false,
         VIDEO_POS_PACK(bar.x + bar.w/2, bar.y + bar.h/2), draft, now, true, true, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK((state & MEDIA_EDIT_POPUP) && MEDIA_EDIT_SLOT(state) == MEDIA_SLOT_TIMELINE);
   box = media_popup_box(640, 480, 32, MEDIA_SLOT_TIMELINE);
   edit_pointer(0, 0, false);
   edit_pointer(box.x + 5, box.y + 48, true);
   edit_pointer(0, 0, false);
   CHECK(retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_SLIDER);
   box = media_slider_box(640, 480, 32);
   edit_pointer(box.x + 5, box.y + 144, true);
   edit_pointer(0, 0, false);
   CHECK(MEDIA_SHAPE(media_slider_style(0)) == MEDIA_SHAPE_CIRCLE);
   CHECK(test_settings.uints.media_control_appearance[MEDIA_SLOT_TIMELINE] == 0);
   widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK(MEDIA_ICON_STYLE(media_slider_style(state)) == MEDIA_TRACK_ROUNDED);
   CHECK(!MEDIA_ICON_STYLE(media_slider_style(0)));
   media_placement_draw(NULL, dims, edit_rect, edit_label, draft, NULL);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   edit_pointer(0, 0, false);
   style = media_slider_style(0);
   CHECK(MEDIA_ICON_STYLE(style) == MEDIA_TRACK_ROUNDED && MEDIA_SHAPE(style) == MEDIA_SHAPE_CIRCLE);
   CHECK(media_demo.layout.timeline_style == style);
   CHECK(!memcmp(&bar, &media_demo.layout.timeline, sizeof(bar)));
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(!MEDIA_ICON_STYLE(media_slider_style(0)));
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   CHECK(media_slider_style(0) == style);
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   edit_pointer(bar.x + bar.w/2, bar.y + bar.h/2, true);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, true,
         VIDEO_POS_PACK(bar.x + bar.w/2, bar.y + bar.h/2), draft,
         now + MENU_INPUT_PRESS_TIME_LONG, false, false, false);
   CHECK(retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_SLIDER);
   edit_pointer(0, 0, false);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(media_slider_style(0) == style);
   CHECK(media_edit_apply(&test_settings));
   CHECK(test_settings.uints.media_control_appearance[MEDIA_SLOT_TIMELINE] == style);
   painted = bar;
   CHECK(menu_media_track_rect(&painted, style) == bar.h/2);
   CHECK(menu_media_track_rect(&painted, MEDIA_TRACK_THIN << 14) == 0 && painted.h < bar.h);
   thumb.h = bar.h + 2;
   CHECK(menu_media_thumb_rect(&thumb, &bar, bar.w, style) == (bar.h+2)/2);
   CHECK(thumb.w == thumb.h && thumb.x + thumb.w == bar.x + bar.w);
   CHECK(menu_media_thumb_rect(&thumb, &bar, 0, style) > 0 && thumb.x == bar.x);
   test_settings.uints.media_control_appearance[MEDIA_SLOT_TIMELINE] = 0;
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   color_grid.closing = settings_redraw = false;
}

static void edit_context(void)
{
   gfx_media_rect_t source, popup;
   int state, draft;
   unsigned edges = 0, labels = 0;
   media_edit_icon(&edges, VIDEO_SCALE_PACK(640,480), edit_icon_span,
         0, 0, 54, MEDIA_ICON_PLAY, NULL);
   CHECK(edges > 0);
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   CHECK(widget_placement_draw(&labels, VIDEO_SCALE_PACK(320,240),
            edit_rect, edit_bitmap_label, edit_bitmap_span));
   CHECK(labels >= 17);
   CHECK(media_column_width(320, 16) * 6 >= 18 * 8);
   retro_atomic_store_release_int(&media_element(2)->appearance, 0x3512);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.buttons[2].w == media_demo.layout.buttons[2].h);
   CHECK(MEDIA_SHAPE(media_demo.layout.button_style[2]) == MEDIA_SHAPE_CIRCLE);
   source = media_demo.layout.buttons[2];
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_CANCEL, 640, 480, false,
         VIDEO_POS_PACK(source.x+1, source.y+1), draft, 1234, true, true, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK((state & MEDIA_EDIT_POPUP) && MEDIA_EDIT_SLOT(state) == 2);
   popup = media_popup_box(640, 480, 32, 2);
   media_placement_draw(NULL, VIDEO_SCALE_PACK(640,480), edit_rect, edit_label, draft, NULL);
   edit_pointer(0, 0, false);
   edit_pointer(popup.x+5, popup.y+40, true);
   edit_pointer(0, 0, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK(!(state & MEDIA_EDIT_POPUP) && MEDIA_EDIT_SLOT(state) == MEDIA_SLOT_SHORTCUT);
   CHECK(media_edit_binding(MEDIA_SLOT_SHORTCUT) == MEDIA_SLOT_FORWARD);
   CHECK(retro_atomic_load_acquire_int(&media_element(MEDIA_SLOT_SHORTCUT)->appearance) == 0x3512);
   CHECK(MEDIA_SHAPE(media_demo.layout.button_style[7]) == MEDIA_SHAPE_CIRCLE);
   source = media_demo.layout.buttons[7];
   /* The first mouse poll already sees the destination. */
   menu_media_placement_press(VIDEO_POS_PACK(source.x+3, source.y+3));
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, true,
         media_mouse_position(VIDEO_POS_PACK(45, 80), true), draft, 1234, true, false, false);
   CHECK(media_mouse_position(VIDEO_POS_PACK(45, 80), true) == VIDEO_POS_PACK(45, 80));
   CHECK(retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_DRAG);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, false,
         VIDEO_POS_PACK(45, 80), draft, 1234, true, false, false);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.buttons[7].x < 50 && media_demo.layout.buttons[7].y < 85);
   CHECK(media_demo.layout.buttons[7].w && !media_edit_get(MEDIA_SLOT_FORWARD));
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, false, 0, draft, 1234, true, false, true);
   CHECK(media_edit_get(MEDIA_SLOT_SHORTCUT) & MEDIA_SLOT_HIDDEN);
   edit_pointer(0, 0, false);
   CHECK(!media_demo.layout.buttons[7].w);
   edit_pointer(320, media_settings_y(&media_demo.layout, 480, 32, true)+112, true);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.buttons[7].w);
   CHECK(menu_media_placement_delete(true));
   CHECK(menu_media_placement_delete(false));
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(MEDIA_SLOT_SHORTCUT) & MEDIA_SLOT_HIDDEN);
   edit_pointer(320, media_settings_y(&media_demo.layout, 480, 32, true)+112, true);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.buttons[7].w);
   /* A held right button must not reopen the popup or cancel the editor.
    * Remove the copy via the menu, then cancel the whole draft. */
   source = media_demo.layout.buttons[7];
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_CANCEL, 640, 480, false,
         VIDEO_POS_PACK(source.x+1,source.y+1), draft, 1234, true, true, false);
   media_placement_input(MENU_ACTION_CANCEL, 640, 480, false,
         VIDEO_POS_PACK(0,0), draft, 1234, true, true, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK((state & MEDIA_EDIT_POPUP) && MEDIA_EDIT_SLOT(state) == MEDIA_SLOT_SHORTCUT);
   popup = media_popup_box(640, 480, 32, MEDIA_SLOT_SHORTCUT);
   edit_pointer(0, 0, false);
   edit_pointer(popup.x+5, popup.y+popup.h-5, true);
   edit_pointer(0, 0, false);
   CHECK(!media_demo.layout.buttons[7].w && media_demo.layout.buttons[2].w);
   /* Add on empty canvas. The popup shifts inward at the right edge,
    * but the shortcut belongs at the original pointer position. */
   media_placement_input(MENU_ACTION_CANCEL, 640, 480, false,
         VIDEO_POS_PACK(540, 90), draft, 1234, true, true, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK((state & MEDIA_EDIT_POPUP) && MEDIA_EDIT_SLOT(state) == MEDIA_SLOT_SHORTCUT_2);
   popup = media_popup_box(640, 480, 32, MEDIA_EDIT_SLOT(state));
   CHECK(popup.h == 32 && popup.x < 540);
   media_placement_draw(NULL, VIDEO_SCALE_PACK(640,480), edit_rect, edit_label, draft, NULL);
   edit_pointer(0, 0, false);
   edit_pointer(popup.x+5, popup.y+5, true);
   edit_pointer(0, 0, false);
   source = media_demo.layout.buttons[media_demo.layout.button_count+1];
   CHECK(source.w && abs(source.x+source.w/2-540) <= 1 && abs(source.y+source.h/2-90) <= 1);
   CHECK(MEDIA_EDIT_PROP(retro_atomic_load_acquire_int(&media_edit_view)) == MP_ACTION);
   edit_pointer(10, 15, true);
   CHECK(!test_settings.uints.media_control_layout[MEDIA_SLOT_SHORTCUT_2]);
   CHECK(!test_settings.uints.media_control_layout[MEDIA_SLOT_SHORTCUT]);
   CHECK(!menu_media_placement_delete(true));
}

static void edit_extra_controls(void)
{
   int i, first, last = MEDIA_SLOT_COUNT-1;
   unsigned index;
   gfx_media_rect_t button;
   memset(&test_settings, 0, sizeof(test_settings));
   test_settings.uints.media_control_style = 0x321;
   for (i = MEDIA_SLOT_SHORTCUT; i <= last; i++)
      test_settings.uints.media_control_layout[i] =
            (20u << 24) | (20u << 18) | (100u << 9) | (i == last ? 490u : 20u);
   test_settings.uints.media_control_shortcut[MEDIA_SHORTCUTS-1] = MEDIA_SLOT_FORWARD;
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   CHECK(media_edit_spare() == MEDIA_SLOT_COUNT);
   CHECK(media_demo.layout.shortcut_count == MEDIA_SHORTCUTS);
   index = GFX_MEDIA_COUNT(media_demo.layout)-1;
   CHECK(GFX_MEDIA_BINDING(media_demo.layout, index) == MEDIA_SLOT_FORWARD);
   media_demo.row_focus = true;
   media_demo.focus = index;
   media_demo_publish();
   CHECK(!(retro_atomic_load_acquire_int(&media_demo_view) & MEDIA_DEMO_HIDDEN));
   media_demo.row_focus = false;
   first = media_settings_y(&media_demo.layout, 480, 32, true);
   edit_pointer(250, first+144, true);
   edit_pointer(0, 0, false);
   button = media_demo.layout.buttons[index];
   /* Drag across the old 32-bit group boundary. The low slot sharing
    * the last slot's low five bits must remain stationary. */
   {
      int peer = MEDIA_SLOT_SHORTCUT;
      unsigned before = media_edit_get(peer);
      unsigned other = media_edit_get(last & 31);
      retro_atomic_store_release_int(&media_element(peer)->group, 1);
      retro_atomic_store_release_int(&media_element(last)->group, 1);
      edit_pointer(button.x+2, button.y+2, true);
      edit_pointer(button.x+2, button.y+22, true);
      edit_pointer(0, 0, false);
      CHECK(media_edit_get(peer) != before);
      CHECK(media_edit_get(last & 31) == other);
      CHECK(media_demo.layout.buttons[index].y > button.y);
   }
   CHECK(MEDIA_EDIT_SLOT(retro_atomic_load_acquire_int(&media_edit_view)) == last);
   retro_atomic_store_release_int(&media_edit_view, MEDIA_EDIT_ACTIVE | last | MEDIA_EDIT_PROPERTY(MP_COLOR));
   edit_pointer(420, first+80, true);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0x320);
   CHECK(media_demo.layout.button_style[0] == 0x321);
   CHECK(gfx_media_button_style(0x321, 0x5b0) == 0x4a1);
   /* R3 selects Shape, then touch and mouse advance the same value. */
   media_placement_input(MENU_ACTION_SCROLL_END, 640, 480, false, 0,
         retro_atomic_load_acquire_int(&widget_anchor), 1234, false, false, false);
   edit_pointer(0, 0, false);
   CHECK(MEDIA_EDIT_PROP(retro_atomic_load_acquire_int(&media_edit_view)) == MP_SHAPE);
   CHECK(media_demo.layout.button_style[index] == 0x1520);
   media_placement_input(MENU_ACTION_SCROLL_UP, 640, 480, false, 0,
         retro_atomic_load_acquire_int(&widget_anchor), 1234, false, false, false);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0x320);
   media_placement_input(MENU_ACTION_SCROLL_DOWN, 640, 480, false, 0,
         retro_atomic_load_acquire_int(&widget_anchor), 1234, false, false, false);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0x1520);
   edit_pointer(420, first+80, true);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0x2020);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, true,
         VIDEO_POS_PACK(420, first+80), retro_atomic_load_acquire_int(&widget_anchor),
         1234, true, false, false);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0x3a20);
   CHECK(media_demo.layout.buttons[index].w == media_demo.layout.buttons[index].h);
   CHECK(media_demo.layout.button_style[0] == 0x321);
   /* Move from Shape to Icon Style and cycle to Disc without losing Circle. */
   edit_pointer(420, first+48, true);
   edit_pointer(0, 0, false);
   CHECK(MEDIA_EDIT_PROP(retro_atomic_load_acquire_int(&media_edit_view)) == MP_ICON);
   edit_pointer(420, first+80, true);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0x7a20);
   edit_pointer(420, first+80, true);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0xba20);
   CHECK(media_demo.layout.button_style[0] == 0x321);
   edit_pointer(610, 15, true);
   CHECK(test_settings.uints.media_control_appearance[last] == 0xb001);
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.button_style[index] == 0xba20);
   button = media_demo.layout.buttons[index];
   media_placement_input(MENU_ACTION_NOOP, 640, 480, false,
         VIDEO_POS_PACK(button.x+2,button.y+2), retro_atomic_load_acquire_int(&widget_anchor),
         1234, true, true, false);
   CHECK(retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_POPUP);
   CHECK(MEDIA_EDIT_SLOT(retro_atomic_load_acquire_int(&media_edit_view)) == last);
   edit_pointer(0, 0, false);
   retro_atomic_store_release_int(&media_edit_view, MEDIA_EDIT_ACTIVE | last | MEDIA_EDIT_PROPERTY(MP_RESET));
   edit_pointer(420, first+80, true);
   edit_pointer(0, 0, false);
   CHECK(media_edit_spare() == last && !retro_atomic_load_acquire_int(&media_element(last)->appearance));
   edit_pointer(10, 15, true);
   CHECK(test_settings.uints.media_control_appearance[last] == 0xb001);
   memset(&test_settings, 0, sizeof(test_settings));
}

static void edit_dynamic_shortcuts(void)
{
   static menu_media_controls_t playback;
   gfx_media_view_t view;
   gfx_media_rect_t popup;
   int draft, state, i;
   int last = MEDIA_SLOT_COUNT + MEDIA_PAGE_SIZE;
   unsigned index, initial;
   memset(&test_settings, 0, sizeof(test_settings));
   for (i = MEDIA_SLOT_SHORTCUT; i < MEDIA_SLOT_COUNT; i++)
      test_settings.uints.media_control_layout[i] = (20u << 24) | (20u << 18) | (100u << 9) | 20u;
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   draft = retro_atomic_load_acquire_int(&widget_anchor);
   media_placement_input(MENU_ACTION_NOOP, 640, 480, false,
         VIDEO_POS_PACK(540,90), draft, 1234, true, true, false);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   CHECK((state & MEDIA_EDIT_POPUP) && MEDIA_EDIT_SLOT(state) == MEDIA_SLOT_COUNT);
   popup = media_popup_box(640, 480, 32, MEDIA_SLOT_COUNT);
   edit_pointer(0, 0, false);
   edit_pointer(popup.x+5, popup.y+5, true);
   edit_pointer(0, 0, false);
   initial = media_edit_get(MEDIA_SLOT_COUNT);
   CHECK(initial && media_demo.layout.shortcut_count == MEDIA_SHORTCUTS+1);
   state = retro_atomic_load_acquire_int(&media_edit_view);
   media_restore(draft, state, false);
   CHECK(!media_edit_get(MEDIA_SLOT_COUNT));
   media_restore(draft, state, true);
   CHECK(media_edit_get(MEDIA_SLOT_COUNT) == initial);
   CHECK(menu_media_placement_delete(true));
   CHECK(menu_media_placement_delete(false));
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(MEDIA_SLOT_COUNT) & MEDIA_SLOT_HIDDEN);
   media_restore(draft, state, false);
   CHECK(media_edit_get(MEDIA_SLOT_COUNT) == initial);
   CHECK(!media_ensure_slot(MEDIA_SLOT_LIMIT));
   CHECK(media_ensure_slot(last));
   retro_atomic_store_release_int(&media_element(last)->placement, initial);
   retro_atomic_store_release_int(&media_element(last)->binding, MEDIA_SLOT_FORWARD | (42 << 4));
   retro_atomic_store_release_int(&media_element(last)->appearance, 0x321);
   edit_pointer(610, 15, true);
   CHECK(test_settings.media_extra_count == MEDIA_PAGE_SIZE+1);
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   CHECK(media_demo.layout.shortcut_count == MEDIA_SHORTCUTS+MEDIA_PAGE_SIZE+1);
   index = GFX_MEDIA_COUNT(media_demo.layout)-1;
   CHECK(GFX_MEDIA_BINDING(media_demo.layout, index) == MEDIA_SLOT_FORWARD);
   CHECK(GFX_MEDIA_INTERVAL(media_demo.layout, index) == 42);
   CHECK(GFX_MEDIA_STYLE(media_demo.layout, index) == gfx_media_button_style(0, 0x321));
   {
      const gfx_media_rect_t *button = GFX_MEDIA_BUTTON(media_demo.layout, index);
      gfx_media_controls_pointer(&media_demo, button->x+2, button->y+2, false, true, 1234);
      CHECK(media_demo.hover == (int)index);
      media_demo.row_focus = true;
      media_demo.focus = index;
      demo_position = 10000000;
      CHECK(gfx_media_controls_action(&media_demo, GFX_MEDIA_ACTIVATE, 1234));
      CHECK(demo_position == 52000000);
      media_demo.row_focus = false;
   }
   gfx_media_controls_publish(&media_demo, &playback.mailbox);
   CHECK(gfx_media_controls_consume(&playback.mailbox, &view));
   CHECK(view.layout.extra && view.layout.extra != media_demo.layout.extra);
   retro_atomic_store_release_int(&media_element(last)->binding, MEDIA_SLOT_BACK);
   edit_pointer(0, 0, false);
   CHECK(GFX_MEDIA_BINDING(media_demo.layout, index) == MEDIA_SLOT_BACK);
   CHECK(GFX_MEDIA_BINDING(view.layout, index) == MEDIA_SLOT_FORWARD);
   CHECK(GFX_MEDIA_INTERVAL(view.layout, index) == 42);
   edit_pointer(10, 15, true);
   CHECK(test_settings.media_extra[MEDIA_PAGE_SIZE].binding == (MEDIA_SLOT_FORWARD | (42 << 4)));
   menu_media_controls_free_extras(&playback);
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   media_edit_reset();
   CHECK(media_edit_apply(&test_settings));
   CHECK(!test_settings.media_extra && !test_settings.media_extra_count);
   edit_pointer(0, 0, false);
   edit_pointer(10, 15, true);
   memset(&test_settings, 0, sizeof(test_settings));
}

static void edit_history(void)
{
   int first, i;
   unsigned moved;
   gfx_media_rect_t play;
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   edit_pointer(0, 0, false);
   first = media_settings_y(&media_demo.layout, 480, 32, true);
   play = media_demo.layout.buttons[0];
   edit_pointer(250, first+144, true);
   edit_pointer(0, 0, false);
   edit_pointer(play.x+4, play.y+4, true);
   edit_pointer(95, 90, true);
   edit_pointer(60, 80, true);
   edit_pointer(0, 0, false);
   moved = media_edit_get(0);
   CHECK(moved && media_cursor == 1);
   CHECK(!menu_media_placement_history(true, RETROK_z, false, false));
   CHECK(menu_media_placement_history(true, RETROK_z, true, false));
   edit_pointer(0, 0, false);
   CHECK(!media_edit_get(0) && media_cursor == 0);
   CHECK(menu_media_placement_history(false, RETROK_z, false, false));
   CHECK(menu_media_placement_history(true, RETROK_z, true, true));
   CHECK(menu_media_placement_history(false, RETROK_z, false, false));
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(0) == moved);
   CHECK(menu_media_placement_delete(true));
   CHECK(menu_media_placement_delete(false));
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(0) & MEDIA_SLOT_HIDDEN);
   edit_pointer(220, 15, true);
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(0) == moved);
   CHECK(menu_media_placement_history(true, RETROK_y, true, false));
   CHECK(menu_media_placement_history(false, RETROK_y, false, false));
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(0) & MEDIA_SLOT_HIDDEN);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(media_edit_get(0) == moved);
   edit_pointer(420, first+80, true);
   edit_pointer(0, 0, false);
   CHECK(media_edit_get(0) != moved && media_cursor == media_last);
   CHECK(!(retro_atomic_load_acquire_int(&media_history_actions) & 2));
   for (i = 0; i < MEDIA_HISTORY_SIZE+3; i++)
   {
      edit_pointer((i & 1) ? 220 : 420, first+80, true);
      edit_pointer(0, 0, false);
   }
   CHECK(media_first && media_last-media_first == MEDIA_HISTORY_SIZE-1);
   edit_pointer(10, 15, true);
   CHECK(!test_settings.uints.media_control_layout[0]);
   CHECK(!menu_media_placement_history(true, RETROK_z, true, false));
   menu_media_placement_open(NULL, NULL, 0, 0, 0);
   CHECK(!retro_atomic_load_acquire_int(&media_history_actions));
   edit_pointer(0, 0, false);
   edit_pointer(10, 15, true);
}

static void edit_layout(void)
{
   int pass;
   for (pass = 0; pass < 2; pass++)
   {
      gfx_media_rect_t play;
      int first;
      menu_media_placement_open(NULL, NULL, 0, 0, 0);
      edit_pointer(0, 0, false);
      first = media_settings_y(&media_demo.layout, 480, 32, true);
      play = media_demo.layout.buttons[0];
      edit_pointer(250, first+144, true);
      edit_pointer(0, 0, false);
      CHECK(retro_atomic_load_acquire_int(&media_edit_view) & MEDIA_EDIT_ACTIVE);
      edit_pointer(play.x+5, play.y+5, true);
      edit_pointer(45, 80, true);
      edit_pointer(0, 0, false);
      CHECK(media_edit_get(0) && !test_settings.uints.media_control_layout[0]);
      edit_pointer(420, first+80, true);
      edit_pointer(0, 0, false);
      CHECK(media_demo.layout.buttons[0].w > play.w);
      play = media_demo.layout.buttons[0];
      edit_pointer(play.x+play.w-1, play.y+play.h-1, true);
      edit_pointer(play.x+play.w+20, play.y+play.h+10, true);
      edit_pointer(0, 0, false);
      CHECK(media_demo.layout.buttons[0].w > play.w && media_demo.layout.buttons[0].h > play.h);
      edit_pointer(320, first+112, true);
      edit_pointer(0, 0, false);
      CHECK(!media_demo.layout.buttons[0].w);
      edit_pointer(320, first+112, true);
      edit_pointer(0, 0, false);
      CHECK(media_demo.layout.buttons[0].w > play.w);
      media_placement_draw(NULL, VIDEO_SCALE_PACK(640,480), edit_rect,
            edit_label, retro_atomic_load_acquire_int(&widget_anchor), NULL);
      edit_pointer(pass ? 610 : 10, 15, true);
      CHECK(!retro_atomic_load_acquire_int(&widget_anchor));
      CHECK(!!test_settings.uints.media_control_layout[0] == !!pass);
   }
   memset(&test_settings, 0, sizeof(test_settings));
}

int main(void)
{
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   playback_editor_shortcuts();
#endif
   edit_software_opacity();
   edit_timeline();
   edit_context();
   edit_extra_controls();
   edit_dynamic_shortcuts();
   media_edit_free();
   edit_history();
   image_edits();
   home_edits();
   test_settings.floats.ozone_grid_layout[MENU_LAYOUT_GAMES][0] = 2.0f;
   test_settings.floats.ozone_grid_layout[MENU_LAYOUT_GAMES][1] = 4.0f;
   test_settings.floats.ozone_grid_layout[MENU_LAYOUT_GAMES][2] = 1.0f;
   menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 0) == 2.25f);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 0) == 2.0f);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   widget_action(MENU_ACTION_LEFT, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 0.0f);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 1.0f);
   menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
   test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   menu_grid_placement_tiles(160, 80, 110, 100, 4, 8, 128);
   /* The divider is inactive until the width label is selected. */
   widget_action(MENU_ACTION_NOOP, 128, 200, true);
   widget_action(MENU_ACTION_NOOP, 224, 200, true);
   widget_action(MENU_ACTION_NOOP, 224, 200, false);
   widget_action(MENU_ACTION_NOOP, 470, 45, true);
   widget_action(MENU_ACTION_NOOP, 470, 45, false);
   CHECK(grid_focus == 2 && widget_cursor == 0);
   menu_media_placement_press(VIDEO_POS_PACK(125, 200));
   CHECK(media_mouse_position(VIDEO_POS_PACK(157, 200), true) == VIDEO_POS_PACK(125, 200));
   widget_action(MENU_ACTION_NOOP, 125, 200, true);
   widget_action(MENU_ACTION_NOOP, 126, 200, true);
   CHECK((int)(32 * (menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) + 1) + 0.5f) == 129);
   widget_action(MENU_ACTION_NOOP, 131, 200, true);
   CHECK((int)(32 * (menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) + 1) + 0.5f) == 134);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 1) == 4.0f);
   widget_action(MENU_ACTION_NOOP, 157, 200, true);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 4.0f);
   widget_action(MENU_ACTION_NOOP, 500, 10, true);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 6.0f);
   CHECK(test_settings.floats.ozone_grid_layout[MENU_LAYOUT_GAMES][2] == 1.0f);
   widget_action(MENU_ACTION_NOOP, 500, 10, false);
   CHECK(widget_cursor == 1);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 1.0f);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   menu_grid_placement_tiles(240, 80, 110, 100, 3, 6, 224);
   widget_action(MENU_ACTION_NOOP, 224, 200, true);
   widget_action(MENU_ACTION_NOOP, 0, 200, true);
   widget_action(MENU_ACTION_NOOP, 0, 200, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.floats.ozone_grid_layout[MENU_LAYOUT_GAMES][2] == 2.0f);
   menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.floats.ozone_grid_layout[MENU_LAYOUT_GAMES][2] == 2.2f);
   menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 2.2f);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   grid_placement_input(MENU_ACTION_NOOP, 640, 480, true, VIDEO_POS_PACK(470,45), 10000, false);
   widget_action(MENU_ACTION_NOOP, 470, 45, false);
   grid_placement_input(MENU_ACTION_NOOP, 640, 480, true, VIDEO_POS_PACK(470,45), 120000, false);
   widget_action(MENU_ACTION_NOOP, 470, 45, false);
   CHECK(menu_grid_placement_key(true, RETROK_2));
   CHECK(menu_grid_placement_key(true, RETROK_KP7));
   CHECK(menu_grid_placement_key(true, RETROK_RETURN));
   widget_action(MENU_ACTION_NOOP, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 4.4f);
   grid_placement_input(MENU_ACTION_CANCEL, 640, 480, false, VIDEO_POS_PACK(470,45), 300000, true);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 1.0f);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_GAMES, 2) == 4.4f);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   {
      int x = 266, y = 62, length = 108;
      unsigned saved, track;
      menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track);
      widget_action(MENU_ACTION_NOOP, 550, 45, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      CHECK(grid_slider_mode);
      /* Right click is normally Cancel. Over the slider it opens a
       * shape picker, and cancelling it leaves the draft unchanged. */
      grid_placement_input(MENU_ACTION_CANCEL, 640, 480, false,
            VIDEO_POS_PACK(320,62), 10000, true);
      CHECK(grid_shape_choice == MENU_HOME_CIRCLE);
      widget_action(MENU_ACTION_DOWN, 0, 0, false);
      CHECK(menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track) == MENU_HOME_ROUNDED);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(grid_shape_choice < 0 && !grid_slider && menu_grid_placement_active());
      widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
      widget_action(MENU_ACTION_UP, 0, 0, false);
      widget_action(MENU_ACTION_OK, 0, 0, false);
      CHECK(menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track) == MENU_HOME_SQUARE);
      CHECK(!test_settings.uints.ozone_grid_slider);
      widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
      CHECK(!grid_slider);
      test_menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      grid_placement_input(MENU_ACTION_NOOP, 640, 480, true, VIDEO_POS_PACK(320,62), 10000, false);
      grid_placement_input(MENU_ACTION_NOOP, 640, 480, true, VIDEO_POS_PACK(320,62),
            10001 + MENU_INPUT_PRESS_TIME_LONG, false);
      CHECK(grid_shape_choice == MENU_HOME_CIRCLE && !grid_slider_drag);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      /* A tap on Shape opens the picker. Its release cannot select a
       * row, and releasing the next touch with cleared coordinates works. */
      widget_action(MENU_ACTION_NOOP, 374, 465, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      CHECK(grid_shape_choice == MENU_HOME_CIRCLE);
      widget_action(MENU_ACTION_NOOP, 240, 184, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      CHECK(grid_shape_choice < 0 && grid_slider_shape(grid_slider) == MENU_HOME_ROUNDED);
      widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
      CHECK(!grid_slider);
      widget_action(MENU_ACTION_NOOP, 374, 465, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      widget_action(MENU_ACTION_NOOP, 400, 232, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      CHECK(!grid_slider && grid_track == MENU_HOME_SQUARE);
      widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
      CHECK(!grid_track);
      test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
      widget_action(MENU_ACTION_NOOP, 320, 62, true);
      widget_action(MENU_ACTION_NOOP, 400, 180, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track);
      CHECK(x == 346 && y == 180 && length == 108 && widget_cursor == 1);
      test_menu.input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      widget_action(MENU_ACTION_NOOP, 486, 180, true);
      widget_action(MENU_ACTION_NOOP, 540, 180, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track);
      CHECK(x == 346 && y == 180 && length == 162);
      CHECK(menu_grid_placement_key(true, RETROK_DELETE));
      menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track);
      CHECK(!length);
      widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
      menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track);
      CHECK(length == 162);
      widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
      widget_action(MENU_ACTION_UP, 0, 0, false);
      widget_action(MENU_ACTION_OK, 0, 0, false);
      widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      widget_action(MENU_ACTION_DOWN, 0, 0, false);
      CHECK(menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track) == MENU_HOME_SQUARE);
      CHECK(track == MENU_HOME_ROUNDED && !grid_track && length == 162);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(!grid_track);
      widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
      widget_action(MENU_ACTION_RIGHT, 0, 0, false);
      widget_action(MENU_ACTION_DOWN, 0, 0, false);
      widget_action(MENU_ACTION_OK, 0, 0, false);
      CHECK(grid_track == MENU_HOME_ROUNDED && !test_settings.uints.ozone_grid_slider_track);
      widget_action(MENU_ACTION_NOOP, 560, 15, true);
      CHECK(menu_grid_placement_active() && !test_settings.uints.ozone_grid_slider);
      widget_action(MENU_ACTION_NOOP, 560, 15, true);
      CHECK(menu_grid_placement_active());
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      CHECK(!menu_grid_placement_active());
      saved = test_settings.uints.ozone_grid_slider;
      CHECK(grid_slider_shape(saved) == MENU_HOME_SQUARE);
      CHECK(test_settings.uints.ozone_grid_slider_track == MENU_HOME_ROUNDED);
      menu_grid_placement_open(MENU_LAYOUT_GAMES, 0);
      widget_action(MENU_ACTION_SCROLL_END, 0, 0, false);
      widget_action(MENU_ACTION_LEFT, 0, 0, false);
      widget_action(MENU_ACTION_SEARCH, 0, 0, false);
      menu_grid_slider_layout(640, 44, 440, 18, &x, &y, &length, &track);
      CHECK(track == MENU_HOME_ROUNDED);
      CHECK(x < 346 && length > 162 && grid_slider_shape(grid_slider) == MENU_HOME_SQUARE);
      widget_action(MENU_ACTION_NOOP, 445, 465, true);
      widget_action(MENU_ACTION_NOOP, 0, 0, false);
      CHECK(grid_slider & GRID_SLIDER_HIDDEN);
      widget_action(MENU_ACTION_CANCEL, 0, 0, false);
      CHECK(test_settings.uints.ozone_grid_slider == saved);
      test_menu.input_state.pointer.type = MENU_POINTER_MOUSE;
   }
   menu_grid_placement_open(MENU_LAYOUT_LISTS, 0);
   menu_grid_placement_tiles(40, 80, 110, 100, 4, 8, 0);
   widget_action(MENU_ACTION_NOOP, 140, 180, false);
   CHECK(menu_grid_placement_resize_cursor());
   grid_placement_draw(NULL, VIDEO_SCALE_PACK(640, 480), edit_rect, edit_label);
   menu_grid_placement_key(true, RETROK_LSHIFT);
   widget_action(MENU_ACTION_NOOP, 140, 180, true);
   widget_action(MENU_ACTION_NOOP, 160, 190, true);
   CHECK((grid_values & 255) == 20);
   widget_action(MENU_ACTION_NOOP, 140, 180, true);
   widget_action(MENU_ACTION_NOOP, 140, 180, false);
   menu_grid_placement_key(false, RETROK_LSHIFT);
   widget_action(MENU_ACTION_NOOP, 140, 180, true);
   widget_action(MENU_ACTION_NOOP, 160, 190, true);
   widget_action(MENU_ACTION_NOOP, 160, 190, false);
   CHECK(widget_cursor == 1 && (grid_values & 255) == 40);
   widget_action(MENU_ACTION_NOOP, 420, 45, true);
   widget_action(MENU_ACTION_NOOP, 420, 45, false);
   CHECK(grid_focus == 1 && widget_cursor == 1);
   widget_action(MENU_ACTION_NOOP, 145, 130, true);
   widget_action(MENU_ACTION_NOOP, 154, 130, true);
   grid_placement_draw(NULL, VIDEO_SCALE_PACK(640, 480), edit_rect, edit_label);
   widget_action(MENU_ACTION_NOOP, 154, 130, false);
   CHECK(widget_cursor == 2 && menu_grid_placement_value(MENU_LAYOUT_LISTS, 1) == 3.0f);
   widget_action(MENU_ACTION_NOOP, 90, 185, true);
   widget_action(MENU_ACTION_NOOP, 90, 179, true);
   grid_placement_draw(NULL, VIDEO_SCALE_PACK(640, 480), edit_rect, edit_label);
   widget_action(MENU_ACTION_NOOP, 90, 179, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LISTS, 1) == 1.0f);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LISTS, 1) == 3.0f);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(!menu_grid_placement_resize_cursor());
   menu_grid_placement_open(MENU_LAYOUT_LOAD, 2);
   widget_action(MENU_ACTION_START, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(test_settings.floats.ozone_grid_layout[MENU_LAYOUT_LOAD][2] == 2.25f);
   CHECK(test_settings.floats.ozone_grid_layout[MENU_LAYOUT_DOWNLOADER][2] == 0.0f);
   test_settings.uints.ozone_core_slider_thumb = MENU_HOME_SQUARE;
   test_settings.uints.ozone_core_slider_track = MENU_HOME_CIRCLE;
   test_menu_driver = "xmb";
   test_settings.floats.xmb_core_layout[1][0] = 2.0f;
   test_settings.floats.xmb_core_layout[1][1] = 100.0f;
   test_settings.floats.xmb_core_layout[1][2] = 2.0f;
   menu_grid_placement_open(MENU_LAYOUT_LOAD, 0);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LOAD, 0) == 2.25f);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LOAD, 0) == 2.0f);
   menu_grid_placement_open(MENU_LAYOUT_LOAD, 2);
   widget_action(MENU_ACTION_LEFT, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LOAD, 2) == 1.75f);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LOAD, 1) > 100.0f);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LOAD, 0) == 2.0f);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_DOWNLOADER, 2) == 0.0f);
   test_settings.uints.xmb_core_slider_thumb = MENU_HOME_SQUARE;
   menu_grid_placement_open(MENU_LAYOUT_LOAD, 0);
   widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
   CHECK(grid_shape_choice == MENU_HOME_SQUARE && !grid_slider_mode);
   widget_action(MENU_ACTION_UP, 0, 0, false);
   grid_placement_draw(NULL, VIDEO_SCALE_PACK(640, 480), edit_rect, edit_label);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(grid_slider_shape(grid_slider) == MENU_HOME_ROUNDED);
   CHECK(grid_core_shape(false) == MENU_HOME_SQUARE);
   widget_action(MENU_ACTION_SCROLL_HOME, 0, 0, false);
   widget_action(MENU_ACTION_RIGHT, 0, 0, false);
   widget_action(MENU_ACTION_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(grid_track == MENU_HOME_ROUNDED);
   widget_action(MENU_ACTION_SCROLL_UP, 0, 0, false);
   CHECK(grid_track == MENU_HOME_CIRCLE);
   widget_action(MENU_ACTION_SCROLL_DOWN, 0, 0, false);
   widget_action(MENU_ACTION_OK, 0, 0, false);
   CHECK(grid_core_shape(true) == MENU_HOME_ROUNDED && grid_core_shape(false) == MENU_HOME_ROUNDED);
   menu_grid_placement_open(MENU_LAYOUT_DOWNLOADER, 0);
   widget_action(MENU_ACTION_START, 0, 0, false);
   CHECK(grid_slider_shape(grid_slider) == MENU_HOME_SQUARE && !grid_track);
   widget_action(MENU_ACTION_CANCEL, 0, 0, false);
   CHECK(grid_core_shape(true) == MENU_HOME_ROUNDED && grid_core_shape(false) == MENU_HOME_ROUNDED);
   test_menu_driver = "ozone";
   CHECK(grid_core_shape(true) == MENU_HOME_CIRCLE && grid_core_shape(false) == MENU_HOME_SQUARE);
   CHECK(menu_grid_placement_value(MENU_LAYOUT_LOAD, 2) == 2.25f);
   color_grid.closing = settings_redraw = false;
   widget_edits();
   edit_layout();
   short_movie_time();
   statusbars();
   still_thumbnail_navigation();
   test_settings.uints.media_player_seek_seconds = 5;
   test_settings.uints.media_player_controls_timeout = 3;
   display_owner_lifecycle();
   desktop_refresh_lifecycle();
   display_rates();
   display_source();
   queued_display_source();
#ifdef HAVE_THREADS
   display_races();
#endif
   folder_queue();
#ifdef HAVE_AUDIOMIXER
   music_folder_queue();
#endif
   viewer_title();
   audio_toolbar(false);
   audio_toolbar(true);
   audio_context_resume();
   combined_subtitle_toolbar();
   subtitle_button();
   subtitles_without_transport();
   playback_shortcuts();
   playback_preferences();
   menu_preferences();
   pointer_focus_handoff();
   transport();
   explicit_playback();
   failed_seek_transport();
   menu_transport();
   dvd_transport();
   file_buttons();
   settings_button();
   shader_toolbar();
   image_navigation();
   picture_shaders();
   movie_toggle();
   held_file_navigation();
   windowed_statusbars();
   media_panel_fill();
   context_resume();
#ifdef HAVE_THREADS
   mailbox_races();
#endif
   printf("media controls: %u failure(s)\n", failures);
   return failures ? 1 : 0;
}
