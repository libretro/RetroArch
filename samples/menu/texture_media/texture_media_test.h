/* Real menus/frontend/codecs: null mode uses a memory texture sink;
 * explicit native mode presents and captures the fullscreen movie. */
#if defined(TEST_MATERIALUI)
#include "../../../gfx/gfx_thumbnail.h"
static unsigned test_groups;
static unsigned test_followers;
#define gfx_thumbnail_animate_group(a, b, c, now) \
   do { test_groups++; gfx_thumbnail_animate_group(a, b, c, now); } while (0)
#define gfx_thumbnail_advance(slot, now) \
   do { test_followers++; gfx_thumbnail_advance(slot, now); } while (0)
static gfx_thumbnail_t *test_row_thumbnail;
static unsigned test_preview_width;
static unsigned test_shader_taps;
static bool test_shader_tap(void *user)
{
   (void)user;
   test_shader_taps++;
   return true;
}
#define gfx_thumbnail_draw(user, video, thumb, x, y, dims, align, alpha, scale, shadow) \
   do { test_row_thumbnail = (thumb); test_preview_width = VIDEO_SCALE_W(dims); \
      gfx_thumbnail_draw(user, video, thumb, x, y, dims, align, alpha, scale, shadow); } while (0)
#include "../../../menu/drivers/materialui.c"
#undef gfx_thumbnail_draw
#undef gfx_thumbnail_animate_group
#undef gfx_thumbnail_advance
typedef materialui_handle_t test_viewer_t;
#define TEST_IDENT "glui"
static bool test_showing(test_viewer_t *v) { return (v->flags&MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS)!=0; }
static bool test_fade_ready(test_viewer_t *v) { return v->fullscreen_thumbnail_alpha>=0.9999f; }
static gfx_thumbnail_t *test_thumbnail(test_viewer_t *v) { return v->browser_thumbnail; }
static void test_prepare(test_viewer_t *v)
{
   menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
   v->flags &= ~(MUI_FLAG_IS_PLAYLIST | MUI_FLAG_IS_EXPLORE_LIST);
   v->flags |= MUI_FLAG_IS_FILE_LIST;
   v->list_view_type = MUI_LIST_VIEW_DEFAULT;
   v->first_onscreen_entry = 0;
   v->last_onscreen_entry = list && list->size ? list->size - 1 : 0;
}
static enum menu_action test_action(test_viewer_t *v,enum menu_action a) { return materialui_parse_menu_entry_action(v,a); }
static int test_release(test_viewer_t *v,unsigned x,unsigned y) { return materialui_pointer_up(v,x,y,0,MENU_INPUT_GESTURE_TAP,NULL,NULL,0); }
#elif defined(TEST_XMB)
#include "../../../menu/drivers/xmb.c"
typedef xmb_handle_t test_viewer_t;
#define TEST_IDENT "xmb"
static bool test_showing(test_viewer_t *v) { return v->show_fullscreen_thumbnails; }
static bool test_fade_ready(test_viewer_t *v) { return v->fullscreen_thumbnail_alpha>=0.9999f; }
static gfx_thumbnail_t *test_thumbnail(test_viewer_t *v) { return (v->thumbnails.left.anim_sess||v->thumbnails.left.texture)?&v->thumbnails.left:&v->thumbnails.right; }
static void test_prepare(test_viewer_t *v) { v->is_playlist=v->is_explore_list=false;v->is_file_list=true;v->depth=2; }
static enum menu_action test_action(test_viewer_t *v,enum menu_action a) { return xmb_parse_menu_entry_action(v,a); }
static int test_release(test_viewer_t *v,unsigned x,unsigned y) { return xmb_pointer_up(v,x,y,0,MENU_INPUT_GESTURE_TAP,NULL,NULL,0); }
#else
#include "../../../gfx/gfx_thumbnail.h"
static void *test_bar_session;
#define gfx_thumbnail_draw(user, video, thumb, x, y, dims, align, alpha, scale, shadow) \
   do { test_bar_session = (thumb)->anim_sess; \
      gfx_thumbnail_draw(user, video, thumb, x, y, dims, align, alpha, scale, shadow); } while (0)
#include "../../../menu/drivers/ozone.c"
#undef gfx_thumbnail_draw
typedef ozone_handle_t test_viewer_t;
#define TEST_IDENT "ozone"
static bool test_showing(test_viewer_t *v) { return (v->flags2&OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS)!=0; }
static bool test_fade_ready(test_viewer_t *v) { return v->animations.fullscreen_thumbnail_alpha>=0.9999f; }
static gfx_thumbnail_t *test_thumbnail(test_viewer_t *v) { return (v->thumbnails.left.anim_sess||v->thumbnails.left.texture)?&v->thumbnails.left:&v->thumbnails.right; }
static void test_prepare(test_viewer_t *v) { v->flags&=~(OZONE_FLAG_IS_PLAYLIST|OZONE_FLAG_IS_EXPLORE_LIST|OZONE_FLAG_CURSOR_IN_SIDEBAR);v->flags|=OZONE_FLAG_IS_FILE_LIST;v->depth=2; }
static enum menu_action test_action(test_viewer_t *v,enum menu_action a) { return ozone_parse_menu_entry_action(v,true,true,a); }
static int test_release(test_viewer_t *v,unsigned x,unsigned y) { return ozone_pointer_up(v,x,y,0,MENU_INPUT_GESTURE_TAP,NULL,NULL,0); }
#endif
#include "../../../retroarch.h"
#include "../../../tasks/task_content.h"
#include "../../../paths.h"
#include "../../../frontend/frontend.h"
#include "../../../driver.h"
#include <time/rtime.h>
#ifdef _WIN32
#include "../../../gfx/common/win32_common.h"
#endif
#include <retro_timers.h>
#include "../../../gfx/gfx_surface.h"
#include "../../../gfx/gfx_anim_preview.h"

static unsigned test_hdr_transfer(void)
{
   const char *transfer=getenv("MEDIA_TEST_HDR_TRANSFER");
   return transfer?(!strcmp(transfer,"18")?18:0):16;
}

static bool test_hdr_import_matches(test_viewer_t *viewer, unsigned cll, unsigned fall)
{
   gfx_surface_t *surface=(gfx_surface_t*)test_thumbnail(viewer)->anim_surface;
   return surface&&surface->imported
      &&(surface->import.pixfmt==IMAGE_PIXFMT_P010||surface->import.pixfmt==IMAGE_PIXFMT_YUV10_FP16)
      &&surface->import.color.max_cll==cll&&surface->import.color.max_fall==fall
      &&surface->import.color.transfer==test_hdr_transfer()&&surface->import.color.primaries==9
      &&surface->import.color.matrix==9;
}

#include "archive_image_test.h"
static unsigned failures, uploads;
static uint32_t uploaded_pixels;
static bool native_gpu;
static uint32_t native_background[320 * 240];
#define CHECK(message, cond) do { bool passed=(cond)!=0; \
   printf("%s: %s\n",passed?"ok":"FAIL",message); if(!passed)failures++; } while(0)

#ifdef TEST_MATERIALUI
static void *test_icon_default_mvp(void *data)
{
   return data;
}

static void test_icon_mvp(void)
{
   static gfx_display_t display;
   static gfx_display_ctx_driver_t driver;
   math_matrix_4x4 base = {{1.0f}};
   math_matrix_4x4 zero = {{0}};
   math_matrix_4x4 *fallback = gfx_display_icon_mvp(&display, &base);
   CHECK("missing display driver keeps a zero matrix",
         fallback && !memcmp(fallback, &zero, sizeof(zero)));
   display.dispctx = &driver;
   driver.get_default_mvp = test_icon_default_mvp;
   CHECK("icons borrow the current driver matrix",
         gfx_display_icon_mvp(&display, &base) == &base);
   CHECK("missing MVP keeps the fallback",
         gfx_display_icon_mvp(&display, NULL) == fallback);
   driver.handles_transform = true;
   CHECK("driver-managed transforms keep the fallback matrix",
         gfx_display_icon_mvp(&display, &base) == fallback);
   display.dispctx = NULL;
   driver.handles_transform = false;
}

static void test_sublabel_view(materialui_handle_t *mui)
{
   const char *wide = "\xe6\x97\xa5\xe6\x9c\xac";
   const char *text = "one\ntwo";
   size_t (*saved_wrap)(char *, size_t, const char *, size_t, int, int, unsigned)
         = mui->word_wrap;
   char expected[32] = {0};
   struct menu_row_view entry;
   const char *view;
   MENU_ENTRY_INITIALIZE(entry);
   strlcpy(mui->row_text, "untouched", sizeof(mui->row_text));
   entry.rich_label = "Title";
   entry.path = "Path";
   entry.sublabel = text;
   view = materialui_sublabel_view(mui, &entry, 8);
   CHECK("short sublabel borrows text and preserves explicit lines",
         view == entry.sublabel && materialui_count_lines(view) == 2
         && !strcmp(mui->row_text, "untouched"));
   mui->word_wrap = word_wrap;
   entry.sublabel = "folder/subfolder/game.zip";
   view = materialui_sublabel_view(mui, &entry, 5);
   CHECK("unbroken path sublabel borrows source beyond column limit",
         view == entry.sublabel && materialui_count_lines(view) == 1
         && !strcmp(mui->row_text, "untouched"));
   entry.sublabel = "first\n\nsecond\n";
   view = materialui_sublabel_view(mui, &entry, 3);
   CHECK("unbroken sublabel preserves blank and trailing lines",
         view == entry.sublabel && materialui_count_lines(view) == 4);
   entry.sublabel = "one two\nthree\nfour five";
   view = materialui_sublabel_view(mui, &entry, 10);
   CHECK("short explicit lines borrow the original text",
         view == entry.sublabel && !strcmp(mui->row_text, "untouched"));
   view = materialui_sublabel_view(mui, &entry, 9);
   CHECK("exact-width final line still uses the wrapper", view == mui->row_text);
   entry.sublabel = "one two";
   view = materialui_sublabel_view(mui, &entry, 7);
   CHECK("exact width sublabel still wraps",
         view == mui->row_text && !strcmp(view, "one\ntwo"));
   CHECK("wrapping preserves sublabel and both display title sources",
         !strcmp(entry.sublabel, "one two") && !strcmp(entry.rich_label, "Title")
         && !strcmp(entry.path, "Path"));
   {
      gfx_animation_ctx_ticker_t ticker = {0};
      gfx_animation_ctx_ticker_smooth_t smooth = {0};
      unsigned offset = 0;
      entry.value = "Long value";
      ticker.str = entry.value;
      ticker.len = 6;
      materialui_entry_ticker(mui, &ticker, &entry, &view);
      CHECK("row ticker reuses wrapped sublabel storage for clipped value",
            view == mui->row_text && !strcmp(view, "Lon...")
            && ticker.s_len == NAME_MAX_LENGTH);
      ticker.str = entry.rich_label;
      materialui_entry_ticker(mui, &ticker, &entry, &view);
      CHECK("row ticker borrows title after clipped value",
            view == entry.rich_label && !strcmp(view, "Title"));
      smooth.src_str = entry.path;
      smooth.x_offset = &offset;
      smooth.glyph_width = 1;
      smooth.field_width = 8;
      materialui_entry_ticker_smooth(mui, &smooth, &entry, &view);
      CHECK("smooth row ticker shares storage without changing sources",
            smooth.dst_str == mui->row_text && smooth.dst_str_len == NAME_MAX_LENGTH
            && !strcmp(view, "Path") && !strcmp(entry.value, "Long value")
            && !strcmp(entry.sublabel, "one two") && !strcmp(entry.rich_label, "Title"));
   }
   mui->word_wrap = word_wrap_wideglyph;
   entry.sublabel = wide;
   view = materialui_sublabel_view(mui, &entry, 7);
   CHECK("short wide sublabel borrows source", view == entry.sublabel);
   word_wrap_wideglyph(expected, sizeof(expected), wide, strlen(wide),
         3, mui->font_data.hint.wideglyph_width, 0);
   view = materialui_sublabel_view(mui, &entry, 3);
   CHECK("wide sublabel preserves wrapping", view == mui->row_text && !strcmp(view, expected));
   mui->word_wrap = saved_wrap;
}

static int test_stale_row_ok(const char *path, const char *label, unsigned type,
      size_t idx, size_t entry_idx)
{
   (void)path;
   (void)label;
   (void)type;
   (void)idx;
   (void)entry_idx;
   return 1;
}

static unsigned sublabel_calls[2];

static int test_row_sublabel(menu_rows_t *list, unsigned type, unsigned i,
      const char *label, const char *path, char *s, size_t len)
{
   (void)list;
   (void)type;
   (void)label;
   (void)path;
   sublabel_calls[i]++;
   strlcpy(s, "Hint", len);
   return 0;
}

static void test_render_row(materialui_handle_t *mui, void *userdata,
      unsigned dims, materialui_node_t *node, struct menu_row_view *entry,
      const char *entry_label, bool selected, bool feedback, unsigned header,
      int offset, rarch_setting_t **dropdown_setting)
{
   unsigned *count = (unsigned*)userdata;
   (void)mui;
   (void)dims;
   (void)node;
   (void)selected;
   (void)feedback;
   (void)header;
   (void)offset;
   (void)entry_label;
   (void)dropdown_setting;
   if (*count == 0)
      CHECK("render row skips unused internal label",
            !*entry->label && entry->rich_label);
   else if (*count == 1)
      CHECK("render row retains contentless core ID", !strcmp(entry->label, "core-id"));
   (*count)++;
}

static void test_materialui_switch_tween(materialui_node_t *node)
{
   settings_t *settings = config_get_ptr();
   gfx_animation_t *anim = anim_get_ptr();
   unsigned saved_mode = settings->uints.menu_materialui_transition_animation;
   float saved_delta = anim->delta_time;
   float saved_phase = node->layout.switch_progress;
   float opening, reversing;

   settings->uints.menu_materialui_transition_animation = MATERIALUI_TRANSITION_ANIM_AUTO;
   node->layout.switch_progress = -1.0f;
   CHECK("An initially enabled switch appears at rest",
         materialui_control_position(&node->layout.switch_progress, true, 160.0f) == 1.0f);
   node->layout.switch_progress = -1.0f;
   CHECK("An initially disabled switch appears at rest",
         materialui_control_position(&node->layout.switch_progress, false, 160.0f) == 0.0f);
   anim->delta_time = 80.0f;
   opening = materialui_control_position(&node->layout.switch_progress, true, 160.0f);
   anim->delta_time = 40.0f;
   reversing = materialui_control_position(&node->layout.switch_progress, false, 160.0f);
   CHECK("Switch reverses from its current position",
         opening > reversing && opening < 1.0f && reversing > 0.0f);
   anim->delta_time = 250.0f;
   CHECK("A late frame lands on the switch endpoint",
         materialui_control_position(&node->layout.switch_progress, false, 160.0f) == 0.0f);
   anim->delta_time = 40.0f;
   opening = materialui_control_position(&node->layout.switch_progress, true, 160.0f);
   settings->uints.menu_materialui_transition_animation = MATERIALUI_TRANSITION_ANIM_NONE;
   CHECK("Disabling transitions finishes an in-flight switch",
         opening > 0.0f && opening < 1.0f && materialui_control_position(&node->layout.switch_progress, true, 160.0f) == 1.0f);
   CHECK("A switch with transitions disabled closes immediately",
         materialui_control_position(&node->layout.switch_progress, false, 160.0f) == 0.0f);

   node->layout.switch_progress = saved_phase;
   anim->delta_time = saved_delta;
   settings->uints.menu_materialui_transition_animation = saved_mode;
}

static void test_materialui_metadata(void)
{
   char text[MENU_LABEL_MAX_LENGTH] = "Core";
   char expected[MENU_LABEL_MAX_LENGTH];
   char small[6] = "Core";
   size_t len = 4;
   materialui_append_metadata(text, sizeof(text), &len, "Runtime: 1h",
         MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME);
   materialui_append_metadata(text, sizeof(text), &len, "",
         MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_LAST_PLAYED);
   snprintf(expected, sizeof(expected), "Core%sRuntime: 1h%s%s %s",
         MUI_TICKER_SPACER, MUI_TICKER_SPACER,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_LAST_PLAYED),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED));
   CHECK("Metadata keeps available fields and translates empty ones",
         !strcmp(text, expected) && len == strlen(text));
   len = 4;
   materialui_append_metadata(text, sizeof(text), &len, NULL,
         MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME);
   snprintf(expected, sizeof(expected), "Core%s%s %s", MUI_TICKER_SPACER,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME),
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DISABLED));
   CHECK("Metadata handles missing runtime", !strcmp(text, expected));
   len = 4;
   materialui_append_metadata(small, sizeof(small), &len, NULL,
         MENU_ENUM_LABEL_VALUE_PLAYLIST_SUBLABEL_RUNTIME);
   CHECK("Metadata stops at the destination limit",
         len == sizeof(small) - 1 && !small[len]);
}

static void test_materialui_icon_prefix(void)
{
   materialui_icon_prefix_t prefix;
   char path[128];
   materialui_icon_prefix(&prefix, "assets/");
   materialui_texture_file_path(MUI_TEXTURE_BACK, &prefix, path, sizeof(path));
   CHECK("Icon prefix keeps the asset separator", !strcmp(path, "assets/glui/back.png"));
   materialui_texture_file_path(MUI_TEXTURE_POINTER, &prefix, path, sizeof(path));
   CHECK("Icon prefix shared across slots", !strcmp(path, "assets/glui/pointer.png"));
   materialui_icon_prefix(&prefix, "other/assets");
   materialui_texture_file_path(MUI_TEXTURE_BACK, &prefix, path, sizeof(path));
   CHECK("Icon prefix follows asset changes", !strcmp(path, "other/assets/glui/back.png"));
   materialui_texture_file_path(MUI_TEXTURE_BACK, &prefix, path, prefix.len + 2);
   CHECK("Icon prefix skips truncated filenames", !*path);
}

static void test_materialui_font_paths(void)
{
   materialui_font_paths_t paths;
   const char *face = materialui_resolve_font_paths(&paths, "assets/", NULL);
   gfx_display_t display = {0};
   font_data_impl_t font = {0};
   /* No display backend: exercise the fallback metrics before upload. */
   materialui_init_font(&display, &font, 0, false, "a", &paths, face, NULL);
   CHECK("Font size keeps a usable glyph width at zero pixels",
         font.glyph_width == 2);
   materialui_init_font(&display, &font, 12, false, "a", &paths, face, NULL);
   CHECK("Font size preserves ordinary fallback metrics", font.glyph_width == 9);
   CHECK("Font path borrows default face",
         face == paths.fallback && !strcmp(face, "assets/glui/" FILE_PATH_TTF_FONT));
   face = materialui_resolve_font_paths(&paths, "assets/", "example.ttf");
   CHECK("Font path preserves fallback with language override",
         face == paths.language && !strcmp(face, "assets/pkg/example.ttf")
         && !strcmp(paths.pkg_dir, "assets/pkg")
         && !strcmp(paths.fallback, "assets/glui/" FILE_PATH_TTF_FONT));
}

static int test_materialui_measure(void *data, const char *msg, size_t len, float scale)
{
   (void)msg;
   (void)scale;
   (*(unsigned*)data)++;
   return (int)len * 10;
}

static void test_idle_playlist_stream(materialui_handle_t *mui)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   menu_rows_t saved = *rows;
   size_t begin = menu_st->entries.begin;
   playlist_t *playlist = mui->playlist;
   size_t first = mui->first_onscreen_entry, last = mui->last_onscreen_entry;
   float scroll = mui->scroll_y, height = mui->content_height;
   uint32_t flags = mui->flags;
   size_t i;
   struct menu_row *items = (struct menu_row*)calloc(64, sizeof(*items));
   materialui_node_t *nodes = (materialui_node_t*)calloc(64, sizeof(*nodes));

   bool (*process)(materialui_handle_t*, struct menu_state*, materialui_node_t*,
         size_t, size_t, size_t, bool, bool, unsigned, bool) = materialui_render_process_entry;
   CHECK("allocate stream rows", items && nodes);
   if (items && nodes)
   {
      rows->list = items;
      rows->size = 64;
      for (i = 0; i < rows->size; i++)
      {
         items[i].userdata = &nodes[i];
         nodes[i].layout.y = i * 64;
         nodes[i].layout.entry_height = 64;
         if (!materialui_ensure_thumbnails(&nodes[i]))
         {
            CHECK("allocate stream targets", false);
            *rows = saved;
            goto cleanup;
         }
         /* This fixture follows the same targets across multiple scans. */
         nodes[i].thumbnails->primary.list_id = gfx_thumb_get_ptr()->list_id;
      }
      {
         gfx_thumbnail_t *right = &nodes[0].thumbnails->primary;
         gfx_thumbnail_t *left  = &nodes[0].thumbnails->secondary;
         gfx_animation_t *anim  = anim_get_ptr();
         float delta = anim->delta_time;
         float delay = gfx_thumb_get_ptr()->stream_delay;
         anim->delta_time = 1.0f;
         gfx_thumbnail_set_stream_delay(2.0f);
         right->list_id = gfx_thumb_get_ptr()->list_id;
         left->list_id  = right->list_id + 1;
         retro_atomic_store_release_int(&right->status, GFX_THUMBNAIL_STATUS_PENDING);
         retro_atomic_store_release_int(&left->status, GFX_THUMBNAIL_STATUS_PENDING);
         gfx_thumbnail_process_streams(NULL, anim, NULL, 0, right, left, true, 0, false);
         CHECK("only orphaned artwork restarts its timer",
               right->status == GFX_THUMBNAIL_STATUS_PENDING && !right->delay_timer
               && left->status == GFX_THUMBNAIL_STATUS_UNKNOWN && left->delay_timer == 1);
         gfx_thumbnail_request_streams(NULL, anim, NULL, 0, right, left, 0, false);
         CHECK("stream waits through the exact delay", left->delay_timer == 2);
         gfx_thumbnail_request_stream(NULL, anim, GFX_THUMBNAIL_LEFT, NULL, 0, left, 0, false);
         CHECK("expired stream records a missing path", left->status == GFX_THUMBNAIL_STATUS_MISSING);
         gfx_thumbnail_process_stream(NULL, anim, GFX_THUMBNAIL_LEFT, NULL, 0, left, true, 0, false);
         CHECK("missing artwork stays settled", !left->delay_timer);
         gfx_thumbnail_reset(right);
         gfx_thumbnail_reset(left);
         gfx_thumbnail_set_stream_delay(delay);
         anim->delta_time = delta;
      }
      {
         unsigned saved_flags = mui->flags;
         char saved_offset = mui->entry_index_offset;
         mui->flags = MUI_FLAG_IS_PLAYLIST;
         mui->sys_bar_cache.entry_index_width = 42;
         materialui_update_entry_index(mui, 9, 12);
         CHECK("Counter invalidates measured width",
               !strcmp(mui->entry_index_str, "10/12")
               && !mui->sys_bar_cache.entry_index_width);
         mui->flags = MUI_FLAG_IS_EXPLORE_LIST;
         mui->entry_index_offset = 2;
         materialui_update_entry_index(mui, 2, 12);
         CHECK("Counter excludes Explore headers",
               !strcmp(mui->entry_index_str, "1/10"));
         materialui_update_entry_index(mui, 1, 12);
         CHECK("Counter hidden on header", !*mui->entry_index_str);
         materialui_update_entry_index(mui, 12, 12);
         CHECK("Counter hidden on stale row", !*mui->entry_index_str);
         mui->flags = saved_flags;
         mui->entry_index_offset = saved_offset;
      }
      test_materialui_switch_tween(&nodes[0]);
      test_materialui_metadata();
      test_materialui_icon_prefix();
      test_materialui_font_paths();
      {
         font_data_t *saved_font = mui->font_data.list.font;
         const char *caption = "Missing";
         materialui_key_width_t key = {0};
         font_renderer_t renderer = {0};
         font_data_t font = {0};
         unsigned calls = 0;
         char label[] = "Enter";
         renderer.get_message_width = test_materialui_measure;
         font.renderer = &renderer;
         font.renderer_data = &calls;
         CHECK("Keyboard width measured once for unchanged key",
               materialui_key_width(&key, &font, label) == 50
               && materialui_key_width(&key, &font, label) == 50 && calls == 1);
         memcpy(label, "Upper", sizeof(label));
         CHECK("Keyboard width refreshes for in-place change",
               materialui_key_width(&key, &font, label) == 50 && calls == 2);
         CHECK("Keyboard width measures full long labels",
               materialui_key_width(&key, &font, "Longer") == 60 && calls == 3);
         memset(&key, 0, sizeof(key));
         CHECK("Keyboard width refreshes after reset",
               materialui_key_width(&key, &font, label) == 50 && calls == 4);

         calls = 0;
         mui->font_data.list.font = &font;
         CHECK("Caption width measured once for unchanged text",
               materialui_missing_caption_width(mui, caption) == 70
               && materialui_missing_caption_width(mui, caption) == 70
               && calls == 1);
         mui->missing_caption_generation--;
         CHECK("Caption refreshes after font change",
               materialui_missing_caption_width(mui, caption) == 70 && calls == 2);
         CHECK("Caption refreshes after translation change",
               materialui_missing_caption_width(mui, "Absent") == 60 && calls == 3);
         mui->font_data.list.font = NULL;
         CHECK("Caption hidden without font",
               !materialui_missing_caption_width(mui, caption) && calls == 3);
         mui->font_data.list.font = saved_font;
         mui->missing_caption = NULL;
      }
      {
         materialui_sys_bar_cache_t cache = {0};
         CHECK("Battery measures zero once",
               materialui_update_battery_text(&cache, 0) == 2
               && !strcmp(cache.battery_percent_str, "0%")
               && !materialui_update_battery_text(&cache, 0));
         CHECK("Battery measures changed percentage",
               materialui_update_battery_text(&cache, 100) == 4
               && !strcmp(cache.battery_percent_str, "100%"));
         cache.battery_percent_str[0] = 0;
         CHECK("Battery remeasures after layout reset",
               materialui_update_battery_text(&cache, 100) == 4);
      }
      {
         void (*render)(materialui_handle_t*, void*, unsigned, materialui_node_t*,
               struct menu_row_view*, const char*, bool, bool, unsigned, int,
               rarch_setting_t**) = materialui_render_menu_entry;
         unsigned count = 0;
         menu_file_list_cbs_t cbs = {0};
         enum materialui_list_view_type layout = mui->list_view_type;
         unsigned pane = mui->browser_pane_width;
         void (*aux)(materialui_handle_t*, void*, unsigned, unsigned, int,
               menu_rows_t*, size_t, char*) = materialui_render_selected_entry_aux;
         /* Keep a third allocated row as a sentinel outside the live list. */
         rows->size = 2;
         {
            char slot[32];
            char title[NAME_MAX_LENGTH];
            uint32_t saved_flags = mui->flags;
            char path_start = mui->browser_path[0];
            size_t selected = menu_st->selection_ptr;
            mui->browser_path[0] = 'x';
            mui->flags &= ~MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
            CHECK("Header keeps menu title outside fullscreen",
                  materialui_header_title(mui) == mui->menu_title);
            mui->flags |= MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
            CHECK("Header borrows browser filename",
                  materialui_header_title(mui) == materialui_browser_name(mui));
            mui->browser_path[0] = 0;
            CHECK("Header uses formatted label outside browser",
                  materialui_header_title(mui) == mui->fullscreen_thumbnail_label);
            mui->flags = saved_flags;
            strlcpy(title, mui->fullscreen_thumbnail_label, sizeof(title));
            snprintf(slot, sizeof(slot), "%u", (unsigned)MENU_ENUM_LABEL_STATE_SLOT);
            items[0].label = slot;
            menu_st->selection_ptr = 0;
            {
               materialui_handle_t *slots = (materialui_handle_t*)calloc(1, sizeof(*slots));
               CHECK("Slot title fixture allocated", slots);
               if (slots)
               {
                  settings_t *settings = config_get_ptr();
                  bool enabled = settings->bools.savestate_thumbnail_enable;
                  gfx_thumbnail_t *thumb = &slots->thumbnails.savestate;
                  gfx_thumbnail_init_blank(thumb);
                  settings->bools.savestate_thumbnail_enable = true;
                  materialui_update_savestate_thumbnail_path(slots, 0);
                  CHECK("Slot title skips hidden viewer",
                        slots->savestate_thumbnail_key && !*slots->fullscreen_thumbnail_label);
                  /* Exercise the placeholder without loading a real slot. */
                  slots->savestate_thumbnail_file_path[0] = 0;
                  materialui_update_savestate_thumbnail_image(slots);
                  CHECK("Slot placeholder consumes pending refresh",
                        !slots->savestate_thumbnail_dirty && thumb->alpha == 1.0f
                        && thumb->status == GFX_THUMBNAIL_STATUS_MISSING);
                  thumb->delay_timer = 1.0f;
                  materialui_update_savestate_thumbnail_image(slots);
                  CHECK("Slot placeholder avoids a second reset", thumb->delay_timer == 1.0f);
                  materialui_update_savestate_thumbnail_path(slots,
                        MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD);
                  CHECK("Slot forced reload defers reset to image callback",
                        slots->savestate_thumbnail_dirty && thumb->delay_timer == 1.0f);
                  slots->savestate_thumbnail_file_path[0] = 0;
                  materialui_update_savestate_thumbnail_image(slots);
                  CHECK("Slot forced reload resets existing placeholder",
                        !slots->savestate_thumbnail_dirty && thumb->delay_timer == 0.0f);
                  slots->flags |= MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
                  materialui_update_savestate_thumbnail_path(slots, 0);
                  CHECK("Slot title refreshes on a cached path",
                        string_starts_with(materialui_header_title(slots),
                           msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STATE_SLOT)));
                  thumb->file_hash = 42;
                  strlcpy(slots->savestate_thumbnail_file_path, "missing.png",
                        sizeof(slots->savestate_thumbnail_file_path));
                  menu_st->selection_ptr = rows->size;
                  materialui_update_savestate_thumbnail_path(slots, (unsigned)rows->size);
                  materialui_update_savestate_thumbnail_image(slots);
                  CHECK("Slot placeholder retires failed file state",
                        !thumb->file_hash && !slots->savestate_thumbnail_dirty);
                  CHECK("Slot title clears on stale selection",
                        !*materialui_header_title(slots));
                  menu_st->selection_ptr = 0;
                  settings->bools.savestate_thumbnail_enable = enabled;
                  free(slots);
               }
            }
            materialui_update_fullscreen_thumbnail_label(mui);
            CHECK("numeric slot retains fullscreen title",
                  string_starts_with(mui->fullscreen_thumbnail_label,
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_STATE_SLOT)));
            menu_st->selection_ptr = rows->size;
            materialui_update_fullscreen_thumbnail_label(mui);
            CHECK("stale selection clears fullscreen title", !*mui->fullscreen_thumbnail_label);
            menu_st->selection_ptr = selected;
            mui->browser_path[0] = path_start;
            strlcpy(mui->fullscreen_thumbnail_label, title, sizeof(title));
#if defined(HAVE_LIBRETRODB)
            {
               bool single = config_get_ptr()->bools.input_menu_singleclick_playlists;
               config_get_ptr()->bools.input_menu_singleclick_playlists = true;
               mui->flags = MUI_FLAG_IS_EXPLORE_LIST;
               mui->first_onscreen_entry = 0;
               mui->last_onscreen_entry = rows->size;
               menu_st->selection_ptr = 0;
               items[0].type = FILE_TYPE_RDB;
               CHECK("Explore database row keeps OK without a launch transition",
                     test_action(mui, MENU_ACTION_OK) == MENU_ACTION_OK
                     && !mui->transition_alpha_lock);
               items[0].type = FILE_TYPE_PLAIN;
               CHECK("Explore plain row keeps Select without a launch transition",
                     test_action(mui, MENU_ACTION_SELECT) == MENU_ACTION_SELECT
                     && !mui->transition_alpha_lock);
               menu_st->selection_ptr = rows->size;
               CHECK("Explore ignores stale selection inside cached viewport",
                     test_action(mui, MENU_ACTION_OK) == MENU_ACTION_NOOP
                     && test_action(mui, MENU_ACTION_SELECT) == MENU_ACTION_NOOP
                     && !mui->transition_alpha_lock);
               config_get_ptr()->bools.input_menu_singleclick_playlists = single;
               items[0].type = 0;
               menu_st->selection_ptr = selected;
               mui->flags = flags;
               mui->first_onscreen_entry = first;
               mui->last_onscreen_entry = last;
            }
            items[0].label = (char*)MENU_ENUM_LABEL_RUN_STR;
            CHECK("Explore distinguishes Quick Menu and empty lists",
                  !materialui_is_explore_list(MENU_ENUM_LABEL_EXPLORE_TAB_STR, items)
                  && materialui_is_explore_list(MENU_ENUM_LABEL_EXPLORE_TAB_STR, NULL));
            items[0].label = NULL;
            CHECK("Explore accepts unlabeled entries",
                  materialui_is_explore_list(MENU_ENUM_LABEL_DEFERRED_EXPLORE_LIST_STR, items));
#endif
         }
         {
            struct menu_row_view entry;
            unsigned refresh = menu_st->flags & MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
            MENU_ENTRY_INITIALIZE(entry);
            /* Keep pending menu rebuilds away from the synthetic rows. */
            menu_st->flags |= MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
            cbs.action_ok = test_stale_row_ok;
            items[rows->size].actiondata = &cbs;
            CHECK("generic dispatch ignores a stale row callback",
                  !generic_menu_entry_action(mui, &entry, rows->size, MENU_ACTION_OK));
            items[rows->size].actiondata = NULL;
            cbs.action_ok = NULL;
            if (!refresh)
               menu_st->flags &= ~MENU_ST_FLAG_ENTRIES_NONBLOCKING_REFRESH;
         }
         items[0].label = (char*)"unused";
         items[1].label = (char*)"core-id";
         nodes[0].layout.icon_type = MUI_ICON_TYPE_INTERNAL;
         nodes[1].layout.icon_type = MUI_ICON_TYPE_MENU_CONTENTLESS_CORE;
         materialui_render_menu_entry = test_render_row;
         materialui_render_selected_entry_aux = NULL;
         mui->browser_pane_width = 0;
         mui->list_view_type = MUI_LIST_VIEW_DEFAULT;
         cbs.action_sublabel = test_row_sublabel;
         items[0].actiondata = items[1].actiondata = &cbs;
         sublabel_calls[0] = sublabel_calls[1] = 0;
         mui->flags &= ~MUI_FLAG_SCROLLBAR_ACTIVE;
         mui->first_onscreen_entry = 0;
         mui->last_onscreen_entry = 2;
         materialui_render_menu_list(mui, disp_get_ptr(), &count, (size_t)-1, mui->last_dims, 0, 0);
         CHECK("render row range stops at the live list size", count == 2);
         CHECK("hidden sublabels skip callbacks", !sublabel_calls[0] && !sublabel_calls[1]);
         materialui_render_menu_list(mui, disp_get_ptr(), &count, 1, mui->last_dims,
               VIDEO_MENU_FLAG_SHOW_SUBLABELS | VIDEO_MENU_FLAG_SHOW_SUBLABELS_CURRENT_SELECTION_ONLY, 0);
         CHECK("selected row alone requests a sublabel", !sublabel_calls[0] && sublabel_calls[1] == 1);
         sublabel_calls[0] = sublabel_calls[1] = 0;
         materialui_render_menu_list(mui, disp_get_ptr(), &count, 1, mui->last_dims,
               VIDEO_MENU_FLAG_SHOW_SUBLABELS, 0);
         CHECK("all visible rows request sublabels", sublabel_calls[0] == 1 && sublabel_calls[1] == 1);
         sublabel_calls[0] = sublabel_calls[1] = 0;
         mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_DESKTOP;
         materialui_render_menu_list(mui, disp_get_ptr(), &count, 1, mui->last_dims,
               VIDEO_MENU_FLAG_SHOW_SUBLABELS, 0);
         mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_DUAL_ICON;
         materialui_render_menu_list(mui, disp_get_ptr(), &count, 1, mui->last_dims,
               VIDEO_MENU_FLAG_SHOW_SUBLABELS, 0);
         CHECK("desktop and dual icon skip sublabels", !sublabel_calls[0] && !sublabel_calls[1]);
         items[0].actiondata = items[1].actiondata = NULL;
         mui->list_view_type = layout;
         mui->browser_pane_width = pane;
         materialui_render_selected_entry_aux = aux;
         count = 0;
         rows->size = 0;
         materialui_render_menu_list(mui, disp_get_ptr(), &count, (size_t)-1, mui->last_dims, 0, 0);
         CHECK("empty list has no render rows", !count);
         materialui_render_menu_entry = render;
         items[0].label = items[1].label = NULL;
         rows->size = 64;
         mui->flags = flags;
      }
      mui->flags &= ~(MUI_FLAG_IS_FILE_LIST | MUI_FLAG_NEED_COMPUTE);
      mui->playlist = NULL;
      mui->content_height = 64 * 64;
      mui->scroll_y = 16 * 64;
      materialui_render_process_entry = materialui_render_process_entry_playlist_dual_icon;
      materialui_render(mui, mui->last_dims, false);
      nodes[0].thumbnails->primary.delay_timer = 1;
      nodes[63].thumbnails->secondary.delay_timer = 1;
      test_groups = test_followers = 0;
      materialui_render(mui, mui->last_dims, false);
      CHECK("one retirement pass advances all visible dual-icon pairs",
            test_groups == 1 && mui->last_onscreen_entry > mui->first_onscreen_entry
            && test_followers == 2 * (mui->last_onscreen_entry - mui->first_onscreen_entry));
      CHECK("idle playlist skips both offscreen ranges",
            mui->first_onscreen_entry == 16 && mui->last_onscreen_entry < 32
            && nodes[0].thumbnails->primary.delay_timer == 1
            && nodes[63].thumbnails->secondary.delay_timer == 1);
      nodes[24].thumbnails->primary.delay_timer = 1;
      nodes[16].thumbnails->primary.delay_timer = 1;
      mui->scroll_y = 32 * 64;
      materialui_render(mui, mui->last_dims, false);
      CHECK("scroll retires previously visible stream rows",
            mui->first_onscreen_entry == 32 && !nodes[16].thumbnails->primary.delay_timer);
      CHECK("dual icon stream skips gap and distant rows",
            nodes[24].thumbnails->primary.delay_timer == 1
            && nodes[0].thumbnails->primary.delay_timer == 1
            && nodes[63].thumbnails->secondary.delay_timer == 1);
      rows->size = 48;
      nodes[0].thumbnails->primary.delay_timer = 1;
      materialui_render(mui, mui->last_dims, false);
      CHECK("resizing the playlist invalidates the idle range",
            !nodes[0].thumbnails->primary.delay_timer && mui->last_onscreen_entry < rows->size);
      {
         size_t previous = mui->desktop_thumbnail_last_selection;
         size_t last_selected = mui->status_bar.last_selected;
         float timer = mui->status_bar.delay_timer;
         float delay = mui->thumbnail_stream_delay;
         float delta = anim_get_ptr()->delta_time;
         mui->flags |= MUI_FLAG_STATUSBAR_ENABLED;
         mui->flags &= ~MUI_FLAG_STATUSBAR_CACHED;
         mui->desktop_thumbnail_last_selection = 4;
         mui->status_bar.last_selected = 12;
         mui->status_bar.delay_timer = 0;
         mui->thumbnail_stream_delay = 100;
         anim_get_ptr()->delta_time = 1;
         for (i = 11; i <= 13; i++)
         {
            gfx_thumbnail_set_missing(&nodes[i].thumbnails->primary);
            gfx_thumbnail_set_missing(&nodes[i].thumbnails->secondary);
            materialui_render_process_entry_playlist_desktop(mui, menu_st,
                  &nodes[i], i, 12, i, false, false, 0, false);
            if (i == 11)
               CHECK("desktop preload preserves previous sidebar artwork",
                     mui->desktop_thumbnail_last_selection == 4);
         }
         CHECK("desktop preload keeps both adjacent thumbnails active",
               nodes[11].thumbnails->primary.status == GFX_THUMBNAIL_STATUS_MISSING
               && nodes[13].thumbnails->secondary.status == GFX_THUMBNAIL_STATUS_MISSING);
         CHECK("desktop selection advances metadata once per frame",
               mui->status_bar.delay_timer == 1 && mui->desktop_thumbnail_last_selection == 12);
         {
            size_t saved_selection = menu_st->selection_ptr;
            materialui_render_process_entry = materialui_render_process_entry_playlist_desktop;
            menu_st->selection_ptr = 12;
            materialui_render(mui, mui->last_dims, false);
            nodes[0].thumbnails->primary.delay_timer = 1;
            nodes[47].thumbnails->secondary.delay_timer = 1;
            nodes[24].thumbnails->primary.delay_timer = 1;
            materialui_render(mui, mui->last_dims, false);
            CHECK("idle desktop skips distant rows and ticks offscreen metadata",
                  mui->status_bar.delay_timer == 3
                  && nodes[0].thumbnails->primary.delay_timer == 1
                  && nodes[47].thumbnails->secondary.delay_timer == 1
                  && mui->first_onscreen_entry == 32);
            CHECK("desktop skips gap above viewport",
                  nodes[24].thumbnails->primary.delay_timer == 1);
            mui->scroll_y = 0;
            materialui_render(mui, mui->last_dims, false);
            {
               size_t visible_end = mui->last_onscreen_entry;
               nodes[10].thumbnails->primary.delay_timer = 1;
               materialui_render(mui, mui->last_dims, false);
               CHECK("desktop skips gap below viewport without extending visible list",
                     visible_end < 10 && mui->last_onscreen_entry == visible_end
                     && nodes[10].thumbnails->primary.delay_timer == 1
                     && mui->status_bar.delay_timer == 5);
            }
            nodes[24].thumbnails->primary.delay_timer = 1;
            gfx_thumbnail_reset(&nodes[12].thumbnails->secondary);
            menu_st->selection_ptr = 36;
            materialui_render(mui, mui->last_dims, false);
            CHECK("desktop jump skips unrelated rows and ticks old sidebar once",
                  nodes[24].thumbnails->primary.delay_timer == 1
                  && nodes[12].thumbnails->secondary.delay_timer == 1);
            CHECK("desktop selection change retires previous neighbours",
                  nodes[11].thumbnails->primary.status == GFX_THUMBNAIL_STATUS_UNKNOWN
                  && nodes[13].thumbnails->secondary.status == GFX_THUMBNAIL_STATUS_UNKNOWN);
            nodes[24].thumbnails->primary.delay_timer = 1;
            gfx_thumbnail_reset(&nodes[12].thumbnails->secondary);
            materialui_render(mui, mui->last_dims, false);
            CHECK("desktop skips idle rows while retaining previous sidebar",
                  mui->desktop_thumbnail_last_selection == 12
                  && nodes[12].thumbnails->primary.status == GFX_THUMBNAIL_STATUS_MISSING
                  && nodes[12].thumbnails->secondary.delay_timer == 1
                  && nodes[24].thumbnails->primary.delay_timer == 1);
            gfx_thumbnail_set_missing(&nodes[36].thumbnails->primary);
            gfx_thumbnail_set_missing(&nodes[36].thumbnails->secondary);
            materialui_render(mui, mui->last_dims, false);
            materialui_render(mui, mui->last_dims, false);
            CHECK("desktop retires previous sidebar after artwork changes",
                  mui->desktop_thumbnail_last_selection == 36
                  && nodes[12].thumbnails->primary.status == GFX_THUMBNAIL_STATUS_UNKNOWN);
            CHECK("desktop sidebar retirement preserves the idle range",
                  nodes[24].thumbnails->primary.delay_timer == 1
                  && !nodes[12].thumbnails->secondary.delay_timer);
            gfx_thumbnail_reset(&nodes[36].thumbnails->secondary);
            menu_st->selection_ptr = 37;
            materialui_render(mui, mui->last_dims, false);
            CHECK("desktop adjacent move ticks overlapping preload once",
                  nodes[36].thumbnails->secondary.delay_timer == 1
                  && !nodes[35].thumbnails->primary.delay_timer
                  && nodes[24].thumbnails->primary.delay_timer == 1);
            menu_st->selection_ptr = 47;
            materialui_render(mui, mui->last_dims, false);
            gfx_thumbnail_set_missing(&nodes[46].thumbnails->primary);
            menu_st->selection_ptr = 0;
            materialui_render(mui, mui->last_dims, false);
            CHECK("desktop wrap retires the last preload and retains a separate sidebar",
                  nodes[46].thumbnails->primary.status == GFX_THUMBNAIL_STATUS_UNKNOWN
                  && mui->desktop_thumbnail_last_selection == 36
                  && nodes[36].thumbnails->secondary.delay_timer == 3);
            menu_st->selection_ptr = 47;
            materialui_render(mui, mui->last_dims, false);
            CHECK("desktop reverse wrap preserves the viewport",
                  mui->first_onscreen_entry == 0 && mui->last_onscreen_entry < 10
                  && nodes[24].thumbnails->primary.delay_timer == 1);
            {
               static const float offsets[] = { 2048.0f, 2015.5f, 64.25f, 0.0f };
               size_t step;
               for (step = 0; step < ARRAY_SIZE(offsets); step++)
               {
                  size_t top, bottom;
                  mui->scroll_y = offsets[step];
                  nodes[20].thumbnails->primary.delay_timer = 1;
                  materialui_render(mui, mui->last_dims, false);
                  top = mui->first_onscreen_entry;
                  bottom = mui->last_onscreen_entry;
                  CHECK("desktop scroll skips distant rows",
                        nodes[20].thumbnails->primary.delay_timer == 1);
                  mui->thumbnail_scan_size = 0;
                  materialui_render(mui, mui->last_dims, false);
                  CHECK("desktop scroll matches full scan bounds",
                        top == mui->first_onscreen_entry && bottom == mui->last_onscreen_entry);
               }
            }
            menu_st->selection_ptr = saved_selection;
         }
         mui->desktop_thumbnail_last_selection = previous;
         mui->status_bar.last_selected = last_selected;
         mui->status_bar.delay_timer = timer;
         mui->thumbnail_stream_delay = delay;
         anim_get_ptr()->delta_time = delta;
      }
      materialui_render_process_entry = materialui_render_process_entry_playlist_thumb_list;
      mui->thumbnail_scan_size = 0;
      for (i = 0; i < rows->size; i++)
      {
         nodes[i].layout.y = (i / 2) * 128 + (i % 2) * 48;
         nodes[i].layout.entry_height = i % 2 ? 80 : 48;
      }
      mui->scroll_y = 32 * 64;
      materialui_render(mui, mui->last_dims, false);
      nodes[32].thumbnails->primary.delay_timer = 1;
      nodes[24].thumbnails->primary.delay_timer = 1;
      mui->scroll_y = 48.5f;
      materialui_render(mui, mui->last_dims, false);
      CHECK("variable height stream skips gap and releases old viewport",
            mui->first_onscreen_entry == 1 && mui->last_onscreen_entry < 16
            && !nodes[32].thumbnails->primary.delay_timer
            && nodes[24].thumbnails->primary.delay_timer == 1);
      {
         float delta = anim_get_ptr()->delta_time;
         anim_get_ptr()->delta_time = 1;
         gfx_thumbnail_reset(&nodes[2].thumbnails->primary);
         mui->scroll_y = 128;
         materialui_render(mui, mui->last_dims, false);
         CHECK("overlapping stream rows advance once",
               mui->first_onscreen_entry == 2
               && nodes[2].thumbnails->primary.delay_timer == 1
               && !nodes[1].thumbnails->primary.delay_timer);
         anim_get_ptr()->delta_time = delta;
      }
      mui->playlist = playlist;
      materialui_render_process_entry = process;
      *rows = saved;
      menu_st->entries.begin = begin;
      mui->flags = flags;
      mui->content_height = height;
      mui->scroll_y = scroll;
      mui->first_onscreen_entry = first;
      mui->last_onscreen_entry = last;
      mui->thumbnail_scan_size = 0;
   }
cleanup:
   if (nodes)
      for (i = 0; i < 64; i++)
         if (nodes[i].thumbnails)
            materialui_release_images(&nodes[i]);
   free(nodes);
   free(items);
}

static void test_shortened_playlist_refresh(materialui_handle_t *mui)
{
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
   menu_rows_t saved = *rows;
   struct menu_row items[2] = {{0}};
   materialui_node_t *nodes = (materialui_node_t*)calloc(2, sizeof(*nodes) + sizeof(materialui_thumbnails_t));

   size_t first = mui->first_onscreen_entry, last = mui->last_onscreen_entry;
   enum materialui_list_view_type view = mui->list_view_type;
   bool preserve = mui->preserve_scroll_on_compute;
   CHECK("allocate thumbnail refresh rows", nodes);
   if (!nodes)
      return;
   nodes[0].thumbnails = (materialui_thumbnails_t*)(nodes + 2);
   nodes[1].thumbnails = nodes[0].thumbnails + 1;
   /* Keep a sentinel in the old second slot after shrinking the list. */
   items[0].userdata = &nodes[0];
   items[1].userdata = &nodes[1];
   rows->list = items;
   rows->size = 1;
   mui->first_onscreen_entry = 0;
   mui->last_onscreen_entry = 1;
   mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL;
   nodes[0].thumbnails->primary.file_hash = 1;
   nodes[1].thumbnails->primary.file_hash = 2;
   materialui_refresh_thumbnail_image(mui, 0, MENU_THUMBNAIL_REFRESH_CONTENT);
   CHECK("thumbnail refresh stops at the shortened playlist",
         !nodes[0].thumbnails->primary.file_hash && nodes[1].thumbnails->primary.file_hash == 2);
   mui->list_view_type = MUI_LIST_VIEW_PLAYLIST_THUMB_LIST_SMALL;
   nodes[0].thumbnails->primary.file_hash = 3;
   materialui_refresh_thumbnail_image(mui, 1, MENU_THUMBNAIL_REFRESH_CONTENT);
   CHECK("a removed row cannot refresh the surviving thumbnail",
         nodes[0].thumbnails->primary.file_hash == 3);
   *rows = saved;
   mui->first_onscreen_entry = first;
   mui->last_onscreen_entry = last;
   mui->list_view_type = view;
   mui->preserve_scroll_on_compute = preserve;
   free(nodes);
}

#endif

#if (defined(TEST_MATERIALUI) || defined(TEST_OZONE)) && defined(HAVE_THREADS)
#define TEST_WORKER_UPLOADS
/* The wrapper takes its own poke interface during initialization.
 * Its uploads cannot use the main thread's memory_texture counters. */
static retro_atomic_int_t worker_enabled, worker_uploads, worker_pixels;
static video_poke_interface_t worker_poke;

static uintptr_t worker_texture(void *video, void *data, bool threaded,
      enum texture_filter_type filter)
{
   static uintptr_t handle;
   const struct texture_image *img = (const struct texture_image*)data;
   size_t i;
   (void)video; (void)threaded; (void)filter;
   if (!retro_atomic_load_acquire_int(&worker_enabled)
         || !img || !img->pixels || !img->width || !img->height)
      return 0;
   for (i = 0; i < (size_t)img->width * img->height; i++)
      if (img->pixels[i])
      {
         retro_atomic_store_release_int(&worker_pixels, 1);
         break;
      }
   retro_atomic_fetch_add_int(&worker_uploads, 1);
   return ++handle;
}

static void worker_get_poke(void *data, const video_poke_interface_t **poke)
{
   (void)data;
   *poke = &worker_poke;
}

static void poll_texture_uploads(void)
{
   video_thread_async_poll();
   uploads += retro_atomic_exchange_int(&worker_uploads, 0);
   uploaded_pixels |= retro_atomic_exchange_int(&worker_pixels, 0);
}
#endif

#ifdef TEST_MATERIALUI
static void wait_playlist_artwork(materialui_playlist_icon_t *icon)
{
   unsigned i;
   for (i = 0; i < 2000 && icon->image &&
         (icon->image->decoding || icon->image->inflight); i++)
   {
      task_queue_check();
#ifdef HAVE_THREADS
      poll_texture_uploads();
#endif
      retro_sleep(1);
   }
}

static void test_submit_playlist_icons(materialui_handle_t *mui, const char *dir)
{
   char path[PATH_MAX_LENGTH];
   strlcpy(path, dir, sizeof(path));
   materialui_submit_playlist_icons(mui, path, sizeof(path));
}

static void test_playlist_icon_cache(materialui_handle_t *mui, const char *dir)
{
   static const char *names[] = {"Alpha.lpl", "Arcade_favorites.lpl", "Middle.Dot.lpl", "Zulu.lpl"};
   materialui_playlist_icons_t saved = mui->textures.playlist;
   materialui_playlist_icons_t *cache = &mui->textures.playlist;
   materialui_node_t node = {0};
   unsigned pass, i;

   if (!dir)
      return;
   {
      char artwork[sizeof("Middle.Dot.png")];
      CHECK("playlist artwork preserves dots and replaces uppercase extensions",
            materialui_playlist_artwork_name(artwork, sizeof(artwork), "Middle.Dot.LPL")
            && string_is_equal(artwork, "Middle.Dot.png"));
      CHECK("short artwork buffers leave the previous filename intact",
            !materialui_playlist_artwork_name(artwork, sizeof(artwork) - 1, "Other.Name.lpl")
            && !materialui_playlist_artwork_name(artwork, 4, "A.lpl")
            && string_is_equal(artwork, "Middle.Dot.png"));
   }
   cache->names = NULL;
   cache->icons = NULL;
   cache->size  = 0;
   for (pass = 0; pass < 2; pass++)
   {
      materialui_refresh_playlist_icon_list(mui, dir, true, true);
      CHECK("playlist icon cache excludes history and favorites",
            cache->size == ARRAY_SIZE(names));
      for (i = 0; i < ARRAY_SIZE(names); i++)
      {
         node.layout.icon_type = MUI_ICON_TYPE_INTERNAL;
         materialui_set_playlist_icon_by_name(mui, &node, names[i]);
         CHECK("playlist path resolves to the matching sorted icon",
               node.layout.icon_type == MUI_ICON_TYPE_PLAYLIST
               && node.layout.icon_texture_index == i && i < cache->size
               && string_is_equal(cache->icons[i].playlist_file, names[i]));
      }
      node.layout.icon_type = MUI_ICON_TYPE_INTERNAL;
      node.layout.icon_texture_index = MUI_TEXTURE_PLAYLIST;
      materialui_set_playlist_icon_by_name(mui, &node, "alpha.lpl");
      materialui_set_playlist_icon_by_name(mui, &node, "Missing.lpl");
      CHECK("unmatched playlist names retain the default icon",
            node.layout.icon_type == MUI_ICON_TYPE_INTERNAL
            && node.layout.icon_texture_index == MUI_TEXTURE_PLAYLIST);
   }
   if (cache->size == ARRAY_SIZE(names))
   {
      gfx_surface_t fallback = {0};
      gfx_surface_t custom = {0};
      gfx_surface_t *saved_icon = mui->textures.list[MUI_TEXTURE_PLAYLIST];
      materialui_playlist_icon_t *icon = &cache->icons[1];
      mui->textures.list[MUI_TEXTURE_PLAYLIST] = &fallback;
      CHECK("standard playlist reserves space before icon upload",
            materialui_reserve_playlist_icon(&node.layout));
      materialui_set_playlist_icon_by_name(mui, &node, names[1]);
      CHECK("custom playlist keeps its column while both textures are missing",
            !materialui_get_playlist_icon(mui, node.layout.icon_texture_index)
            && materialui_reserve_playlist_icon(&node.layout));
      node.layout.icon_type = MUI_ICON_TYPE_NONE;
      CHECK("iconless rows keep their full text width",
            !materialui_reserve_playlist_icon(&node.layout));
      fallback.handle = (uintptr_t)&fallback;
      CHECK("missing playlist artwork uses the standard icon",
            materialui_get_playlist_icon(mui, 1) == fallback.handle);
      icon->image = &custom;
      CHECK("pending playlist artwork keeps the standard icon",
            materialui_get_playlist_icon(mui, 1) == fallback.handle);
      custom.handle = (uintptr_t)&custom;
      CHECK("ready playlist artwork replaces the standard icon",
            materialui_get_playlist_icon(mui, 1) == custom.handle);
      CHECK("out-of-range playlist index uses the standard icon",
            materialui_get_playlist_icon(mui, (unsigned)cache->size) == fallback.handle);
      custom.handle = 0;
      CHECK("lost playlist texture restores the standard icon",
            materialui_get_playlist_icon(mui, 1) == fallback.handle);
      icon->image = NULL;
      mui->textures.list[MUI_TEXTURE_PLAYLIST] = saved_icon;
   }
   {
      settings_t *settings = config_get_ptr();
      bool mip = settings->bools.menu_texture_mipmapping;
      char artwork_dir[PATH_MAX_LENGTH];
      artwork_dir[0] = 0;
      fill_pathname_application_special(artwork_dir, sizeof(artwork_dir),
            APPLICATION_SPECIAL_DIRECTORY_ASSETS_OZONE_ICONS);
      CHECK("MaterialUI resolves shared icon directory", *artwork_dir);
      {
         strlcpy(artwork_dir, dir, sizeof(artwork_dir));
         for (pass = 0; pass < 2; pass++)
         {
            settings->bools.menu_texture_mipmapping = pass != 0;
            test_submit_playlist_icons(mui, artwork_dir);
            for (i = 0; i < cache->size; i++)
               CHECK("playlist artwork uses this reset's filter",
                     cache->icons[i].image && cache->icons[i].image->filter ==
                     (pass ? TEXTURE_FILTER_MIPMAP_LINEAR : TEXTURE_FILTER_LINEAR));
            materialui_context_destroy_playlist_icons(mui);
         }
         if (cache->size == ARRAY_SIZE(names))
         {
            /* Leave exactly enough room for Zulu.png and its terminator. */
            size_t prefix = sizeof(artwork_dir) - sizeof("Zulu.png");
            if (!native_gpu)
            {
               materialui_playlist_icon_t *first = &cache->icons[0];
               gfx_surface_t *old = gfx_surface_still(&first->image, TEXTURE_FILTER_LINEAR);
               CHECK("allocate prior playlist artwork", old);
               if (old)
               {
                  /* The memory video driver accepts synthetic handles.
                   * The fixture directory contains playlists but no PNGs. */
                  old->handle = 42;
                  test_submit_playlist_icons(mui, artwork_dir);
                  wait_playlist_artwork(first);
                  CHECK("missing replacement artwork falls back after decode",
                        first->image && !first->image->decoding && !first->image->handle
                        && materialui_get_playlist_icon(mui, 0) ==
                           GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_PLAYLIST]));
#ifdef HAVE_RPNG
                  {
                     unsigned saved_uploads = uploads;
                     uint32_t saved_pixels = uploaded_pixels;
                     uint32_t saved_hash = media_archive_upload_hash;
                     fill_pathname_join(artwork_dir, dir, "art",
                           sizeof(artwork_dir));
                     test_submit_playlist_icons(mui, artwork_dir);
                     wait_playlist_artwork(first);
                     CHECK("a real PNG replaces the fallback after a missing icon",
                           first->image && !first->image->decoding && first->image->handle
                           && first->image->dims == VIDEO_SCALE_PACK(2, 1)
                           && materialui_get_playlist_icon(mui, 0) == first->image->handle);
                     strlcpy(artwork_dir, dir, sizeof(artwork_dir));
                     test_submit_playlist_icons(mui, artwork_dir);
                     wait_playlist_artwork(first);
                     CHECK("returning to the empty directory clears the uploaded PNG",
                           first->image && !first->image->decoding && !first->image->handle);
                     /* Replace a valid PNG before pumping either completion.
                      * The newer miss must win regardless of decode order. */
                     fill_pathname_join(artwork_dir, dir, "art",
                           sizeof(artwork_dir));
                     test_submit_playlist_icons(mui, artwork_dir);
                     strlcpy(artwork_dir, dir, sizeof(artwork_dir));
                     test_submit_playlist_icons(mui, artwork_dir);
                     CHECK("superseded PNG and replacement are both pending",
                           first->image && first->image->decoding == 2);
                     wait_playlist_artwork(first);
                     CHECK("superseded PNG cannot replace the fallback",
                           first->image && !first->image->decoding && !first->image->handle
                           && materialui_get_playlist_icon(mui, 0) ==
                              GFX_SURFACE_HANDLE(mui->textures.list[MUI_TEXTURE_PLAYLIST]));
                     /* Keep later movie upload assertions independent. */
                     uploads = saved_uploads;
                     uploaded_pixels = saved_pixels;
                     media_archive_upload_hash = saved_hash;
                  }
#endif
               }
            }
            /* A reset can replace an earlier request before it completes. */
            test_submit_playlist_icons(mui, artwork_dir);
            CHECK("prior artwork requests exist before the directory changes",
                  cache->icons[0].image && cache->icons[3].image);
            memset(artwork_dir, 'a', prefix);
            artwork_dir[prefix - 1] = '/';
            artwork_dir[prefix] = '\0';
            test_submit_playlist_icons(mui, artwork_dir);
            CHECK("oversized artwork paths are skipped without losing later icons",
                  !cache->icons[0].image && !cache->icons[1].image
                  && !cache->icons[2].image && cache->icons[3].image);
            artwork_dir[0] = '\0';
            test_submit_playlist_icons(mui, artwork_dir);
            CHECK("clearing the artwork directory drops the last pending icon",
                  !cache->icons[3].image);
            materialui_context_destroy_playlist_icons(mui);
         }
#ifdef HAVE_RPNG
         if (!native_gpu && cache->size == ARRAY_SIZE(names))
         {
            unsigned saved_uploads = uploads;
            uint32_t saved_pixels = uploaded_pixels;
            uint32_t saved_hash = media_archive_upload_hash;
            fill_pathname_join(artwork_dir, dir, "art", sizeof(artwork_dir));
            test_submit_playlist_icons(mui, artwork_dir);
            CHECK("old playlist artwork is pending at rebuild",
                  cache->icons[0].image && cache->icons[0].image->decoding);
            materialui_refresh_playlist_icon_list(mui, artwork_dir, true, true);
            test_submit_playlist_icons(mui, artwork_dir);
            for (i = 0; i < cache->size; i++)
               wait_playlist_artwork(&cache->icons[i]);
            CHECK("reordered playlists keep artwork with its filename",
                  cache->size == 2
                  && string_is_equal(cache->icons[0].playlist_file, "Aardvark.lpl")
                  && string_is_equal(cache->icons[1].playlist_file, "Alpha.lpl")
                  && cache->icons[0].image && !cache->icons[0].image->decoding
                  && !cache->icons[0].image->handle
                  && cache->icons[1].image && cache->icons[1].image->handle);
            CHECK("retired cache does not upload a second PNG", uploads == saved_uploads + 1);
            materialui_context_destroy_playlist_icons(mui);
            uploads = saved_uploads;
            uploaded_pixels = saved_pixels;
            media_archive_upload_hash = saved_hash;
         }
#endif
         settings->bools.menu_texture_mipmapping = mip;
         gfx_display_texture_filter();
      }
   }
   materialui_refresh_playlist_icon_list(mui, dir, true, false);
   CHECK("disabling playlist icons clears the cache", !cache->icons && !cache->size);
   {
      static const char *paths[] = {
         "image_history/content_history.lpl", "content_favorites.lpl",
         "content_image_history.lpl", "content_music_history.lpl",
         "content_video_history.lpl", "music_history_backup_history.lpl",
         "image_history_video_history.lpl", "Alpha.lpl", "nested/Arcade_favorites.lpl"
      };
      static const unsigned expected[] = {
         MUI_TEXTURE_HISTORY, MUI_TEXTURE_ADD_TO_FAVORITES,
         MUI_TEXTURE_IMAGE, MUI_TEXTURE_MUSIC, MUI_TEXTURE_VIDEO,
         MUI_TEXTURE_HISTORY, MUI_TEXTURE_VIDEO, MUI_TEXTURE_PLAYLIST, MUI_TEXTURE_PLAYLIST
      };
      menu_rows_t rows = {0};
      settings_t *settings = config_get_ptr();
      bool icons = settings->bools.menu_materialui_icons_enable;
      settings->bools.menu_materialui_icons_enable = true;
      for (i = 0; i < ARRAY_SIZE(paths); i++)
      {
         materialui_node_t *item;
         if (!menu_rows_append(&rows, paths[i], "", MENU_SETTING_ACTION, 0, 0))
            break;
         materialui_list_insert(mui, &rows, paths[i],
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LIST),
               "", i, MENU_SETTING_ACTION);
         item = (materialui_node_t*)rows.list[i].userdata;
         CHECK(paths[i], item && item->layout.icon_type == MUI_ICON_TYPE_INTERNAL
               && item->layout.icon_texture_index == expected[i]);
      }
      CHECK("all playlist manager rows installed", i == ARRAY_SIZE(paths));
      if (i == ARRAY_SIZE(paths))
      {
         materialui_node_t *item;
         size_t last = rows.size - 1;
         materialui_refresh_playlist_icon_list(mui, dir, true, true);
         materialui_list_insert(mui, &rows, paths[last],
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LIST),
               "", last, MENU_SETTING_ACTION);
         item = (materialui_node_t*)rows.list[last].userdata;
         CHECK("custom favorites playlist uses its own artwork",
               item && item->layout.icon_type == MUI_ICON_TYPE_PLAYLIST
               && item->layout.icon_texture_index < cache->size
               && string_is_equal(cache->icons[item->layout.icon_texture_index].playlist_file,
                  "Arcade_favorites.lpl"));
         materialui_list_insert(mui, &rows, "nested/Middle.Dot.lpl",
               "", "", last, FILE_TYPE_PLAYLIST_COLLECTION);
         item = (materialui_node_t*)rows.list[last].userdata;
         CHECK("collection paths resolve to the same sorted icon cache",
               item && item->layout.icon_type == MUI_ICON_TYPE_PLAYLIST
               && item->layout.icon_texture_index == 2);
         materialui_free_playlist_icon_list(mui);
      }
      menu_rows_deinitialize(&rows);
      settings->bools.menu_materialui_icons_enable = icons;
   }
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
      settings_t *settings = config_get_ptr();
      bool enabled = settings->bools.menu_materialui_playlist_icons_enable;
      unsigned refresh = MENU_ST_FLAG_PREVENT_POPULATE | MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      unsigned saved_refresh = menu_st->flags & refresh;
      settings->bools.menu_materialui_playlist_icons_enable = false;
      menu_st->flags &= ~refresh;
      {
         enum filebrowser_enums saved_type = filebrowser_get_type();
         uint32_t saved_flags = mui->flags;
         mui->flags = (saved_flags & ~MUI_FLAG_IS_PLAYLISTS_TAB) | MUI_FLAG_IS_FILE_LIST;
         filebrowser_set_type(FILEBROWSER_SELECT_FILE);
         materialui_environ(MENU_ENVIRON_RESET_HORIZONTAL_LIST, NULL, mui);
         CHECK("icon reset leaves the file browser alone", !(menu_st->flags & refresh));
         menu_st->flags &= ~refresh;
         filebrowser_set_type(FILEBROWSER_SELECT_COLLECTION);
         materialui_environ(MENU_ENVIRON_RESET_HORIZONTAL_LIST, NULL, mui);
         CHECK("icon reset refreshes collection picker rows",
               (menu_st->flags & refresh) == refresh);
         filebrowser_set_type(saved_type);
         mui->flags = saved_flags;
         menu_st->flags &= ~refresh;
      }
      if (menu_rows_append(stack, "",
               msg_hash_to_str(MENU_ENUM_LABEL_DEFERRED_PLAYLIST_MANAGER_LIST),
               MENU_SETTING_ACTION, 0, 0))
      {
         materialui_environ(MENU_ENVIRON_RESET_HORIZONTAL_LIST, NULL, mui);
         CHECK("icon reset refreshes visible Playlist Manager rows",
               (menu_st->flags & refresh) == refresh);
         menu_rows_pop(stack, NULL);
      }
      else
         CHECK("install Playlist Manager stack entry", false);
      menu_st->flags = (menu_st->flags & ~refresh) | saved_refresh;
      settings->bools.menu_materialui_playlist_icons_enable = enabled;
   }
   *cache = saved;
}
#endif

static unsigned wheel_actions, wheel_scrolls;
static int count_wheel_action(void *data, struct menu_row_view *entry, size_t i, enum menu_action action)
{
   if (action == MENU_ACTION_LEFT || action == MENU_ACTION_RIGHT
         || action == MENU_ACTION_UP || action == MENU_ACTION_DOWN)
      wheel_actions++;
   return 0;
}

static bool count_wheel_scroll(void *data, int notches)
{
   wheel_scrolls++;
   return true;
}

static void test_wheel_input(struct menu_state *menu_st, unsigned flags)
{
   menu_st->input_pointer_hw_state.flags = flags;
   menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
         config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
}

static void test_keyboard_wheel(struct menu_state *menu_st)
{
   const menu_ctx_driver_t *original = menu_st->driver_ctx;
   menu_ctx_driver_t driver = *original;
   unsigned saved_hw = menu_st->input_pointer_hw_state.flags;
   unsigned saved_type = menu_st->input_state.pointer.type;

   driver.entry_action = count_wheel_action;
   driver.wheel_scroll = count_wheel_scroll;
   menu_st->driver_ctx = &driver;
   menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
   menu_st->flags |= MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
   wheel_actions = wheel_scrolls = 0;
   test_wheel_input(menu_st, MENU_INP_PTR_FLG_PRESS_LEFT | MENU_INP_PTR_FLG_PRESS_UP);
   test_wheel_input(menu_st, MENU_INP_PTR_FLG_PRESS_RIGHT | MENU_INP_PTR_FLG_PRESS_DOWN);
   CHECK("keyboard blocks wheel navigation on both axes", !wheel_actions && !wheel_scrolls);
   menu_st->flags &= ~MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
   test_wheel_input(menu_st, MENU_INP_PTR_FLG_PRESS_RIGHT);
   CHECK("held tilt stays inert when the keyboard closes", !wheel_actions && !wheel_scrolls);
   test_wheel_input(menu_st, 0);
   test_wheel_input(menu_st, MENU_INP_PTR_FLG_PRESS_LEFT | MENU_INP_PTR_FLG_PRESS_DOWN);
   CHECK("fresh wheel and tilt input resume after release",
         wheel_actions == 1 && wheel_scrolls == 1);
   test_wheel_input(menu_st, 0);
   menu_st->input_pointer_hw_state.flags = saved_hw;
   menu_st->input_state.pointer.type = saved_type;
   menu_st->driver_ctx = original;
}

static uintptr_t memory_texture(void *video, void *data, bool threaded,
      enum texture_filter_type filter)
{
   const struct texture_image *image = (const struct texture_image*)data;
   size_t i;
   (void)video; (void)threaded; (void)filter;
   if (!image || !image->pixels || !image->width || !image->height) return 0;
   media_archive_upload_hash = media_archive_hash(image->pixels, (size_t)image->width * image->height * 4);
   for (i=0;i<(size_t)image->width*image->height;i++) uploaded_pixels|=image->pixels[i];
   return ++uploads;
}
static void memory_unload(void *data, bool threaded, uintptr_t id)
{ (void)data; (void)threaded; (void)id; }

static void render(struct menu_state *menu_st)
{
   unsigned dims=native_gpu?video_driver_get_ui_dims():VIDEO_SCALE_PACK(640,480);
#ifdef TEST_WORKER_UPLOADS
   if (!native_gpu)
      poll_texture_uploads();
#endif
   if(native_gpu)menu_st->current_time_us=cpu_features_get_time_usec();
   else menu_st->current_time_us+=1000;
   if(native_gpu || getenv("MEDIA_TEST_MUSIC_ART"))
      gfx_animation_update(menu_st->current_time_us,false,1.0f,dims);
   menu_st->driver_ctx->render(menu_st->userdata,dims,false);
   if(native_gpu)
   {
      video_driver_state_t *video=video_state_get_ptr();
      if(menu_st->driver_ctx->set_texture)
         menu_st->driver_ctx->set_texture(menu_st->userdata);
      if(video->poke&&video->poke->set_texture_enable)
         video->poke->set_texture_enable(video->data,true,false);
      video_driver_frame(native_background,320,240,320*sizeof(uint32_t));
      if (config_get_ptr()->bools.audio_enable)
         audio_driver_menu_sample(false);
   }
}

#ifdef TEST_MATERIALUI
/* Dismiss the dialog while the original press is still held. Leave
 * release to the caller so the next tap can arrive before another frame. */
static void interrupt_media_press(struct menu_state *menu_st)
{
   menu_handle_t *menu = menu_st->driver_data;
   const char *saved_text = menu->menu_state_text;
   uint64_t saved_state = menu->state;
   menu->menu_state_text = "Help";
   BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
   menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   render(menu_st);
   menu->menu_state_text = saved_text;
   menu->state = saved_state;
   menu_st->input_state.pointer.flags = 0;
}
#endif

static void render_subtitles(struct menu_state *menu_st)
{
   render(menu_st);
   /* Null video has no frame callback; exercise the shared draw stage. */
   if (!native_gpu)
   {
      test_viewer_t *viewer = (test_viewer_t*)menu_st->userdata;
      menu_media_controls_frame(&viewer->media, false);
      menu_media_controls_draw(&viewer->media, disp_get_ptr(), NULL,
            VIDEO_SCALE_PACK(640, 480), NULL);
   }
}

#include "native_media_capture.h"
static uint32_t test_archive_picture(struct menu_state *menu_st)
{
   test_viewer_t *v = (test_viewer_t*)menu_st->userdata;
   gfx_thumbnail_t *thumbnail = test_thumbnail(v);
   uint32_t hash = 0;
#if !defined(TEST_MATERIALUI)
   const char *path = menu_st->thumbnail_path_data->content_path;
   thumbnail = gfx_thumbnail_has_file(&v->thumbnails.left, path)
      ? &v->thumbnails.left : &v->thumbnails.right;
   if (!gfx_thumbnail_has_file(thumbnail, path)) return 0;
#endif
   if (retro_atomic_load_acquire_int(&thumbnail->status) == GFX_THUMBNAIL_STATUS_MISSING) return UINT32_MAX;
   if (!test_showing(v) || (native_gpu && !test_fade_ready(v)) || !thumbnail->texture
         || retro_atomic_load_acquire_int(&thumbnail->status) != GFX_THUMBNAIL_STATUS_AVAILABLE) return 0;
   if (native_gpu) return media_native_capture(&hash, -1) ? hash : 0;
   return media_archive_upload_hash;
}

#include "shader_media_test.h"
#include "win32_modal_test.h"
#include "subtitle_media_test.h"
#include "audio_media_test.h"

#include "folder_playback_test.h"
#include "external_settings_test.h"
#include "media_cadence_test.h"
#include "statusbars_test.h"
#include "wallpaper_pick_test.h"
#include "history_image_test.h"
#include "mixed_navigation_test.h"
#ifdef _WIN32
static bool test_current_visible(struct menu_state *menu_st)
{
   test_viewer_t *viewer = (test_viewer_t*)menu_st->userdata;
   if (!test_showing(viewer) || !test_thumbnail(viewer)->texture)
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      fprintf(stderr, "modal image unavailable: shown=%u selection=%lu path=%s texture=%lu status=%u\n",
            test_showing(viewer), (unsigned long)menu_st->selection_ptr,
            menu_st->selection_ptr < list->size ? list->list[menu_st->selection_ptr].path : "none",
            (unsigned long)test_thumbnail(viewer)->texture, test_thumbnail(viewer)->status);
      return false;
   }
   return true;
}
#endif

static bool test_current_target(struct menu_state *menu_st,
      gfx_media_target_t *target)
{
   test_viewer_t *viewer = (test_viewer_t *)menu_st->userdata;
   *target = viewer->media.controls.target;
   return target->user && target->state;
}

#ifdef MEDIA_TEST_MUSIC
static bool test_music_art_ready(struct menu_state *menu_st)
{
   test_viewer_t *v = (test_viewer_t*)menu_st->userdata;
   gfx_thumbnail_t *t = test_thumbnail(v);
#if !defined(TEST_MATERIALUI) && !defined(TEST_XMB)
   /* Null video has no frame callback to publish bar visibility. */
   if (!native_gpu)
      v->show_thumbnail_bar = (v->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR) != 0;
#endif
   return !test_showing(v) && t->texture && !t->music_player && !t->anim_sess;
}
#endif
#include "music_media_test.h"

static int test_folder_stage(void *data)
{
   test_viewer_t *viewer = (test_viewer_t*)data;
   gfx_thumbnail_t *thumbnail = test_thumbnail(viewer);
   gfx_anim_preview_t *session = (gfx_anim_preview_t*)thumbnail->anim_sess;
   if (thumbnail->flags & GFX_THUMB_FLAG_MEDIA_ENDED) return 2;
   if (session && session->path && thumbnail->texture)
   {
      if (!strncmp(path_basename(session->path), "episode10.", 10)) return 1;
      if (!strncmp(path_basename(session->path), "episode2.", 9)) return 3;
   }
   return thumbnail->anim_player ? 0 : 2;
}
static bool test_folder_shown(void *data)
{
   return test_showing((test_viewer_t*)data);
}
static bool test_history_ready(void *data)
{
   return test_thumbnail((test_viewer_t*)data)->texture != 0;
}
static const char *test_history_image(void *data)
{
#if defined(TEST_MATERIALUI)
   return ((test_viewer_t*)data)->browser_path;
#else
   (void)data;
   return menu_state_get_ptr()->thumbnail_path_data->content_path;
#endif
}
#if !defined(TEST_MATERIALUI) && !defined(TEST_XMB)
/* Ozone's Images tab: a sidebar tab at depth 1 */
static bool test_history_tab(void *data)
{
   test_viewer_t *v = (test_viewer_t*)data;
   size_t i;
   for (i = 0; i <= v->system_tab_end; i++)
      if (v->tabs[i] == OZONE_SYSTEM_TAB_IMAGES)
      {
         ozone_go_to_sidebar(v, true, (uintptr_t)v);
         ozone_sidebar_goto(v, i);
         return true;
      }
   return false;
}
#else
#define test_history_tab NULL
#endif

/* The row @label (@enum_idx, @type) gets the pad icon */
#if defined(TEST_MATERIALUI)
static bool test_pad_icon(test_viewer_t *v, enum msg_hash_enums enum_idx,
      const char *label, unsigned type)
{
   struct menu_row item;
   menu_rows_t list;
   materialui_node_t *node;
   bool pad;
   test_viewer_t *mui = (test_viewer_t*)calloc(1, sizeof(*mui));
   (void)v;
   (void)enum_idx;
   if (!mui)
      return false;
   memset(&item, 0, sizeof(item));
   memset(&list, 0, sizeof(list));
   list.list     = &item;
   list.size     = 1;
   list.capacity = 1;
   materialui_list_insert(mui, &list, "", "", label, 0, type);
   node = (materialui_node_t*)item.userdata;
   pad  =   node
         && node->layout.icon_type          == MUI_ICON_TYPE_INTERNAL
         && node->layout.icon_texture_index == MUI_TEXTURE_CONTROLS;
   menu_rows_free_userdata(&list, 0);
   free(mui);
   return pad;
}
#elif defined(TEST_XMB)
static bool test_pad_icon(test_viewer_t *v, enum msg_hash_enums enum_idx,
      const char *label, unsigned type)
{
   gfx_surface_t pad;
   uintptr_t icon;
   test_viewer_t *xmb = (test_viewer_t*)calloc(1, sizeof(*xmb));
   (void)v;
   if (!xmb)
      return false;
   memset(&pad, 0, sizeof(pad));
   pad.handle = (uintptr_t)&pad;
   xmb->textures.list[XMB_TEXTURE_INPUT_SETTINGS] = &pad;
   icon = xmb_icon_get_id(xmb, NULL, NULL, enum_idx, "", label, type,
         false, false, 0, 0);
   free(xmb);
   return icon == pad.handle;
}
#else
static bool test_pad_icon(test_viewer_t *v, enum msg_hash_enums enum_idx,
      const char *label, unsigned type)
{
   unsigned i;
   uintptr_t icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_LAST];
   for (i = 0; i < OZONE_ENTRIES_ICONS_TEXTURE_LAST; i++)
      icons_tex[i] = i + 1;
   return ozone_entries_icon_get_texture(v, icons_tex, enum_idx, "",
         label, type, false)
      == icons_tex[OZONE_ENTRIES_ICONS_TEXTURE_INPUT_SETTINGS];
}
#endif

int main(int argc,char **argv)
{
   struct menu_state *menu_st;
   test_viewer_t *viewer;
   video_driver_state_t *video;
   const video_poke_interface_t *old_poke;
   static video_poke_interface_t poke;
   menu_rows_t *list,*stack;
   char *rarch_argv[6];
   static char directory[PATH_MAX_LENGTH];
   gfx_media_playback_state_t state;
   int tick;
   unsigned x,y,selection;
   bool seeking=true;
   const char *first_video = getenv("MEDIA_TEST_FIRST_VIDEO_US");
   int64_t first_video_us = first_video ? strtol(first_video, NULL, 10) : 0;
   bool folder = getenv("MEDIA_TEST_CONTINUOUS") != NULL;
   setvbuf(stdout, NULL, _IONBF, 0);
   if(argc!=3)return 2;
#ifdef MEDIA_TEST_MUSIC
   if (getenv("MEDIA_TEST_SILENT_AUDIO")) media_music_silent_sink();
#endif
   native_gpu=getenv("MEDIA_TEST_GPU")!=NULL;
#ifdef TEST_WORKER_UPLOADS
#ifdef TEST_MATERIALUI
   if (!native_gpu && getenv("MEDIA_TEST_PLAYLIST_ICONS"))
#else
   if (!native_gpu)
#endif
   {
      const video_poke_interface_t *original = NULL;
      video_null.poke_interface(NULL, &original);
      worker_poke = *original;
      worker_poke.load_texture = worker_texture;
      worker_poke.unload_texture = memory_unload;
      video_null.poke_interface = worker_get_poke;
   }
#endif
   config_file_set_io_default(config_file_io_filestream());rtime_init();retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE,NULL);frontend_driver_init_first(NULL);
   rarch_argv[0]=(char*)"retroarch";rarch_argv[1]=getenv("MEDIA_TEST_EXTERNAL")?argv[1]:(char*)"--menu";
   rarch_argv[2]=(char*)"--config";rarch_argv[3]=argv[2];
   if (getenv("MEDIA_TEST_SHADER_PRESET"))
   {
      rarch_argv[4] = (char*)"--set-shader";
      rarch_argv[5] = getenv("MEDIA_TEST_SHADER_PRESET");
   }
   if(!retroarch_main_init(getenv("MEDIA_TEST_SHADER_PRESET") ? 6 : 4,rarch_argv))return 1;
   if (!media_native_video_driver_ready())
   {
      main_exit(NULL);
      return 1;
   }
#ifdef _WIN32
   if (!media_native_modal_audio_ready())
   {
      main_exit(NULL);
      return 1;
   }
#endif
   retroarch_menu_running();menu_st=menu_state_get_ptr();
   CHECK("actual texture menu initialized",menu_st->driver_ctx&&!strcmp(menu_st->driver_ctx->ident,TEST_IDENT));
   if(failures){main_exit(NULL);return 1;}
   {
      gfx_display_t *display = disp_get_ptr();
      settings_t *cfg = config_get_ptr();
      unsigned dims = VIDEO_SCALE_PACK(1920, 1080);
      unsigned calls = display->stats.v[GFX_DISPLAY_STAT_TEXT_CALLS];
      float saved = cfg->floats.menu_scale_factor;
      bool automatic = cfg->bools.menu_widget_scale_auto;
      cfg->bools.menu_widget_scale_auto = true;
      cfg->floats.menu_scale_factor = 8.0f;
#if defined(TEST_MATERIALUI)
      CHECK("default display scale policy", !display->scale_policy);
#elif defined(TEST_XMB)
      CHECK("1080p pixel widget scale",
            gfx_display_get_dpi_scale(display, cfg, dims, true, true) == 8.0f);
#else
      CHECK("sidebar scale capped at one third of width",
            gfx_display_get_dpi_scale(display, cfg, dims, true, false)
            == 640.0f / SIDEBAR_WIDTH);
#endif
      cfg->floats.menu_scale_factor = saved;
      cfg->bools.menu_widget_scale_auto = automatic;
      gfx_display_draw_text(NULL, "", 0, 0, dims, 255, 0, 1, false, 0, false);
      gfx_display_draw_text(NULL, "hidden", 0, 0, dims, 0, 0, 1, false, 0, false);
      gfx_display_draw_text(NULL, "outside", -100, 0, dims, 255, 0, 1, false, 0, false);
      CHECK("invisible labels skip text submission",
            calls == display->stats.v[GFX_DISPLAY_STAT_TEXT_CALLS]);
   }
   viewer=(test_viewer_t*)menu_st->userdata;
#if defined(TEST_MATERIALUI)
   /* Material UI shows this row without the pad since f21d76e5. */
   CHECK("Port N Controls' Controllers row keeps Material UI's plain icon",!test_pad_icon(viewer,MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS,MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS_STR,MENU_SETTING_ACTION));
#else
   CHECK("Port N Controls' Controllers row has the pad icon",test_pad_icon(viewer,MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS,MENU_ENUM_LABEL_INPUT_PORT_CONTROLLERS_STR,MENU_SETTING_ACTION));
#endif
   CHECK("Plays As controller row has the pad icon",test_pad_icon(viewer,MENU_ENUM_LABEL_INPUT_PLAYS_AS,MENU_ENUM_LABEL_INPUT_PLAYS_AS_STR,MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN));
   video=video_state_get_ptr();old_poke=video->poke;
   if (!native_gpu)
   {
      poke.load_texture = memory_texture;
      poke.unload_texture = memory_unload;
      video->poke = &poke;
#ifdef TEST_WORKER_UPLOADS
      /* Exclude startup textures, just like the main-thread hook. */
      if (video_driver_thread_wrapper_active())
         retro_atomic_store_release_int(&worker_enabled, 1);
#endif
   }
   if (getenv("MEDIA_TEST_ARCHIVE_IMAGES"))
   {
#if defined(TEST_OZONE)
      viewer->flags &= ~OZONE_FLAG_CURSOR_IN_SIDEBAR;
#endif
      CHECK("ZIP image navigation", media_archive_images(menu_st, argv[1], render, test_archive_picture));
      goto media_test_done;
   }
   config_get_ptr()->bools.menu_thumbnail_preview_audio = getenv("MEDIA_TEST_MODAL_MODE") != NULL
      || getenv("MEDIA_TEST_AUDIO_TRACKS") != NULL;
#ifdef MEDIA_TEST_MUSIC
   if (getenv("MEDIA_TEST_MUSIC"))
   {
      CHECK("music visualizer uses existing menu audio", media_test_music(menu_st,
               argv[1], render, test_current_target, &viewer->media, test_music_art_ready));
      goto media_test_done;
   }
#endif
   if (getenv("MEDIA_TEST_HISTORY_IMAGE"))
   {
      fill_pathname_basedir(directory, argv[2], sizeof(directory));
      CHECK("Images entry opens in the viewer and Back returns to the list",
            media_history_image_check(menu_st, argv[1], directory,
               test_folder_shown, test_history_ready, test_history_image,
               test_history_tab,
               render, &viewer->media));
      video->poke = old_poke;
      main_exit(NULL);
      printf("history image: %u failure(s)\n", failures);
      return failures ? 1 : 0;
   }
   if (getenv("MEDIA_TEST_WALLPAPER_PICK"))
   {
      CHECK("Background browser picks the image",
            media_wallpaper_pick_check(menu_st, argv[1],
               test_folder_shown, render));
      video->poke = old_poke;
      main_exit(NULL);
      printf("wallpaper pick: %u failure(s)\n", failures);
      return failures ? 1 : 0;
   }
   if (getenv("MEDIA_TEST_EXTERNAL") || getenv("MEDIA_TEST_BROWSER_IMAGE"))
   {
      bool image = image_texture_get_type(argv[1]) != IMAGE_TYPE_MP4
         && image_texture_get_type(argv[1]) != IMAGE_TYPE_WEBM;
      bool first_frame = getenv("MEDIA_TEST_FIRST_FRAME") != NULL;
      bool startup_core_untouched = true;
      bool startup_readback = true;
      unsigned startup_frames = 0, startup_nonblack = 0;
      int startup_token = menu_driver_media_startup_token();
      if (getenv("MEDIA_TEST_STARTUP_FAILURE"))
      {
         CHECK("failed media releases startup presentation",
               media_startup_failure_check(menu_st, render));
         video->poke = old_poke;
         main_exit(NULL);
         return failures ? 1 : 0;
      }
      if (!getenv("MEDIA_TEST_EXTERNAL"))
         CHECK("image browser request accepted", menu_driver_media_open(argv[1]));
      if (first_frame)
      {
         /* Establish the first readable loading presentation before
          * pumping tasks that may publish the ready viewer at once. */
         for (tick = 0; tick < 32; tick++)
         {
            render(menu_st);
            if (media_native_startup_black(&startup_nonblack)) break;
            retro_sleep(1);
         }
         startup_readback = tick < 32;
         startup_frames++;
      }
      for (tick = 0; tick < 4000; tick++)
      {
         task_queue_check();
         viewer = (test_viewer_t *)menu_st->userdata;
         video = video_state_get_ptr();
         if (!native_gpu && video->poke != &poke)
         {
            old_poke = video->poke;
            video->poke = &poke;
         }
         menu_driver_iterate(menu_st, disp_get_ptr(), anim_get_ptr(),
               config_get_ptr(), MENU_ACTION_NOOP, cpu_features_get_time_usec());
         startup_core_untouched = !task_content_load_pending()
            && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY
            && startup_core_untouched;
         render(menu_st);
         if (test_showing(viewer) && test_thumbnail(viewer)->texture
               && (image || viewer->media.controls.target.user)
               && (!first_frame || test_fade_ready(viewer))) break;
         if (first_frame)
         {
            startup_readback = media_native_startup_black(&startup_nonblack)
               && startup_readback;
            startup_frames++;
         }
         retro_sleep(1);
      }
      CHECK("opened file reaches internal fullscreen view", tick < 4000);
#if defined(ANDROID) || TARGET_OS_IOS
      if (config_get_ptr()->uints.media_player_statusbars == 0)
         CHECK("auto-hide starts with bars visible on the first ready frame",
               !viewer->media.controls.statusbars_hidden);
#endif
      CHECK("fullscreen statusbar modes", media_statusbars_check(menu_st, &viewer->media, render));
#if defined(TEST_MATERIALUI)
      if (image && !native_gpu)
      {
         menu_input_pointer_t saved_pointer = menu_st->input_state.pointer;
         unsigned mode = config_get_ptr()->uints.media_player_statusbars;
         bool windowed_hide = config_get_ptr()->bools.media_player_statusbars_windowed_hide;
         unsigned x = VIDEO_SCALE_W(video_driver_get_ui_dims()) / 2;
         unsigned y = VIDEO_SCALE_H(video_driver_get_ui_dims()) / 2;
         config_get_ptr()->uints.media_player_statusbars = 0;
         config_get_ptr()->bools.media_player_statusbars_windowed_hide = false;
         menu_st->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
         render(menu_st);
         viewer->media.statusbars_activity = menu_st->current_time_us - 3000000;
         render(menu_st);
         CHECK("idle image hides statusbars", viewer->media.controls.statusbars_hidden);
         materialui_pointer_down(viewer, x, y, 0, NULL, NULL, 0);
         /* A quick tap can finish between two menu frames. */
         materialui_pointer_up(viewer, x, y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         render(menu_st);
         CHECK("touch reveals statusbars without dismissing the viewer",
               test_showing(viewer) && !viewer->media.controls.statusbars_hidden);
         menu_st->input_state.pointer = saved_pointer;
         config_get_ptr()->uints.media_player_statusbars = mode;
         config_get_ptr()->bools.media_player_statusbars_windowed_hide = windowed_hide;
         render(menu_st);
      }
      CHECK("fullscreen viewer title is the active filename",
            string_is_equal(materialui_header_title(viewer), path_basename(argv[1])));
#else
      CHECK("fullscreen viewer title is the active filename",
            string_is_equal(viewer->fullscreen_thumbnail_label, path_basename(argv[1])));
#endif
      if (first_frame)
      {
         printf("startup presentation: frames=%u nonblack=%u readback=%u\n",
               startup_frames, startup_nonblack, startup_readback);
         CHECK("every loading frame can be captured", startup_readback);
         CHECK("loading frames do not expose the browser", !startup_nonblack);
      }
      if (tick == 4000)
      {
         menu_rows_t *items = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
         menu_rows_t *frames = MENU_LIST_GET(menu_st->entries.list, 0);
         size_t row;
         printf("launch state: flags=%x selection=%lu shown=%u texture=%lu\n",
               menu_st->flags, (unsigned long)menu_st->selection_ptr,
               test_showing(viewer), (unsigned long)test_thumbnail(viewer)->texture);
         for (row = 0; row < frames->size; row++)
            printf("stack %lu: %s [%s]\n", (unsigned long)row,
                  frames->list[row].path, frames->list[row].label);
         for (row = 0; row < items->size && row < 20; row++)
            printf("item %lu: %s type=%u\n", (unsigned long)row,
                  items->list[row].path, items->list[row].type);
      }
      CHECK("external viewer never queues a content-core load", startup_core_untouched);
      CHECK("opened file does not launch a content core",
            runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY
            && !*path_get(RARCH_PATH_CONTENT));
      if (getenv("MEDIA_TEST_SHADER_PRESET"))
      {
         media_shader_check(menu_st, viewer);
         goto media_test_done;
      }
#ifdef _WIN32
      if (image && getenv("MEDIA_TEST_MODAL_MODE"))
      {
         CHECK("image remains visible through native resize and restore",
               native_gpu && media_native_modal_image(menu_st, test_current_visible));
         goto media_test_done;
      }
      if (image && native_gpu)
      {
         unsigned resize_tick;
         ui_companion_driver_init_first(false, false, false);
         ShowWindowAsync(win32_get_window(), SW_MAXIMIZE);
         for (resize_tick = 0; resize_tick < 30; resize_tick++)
         {
            media_modal_normal_tick();
            retro_sleep(1);
         }
         CHECK("maximizing retains image viewer",
               IsZoomed(win32_get_window()) && test_showing(viewer));
         ShowWindowAsync(win32_get_window(), SW_RESTORE);
         for (resize_tick = 0; resize_tick < 30; resize_tick++)
         {
            media_modal_normal_tick();
            retro_sleep(1);
         }
         CHECK("restoring retains image viewer",
               !IsZoomed(win32_get_window()) && test_showing(viewer));
      }
#endif
      if (image && getenv("MEDIA_TEST_STARTUP_WHEEL"))
      {
         CHECK("wheel navigation after image startup", media_startup_wheel_check(
               menu_st, test_folder_shown, test_history_image, render));
         goto media_test_done;
      }
      if (image)
      {
         menu_ctx_pointer_t point;
         memset(&point, 0, sizeof(point));
         point.x = 100;
         point.y = -20;
         point.gesture = MENU_INPUT_GESTURE_TAP;
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point);
         CHECK("non-client release retains image viewer", test_showing(viewer));
      }
      if (image)
      {
         menu_ctx_pointer_t point;
         unsigned dims = menu_st->driver_ctx->set_texture
            ? disp_get_ptr()->framebuf_dims : video_driver_get_ui_dims();
         memset(&point, 0, sizeof(point));
         point.x = VIDEO_SCALE_W(dims) + 4;
         point.y = VIDEO_SCALE_H(dims) / 2;
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_DOWN, &point);
         point.x = VIDEO_SCALE_W(dims) / 2;
         point.gesture = MENU_INPUT_GESTURE_TAP;
         menu_driver_ctl(RARCH_MENU_CTL_POINTER_UP, &point);
         CHECK("non-client resize press cannot become an image-dismiss tap", test_showing(viewer));
      }
#ifdef TEST_MATERIALUI
      if (image && native_gpu && !config_get_ptr()->bools.video_threaded)
      {
         gfx_media_controls_t *controls = &viewer->media.controls;
         if (controls->target.image && controls->layout.button_count)
         {
            unsigned bars = config_get_ptr()->uints.media_player_statusbars;
            gfx_media_rect_t button;
            config_get_ptr()->uints.media_player_statusbars = 1;
            menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
            menu_st->input_state.pointer.flags = 0;
            render(menu_st);
            CHECK("image Shaders button is visible", !controls->statusbars_hidden
                  && controls->target.shaders);
            button = controls->layout.buttons[controls->layout.button_count - 1];
            materialui_pointer_down(viewer, button.x + button.w / 2,
                  button.y + button.h / 2, 0, NULL, NULL, 0);
            CHECK("image toolbar captures a press", controls->held);
            materialui_pointer_up(viewer, button.x, controls->layout.panel.y - 10,
                  0, MENU_INPUT_GESTURE_SWIPE_UP, NULL, NULL, 0);
            CHECK("dragging off the image toolbar keeps the picture open",
                  test_showing(viewer) && !controls->held);
            materialui_pointer_down(viewer, controls->layout.panel.x + 1,
                  button.y + button.h / 2, 0, NULL, NULL, 0);
            CHECK("toolbar padding is outside the Shaders button",
                  controls->held && controls->press_target < 0);
            materialui_pointer_up(viewer, button.x, controls->layout.panel.y - 10,
                  0, MENU_INPUT_GESTURE_SWIPE_UP, NULL, NULL, 0);
            CHECK("dragging off toolbar padding keeps the picture open",
                  test_showing(viewer) && !controls->held);
            {
               bool (*shaders)(void *) = controls->target.shaders;
               unsigned bx = button.x + button.w / 2;
               unsigned by = button.y + button.h / 2;
               controls->target.shaders = test_shader_tap;
               materialui_pointer_down(viewer, bx, controls->layout.panel.y - 10,
                     0, NULL, NULL, 0);
               materialui_pointer_up(viewer, bx, by, 0, MENU_INPUT_GESTURE_SWIPE_DOWN,
                     NULL, NULL, 0);
               CHECK("dragging a picture onto the toolbar leaves Shaders closed",
                     !test_shader_taps && test_showing(viewer));
               materialui_pointer_down(viewer, bx, by, 0, NULL, NULL, 0);
               materialui_pointer_up(viewer, bx, by, 0, MENU_INPUT_GESTURE_NONE,
                     NULL, NULL, 0);
               CHECK("dragging away and back cannot activate the toolbar",
                     !test_shader_taps && test_showing(viewer));
               materialui_pointer_down(viewer, bx, by, 0, NULL, NULL, 0);
               test_release(viewer, bx, by);
               CHECK("the next toolbar tap activates Shaders once", test_shader_taps == 1);
               controls->target.shaders = shaders;
            }
            materialui_pointer_down(viewer, button.x, controls->layout.panel.y - 10,
                  0, NULL, NULL, 0);
            test_release(viewer, button.x, controls->layout.panel.y - 10);
            CHECK("a picture tap after a toolbar drag closes the viewer",
                  !test_showing(viewer));
            config_get_ptr()->uints.media_player_statusbars = bars;
            test_action(viewer, MENU_ACTION_OK);
            render(menu_st);
         }
      }
#endif
      if (image)
         CHECK("image confirmation remains in internal view",
               test_action(viewer, MENU_ACTION_OK) == MENU_ACTION_NOOP
               && test_showing(viewer));
#ifdef _WIN32
      if (getenv("MEDIA_TEST_MODAL_MODE"))
      {
         CHECK(getenv("MEDIA_TEST_MODAL_AUDIO_ONLY")
            ? "movie audio continues inside the native modal loop without capture"
            : "movie pixels and audio continue inside the native modal loop",
               native_gpu && media_native_modal_playback(menu_st, test_current_target));
         goto media_test_done;
      }
#endif
      if (getenv("MEDIA_TEST_EXTERNAL_SETTINGS"))
         CHECK("external media survives settings, keeps preview pixels and returns to viewer",
               media_external_settings_check(menu_st, viewer));
      CHECK("Back closes internal view", test_action(viewer, MENU_ACTION_CANCEL)
            == MENU_ACTION_NOOP && !test_showing(viewer));
#ifdef TEST_MATERIALUI
      if (native_gpu && !config_get_ptr()->bools.video_threaded
            && (viewer->flags & MUI_FLAG_IS_FILE_LIST))
      {
         void *session = viewer->browser_thumbnail->anim_sess;
         bool wide_preview = first_frame && VIDEO_SCALE_W(viewer->last_dims) == 1280
               && VIDEO_SCALE_H(viewer->last_dims) == 720
               && viewer->icon_size && viewer->icon_size <= 80;
         config_get_ptr()->uints.gfx_thumbnails = image ? 0 : 3;
         config_get_ptr()->uints.menu_left_thumbnails = image ? 2 : 0;
         /* The previous frame had the selected file above the viewport. */
         viewer->first_onscreen_entry = viewer->last_onscreen_entry =
               menu_st->selection_ptr + 1;
         test_row_thumbnail = NULL;
         render(menu_st);
         CHECK("selected row draws the open media after Back",
               test_row_thumbnail == viewer->browser_thumbnail
               && test_row_thumbnail->texture && !viewer->browser_suspended
               && (image || (session && session == test_row_thumbnail->anim_sess)));
         if (wide_preview)
         {
            unsigned right = VIDEO_SCALE_W(viewer->last_dims)
               - VIDEO_SCALE_W(viewer->nav_bar_layout_dims);
            unsigned y = VIDEO_SCALE_H(viewer->last_dims) / 2;
            CHECK("wide preview uses the space beside the list",
                  test_preview_width > right / 3 && test_preview_width < right / 2);
            {
               unsigned dims = viewer->last_dims;
               menu_input_pointer_t saved = menu_st->input_state.pointer;
               menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
               menu_st->input_state.pointer.pos = VIDEO_POS_PACK(right * 4 / 5, y);
               menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
               materialui_pointer_down(viewer, right * 4 / 5, y, 0, NULL, NULL, 0);
               materialui_render(viewer, VIDEO_SCALE_PACK(720, 1280), false);
               materialui_render(viewer, dims, false);
               menu_st->input_state.pointer = saved;
               test_release(viewer, right * 4 / 5, y);
               CHECK("rotating during a preview press leaves the browser open",
                     !test_showing(viewer));
               if (test_showing(viewer))
                  test_action(viewer, MENU_ACTION_CANCEL);
               render(menu_st);
            }
            {
               menu_input_pointer_t saved = menu_st->input_state.pointer;
               menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
               menu_st->input_state.pointer.pos = VIDEO_POS_PACK(right * 4 / 5, y);
               menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
               materialui_pointer_down(viewer, right * 4 / 5, y, 0, NULL, NULL, 0);
               config_get_ptr()->uints.gfx_thumbnails = 0;
               config_get_ptr()->uints.menu_left_thumbnails = 0;
               render(menu_st);
               CHECK("disabling thumbnails hides the held preview", !viewer->browser_preview);
               config_get_ptr()->uints.gfx_thumbnails = image ? 0 : 3;
               config_get_ptr()->uints.menu_left_thumbnails = image ? 2 : 0;
               render(menu_st);
               menu_st->input_state.pointer = saved;
               test_release(viewer, right * 4 / 5, y);
               CHECK("a restored preview needs a fresh tap",
                     viewer->browser_preview && !test_showing(viewer));
               if (test_showing(viewer))
                  test_action(viewer, MENU_ACTION_CANCEL);
               render(menu_st);
               menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
               menu_st->input_state.pointer.pos = VIDEO_POS_PACK(right / 4, y);
               menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
               materialui_pointer_down(viewer, right / 4, y, 0, NULL, NULL, 0);
               config_get_ptr()->uints.gfx_thumbnails = 0;
               config_get_ptr()->uints.menu_left_thumbnails = 0;
               render(menu_st);
               CHECK("removing the preview cancels a held file list press",
                     viewer->pointer_press_cancelled
                     && !(viewer->flags & MUI_FLAG_TOUCH_FEEDBACK_UPDATE_SELECTION));
               menu_st->input_state.pointer = saved;
               materialui_pointer_up(viewer, right / 4, y, 0,
                     MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
               config_get_ptr()->uints.gfx_thumbnails = image ? 0 : 3;
               config_get_ptr()->uints.menu_left_thumbnails = image ? 2 : 0;
               render(menu_st);
            }
            materialui_pointer_down(viewer, right * 4 / 5, y, 0, NULL, NULL, 0);
            test_action(viewer, MENU_ACTION_OK);
            CHECK("gamepad confirm opens the viewer during a preview press",
                  test_showing(viewer));
            CHECK("viewer header hides browser search",
                  !materialui_header_has_search(viewer));
            test_release(viewer, right * 4 / 5, y);
            CHECK("the old preview release preserves the gamepad viewer",
                  test_showing(viewer));
            if (test_showing(viewer))
               test_action(viewer, MENU_ACTION_CANCEL);
            render(menu_st);
            CHECK("closing the viewer restores browser search",
                  materialui_header_has_search(viewer));
            materialui_pointer_down(viewer, right / 4, y, 0, NULL, NULL, 0);
            test_action(viewer, MENU_ACTION_OK);
            CHECK("gamepad confirm opens the viewer during a list press",
                  test_showing(viewer));
            test_release(viewer, right / 4, y);
            CHECK("the old list release preserves the gamepad viewer",
                  test_showing(viewer));
            if (test_showing(viewer))
               test_action(viewer, MENU_ACTION_CANCEL);
            render(menu_st);
            /* A cancelled press may never deliver its release. */
            materialui_pointer_down(viewer, right * 4 / 5, y, 0, NULL, NULL, 0);
            materialui_cancel_pointer_press(viewer);
            materialui_pointer_down(viewer, right * 4 / 5, y, 0, NULL, NULL, 0);
            test_release(viewer, right * 4 / 5, y);
            CHECK("tapping the preview opens the selected file", test_showing(viewer));
            render(menu_st);
            {
               unsigned x = viewer->icon_size / 2;
               unsigned top = viewer->sys_bar_height + viewer->icon_size / 2;
               menu_input_pointer_t saved = viewer->pointer;
               materialui_pointer_down(viewer, x, top, 0, NULL, NULL, 0);
               viewer->pointer.flags = MENU_INP_PTR_FLG_PRESSED;
               viewer->pointer.pos = VIDEO_POS_PACK(x + 1, top);
               CHECK("viewer header feedback follows the new press origin",
                     materialui_pointer_target(viewer) == VIDEO_POS_PACK(x, top));
               viewer->pointer = saved;
            }
            test_action(viewer, MENU_ACTION_CANCEL);
            render(menu_st);
            CHECK("gamepad Back closes the viewer during a press",
                  !test_showing(viewer));
            {
               menu_input_pointer_t saved = menu_st->input_state.pointer;
               float before = viewer->scroll_y;
               menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
               menu_st->input_state.pointer.flags |= MENU_INP_PTR_FLG_PRESSED
                     | MENU_INP_PTR_FLG_DRAGGED;
               menu_st->input_state.pointer.pos = VIDEO_POS_PACK(right / 4, y + 100);
               menu_st->input_state.pointer.y_accel = 8.0f;
               render(menu_st);
               CHECK("a cancelled viewer drag leaves the browser stationary",
                     viewer->scroll_y == before);
               CHECK("a cancelled drag cannot light up the browser scrollbar",
                     !(viewer->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
                     && (menu_st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED));
               menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
               render(menu_st);
               CHECK("a cancelled press cannot highlight browser controls",
                     !(viewer->pointer.flags & MENU_INP_PTR_FLG_PRESSED)
                     && (menu_st->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED));
               menu_st->input_state.pointer = saved;
            }
            test_release(viewer, right * 4 / 5, y);
            CHECK("releasing the viewer press cannot reopen the preview",
                  !test_showing(viewer));
            if (test_showing(viewer))
               test_action(viewer, MENU_ACTION_CANCEL);
         }
         config_get_ptr()->uints.gfx_thumbnails = 0;
         config_get_ptr()->uints.menu_left_thumbnails = 0;
         test_row_thumbnail = NULL;
         render(menu_st);
         CHECK("disabled previews leave the file icon in place",
               !viewer->browser_pane_width && !test_row_thumbnail
               && (image || viewer->browser_suspended));
         if (wide_preview)
         {
            unsigned right = VIDEO_SCALE_W(viewer->last_dims)
                  - VIDEO_SCALE_W(viewer->nav_bar_layout_dims);
            float fade = gfx_thumb_get_ptr()->fade_duration;
            gfx_thumbnail_reset(viewer->browser_thumbnail);
            config_get_ptr()->uints.gfx_thumbnails = 3;
            render(menu_st);
            CHECK("new preview is waiting for its stream delay",
                  viewer->browser_pane_width && viewer->browser_preview
                  && viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
            gfx_thumbnail_set_fade_duration(0.0f);
            test_release(viewer, right - 1, VIDEO_SCALE_H(viewer->last_dims) / 2);
            CHECK("tapping a pending preview opens it immediately",
                  test_showing(viewer)
                  && viewer->browser_thumbnail->status != GFX_THUMBNAIL_STATUS_UNKNOWN);
            CHECK("disabled fades show the viewer immediately", test_fade_ready(viewer));
            test_action(viewer, MENU_ACTION_CANCEL);
            CHECK("immediate Back clears the viewer without a fade",
                  !test_showing(viewer) && viewer->fullscreen_thumbnail_alpha == 0.0f);
            render(menu_st);
            materialui_pointer_down(viewer, right - 1, VIDEO_SCALE_H(viewer->last_dims) / 2,
                  0, NULL, NULL, 0);
            CHECK("preview press is live before the replacement list",
                  viewer->pointer_press_in_preview && !viewer->pointer_press_cancelled);
            stack = MENU_LIST_GET(menu_st->entries.list, 0);
            materialui_populate_entries(viewer, stack->list[stack->size - 1].path,
                  MENU_ENUM_LABEL_FAVORITES_STR, FILE_TYPE_DIRECTORY);
            menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
            menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
            render(menu_st);
            menu_st->input_state.pointer.flags = 0;
            CHECK("replacement list has a visible preview", viewer->browser_preview);
            test_release(viewer, right - 1, VIDEO_SCALE_H(viewer->last_dims) / 2);
            CHECK("replacement list cannot inherit the old preview tap",
                  !test_showing(viewer));
            materialui_pointer_down(viewer, right - 1, VIDEO_SCALE_H(viewer->last_dims) / 2,
                  0, NULL, NULL, 0);
            test_release(viewer, right - 1, VIDEO_SCALE_H(viewer->last_dims) / 2);
            CHECK("replacement list accepts a fresh preview tap", test_showing(viewer));
            test_action(viewer, MENU_ACTION_CANCEL);
            gfx_thumbnail_set_fade_duration(fade);
         }
      }
#endif
#ifdef TEST_OZONE
      if (!image && native_gpu && !config_get_ptr()->bools.video_threaded
            && (viewer->flags & OZONE_FLAG_WANT_THUMBNAIL_BAR))
      {
         void *session = test_thumbnail(viewer)->anim_sess;
         test_bar_session = NULL;
         render(menu_st);
         CHECK("Back draws the running movie in the thumbnail bar",
               session && test_bar_session == session);
      }
#endif
      CHECK("cancellation and stale startup acknowledgements stay isolated",
            media_startup_cancellation_check(menu_st, argv[1], startup_token));
      video->poke=old_poke;
      main_exit(NULL);
      printf("external media: %u failure(s)\n", failures);
      return failures ? 1 : 0;
   }
   list=MENU_LIST_GET_SELECTION(menu_st->entries.list,0);stack=MENU_LIST_GET(menu_st->entries.list,0);
   menu_rows_clear(list);menu_rows_clear(stack);fill_pathname_basedir(directory,argv[1],sizeof(directory));
   CHECK("file-browser directory installed",menu_entries_append(stack,directory,MENU_ENUM_LABEL_FAVORITES_STR,MENU_ENUM_LABEL_FAVORITES,FILE_TYPE_DIRECTORY,0,0,NULL));
   if (folder)
      CHECK("folder movies installed", media_folder_install(menu_st, list, directory, argv[1]));
   else
   {
      CHECK("movie entry installed",menu_rows_append(list,path_basename(argv[1]),"",FILE_TYPE_MOVIE,0,0));
      menu_st->driver_ctx->list_insert(viewer,list,path_basename(argv[1]),directory,"",0,FILE_TYPE_MOVIE);
   }
   menu_st->selection_ptr=folder ? 1 : 0;menu_st->current_time_us=native_gpu?cpu_features_get_time_usec():1000000;
   test_keyboard_wheel(menu_st);
   test_prepare(viewer);
   config_get_ptr()->uints.gfx_thumbnails=0;
   config_get_ptr()->uints.menu_left_thumbnails=0;
#if defined(TEST_MATERIALUI)
   viewer->browser_thumbnails_enabled = false;
   materialui_browser_update(viewer,menu_st,false);
   CHECK("browser thumbnail resolves in default list view",*viewer->browser_path);
   CHECK("disabled previews defer the movie request",
         viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
   {
      unsigned pane = viewer->browser_pane_width;
      viewer->browser_pane_width = 0;
      CHECK("disabled inline previews leave the label margin alone",
            !materialui_reserve_inline_preview(viewer, FILE_TYPE_MOVIE, "clip.mp4"));
      viewer->browser_thumbnails_enabled = true;
      CHECK("compact media rows reserve their preview column before upload",
            materialui_reserve_inline_preview(viewer, FILE_TYPE_MOVIE, "clip.mp4")
            && materialui_reserve_inline_preview(viewer, FILE_TYPE_PLAIN, "clip.webm")
            && materialui_reserve_inline_preview(viewer, FILE_TYPE_IMAGEVIEWER, "photo.png")
            && !materialui_reserve_inline_preview(viewer, FILE_TYPE_PLAIN, "notes.txt")
            && !materialui_reserve_inline_preview(viewer, FILE_TYPE_DIRECTORY, "clip.mp4"));
      viewer->browser_pane_width = 320;
      CHECK("a separate preview pane needs no inline column",
            !materialui_reserve_inline_preview(viewer, FILE_TYPE_MOVIE, "clip.mp4"));
      viewer->browser_pane_width = pane;
   }
   /* Simulate scrolling the selected movie above the viewport. */
   viewer->first_onscreen_entry = viewer->last_onscreen_entry =
         menu_st->selection_ptr + 1;
   viewer->browser_thumbnails_enabled = true;
   materialui_browser_update(viewer, menu_st, false);
   CHECK("offscreen previews defer the movie request",
         viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
   viewer->browser_thumbnails_enabled = false;
   CHECK("offscreen movie ignores OK, Select and Start",
         test_action(viewer, MENU_ACTION_OK) == MENU_ACTION_NOOP && !test_showing(viewer)
         && test_action(viewer, MENU_ACTION_SELECT) == MENU_ACTION_NOOP && !test_showing(viewer)
         && test_action(viewer, MENU_ACTION_START) == MENU_ACTION_NOOP && !test_showing(viewer));
   {
      bool single_click = config_get_ptr()->bools.input_menu_singleclick_playlists;
      float fade = gfx_thumb_get_ptr()->fade_duration;
      config_get_ptr()->bools.input_menu_singleclick_playlists = true;
      viewer->flags &= ~MUI_FLAG_IS_FILE_LIST;
      viewer->flags |= MUI_FLAG_IS_PLAYLIST;
      CHECK("ignored playlist selection leaves navigation available",
            test_action(viewer, MENU_ACTION_SELECT) == MENU_ACTION_NOOP
            && !viewer->transition_alpha_lock && !viewer->draw_entry_hold_until);
      viewer->first_onscreen_entry = 0;
      CHECK("Down after ignored activation reaches the playlist",
            test_action(viewer, MENU_ACTION_DOWN) == MENU_ACTION_DOWN);
      gfx_thumbnail_set_fade_duration(0.0f);
      test_action(viewer, MENU_ACTION_SELECT);
      materialui_colors_set_transition_alpha(viewer);
      materialui_colors_reset_transition_alpha(viewer);
      CHECK("single-click launch hides the playlist", viewer->transition_alpha == 0.0f);
      {
         retro_time_t deadline = viewer->draw_entry_hold_until;
         menu_st->current_time_us += 10000;
         CHECK("repeated Select leaves the original launch deadline intact",
               test_action(viewer, MENU_ACTION_SELECT) == MENU_ACTION_NOOP
               && viewer->draw_entry_hold_until == deadline);
         CHECK("repeated OK cannot activate a hidden entry",
               test_action(viewer, MENU_ACTION_OK) == MENU_ACTION_NOOP
               && viewer->draw_entry_hold_until == deadline);
         menu_st->current_time_us -= 10000;
      }
      if (folder)
      {
         materialui_node_t *row = (materialui_node_t*)list->list[0].userdata;
         materialui_node_t saved = *row;
         unsigned dims = viewer->last_dims;
         unsigned x = 640;
         unsigned y = disp_get_ptr()->header_height + 10;
         viewer->last_dims = VIDEO_SCALE_PACK(1280, 720);
         row->layout.x = x - 5;
         row->layout.y = viewer->scroll_y;
         row->layout.entry_width = 20;
         row->layout.entry_height = 30;
         materialui_pointer_up(viewer, x, y, 0, MENU_INPUT_GESTURE_SHORT_PRESS,
               NULL, NULL, 0);
         CHECK("short press cannot select a hidden playlist row",
               menu_st->selection_ptr == 1);
         menu_st->selection_ptr = 1;
         materialui_pointer_down(viewer, x, y, 0, NULL, NULL, 0);
         test_action(viewer, MENU_ACTION_DOWN);
         materialui_pointer_up(viewer, x, y, 0, MENU_INPUT_GESTURE_SHORT_PRESS,
               NULL, NULL, 0);
         CHECK("press begun during launch stays ignored after the list returns",
               menu_st->selection_ptr == 1);
         menu_st->selection_ptr = 1;
         materialui_pointer_down(viewer, x, y, 0, NULL, NULL, 0);
         materialui_pointer_up(viewer, x, y, 0, MENU_INPUT_GESTURE_SHORT_PRESS,
               NULL, NULL, 0);
         CHECK("visible playlist row accepts the same press",
               menu_st->selection_ptr == 0);
         menu_st->selection_ptr = 1;
         viewer->last_dims = dims;
         *row = saved;
      }
      else
         test_action(viewer, MENU_ACTION_DOWN);
      CHECK("interrupted launch restores the playlist with fades disabled",
            viewer->transition_alpha == 1.0f && !viewer->transition_alpha_lock
            && !viewer->draw_entry_hold_until);
      test_action(viewer, MENU_ACTION_SELECT);
      CHECK("alphabet jump interrupts launch before moving",
            test_action(viewer, MENU_ACTION_SCROLL_DOWN) == MENU_ACTION_NOOP
            && !viewer->transition_alpha_lock && !viewer->draw_entry_hold_until);
      CHECK("next alphabet jump reaches the playlist",
            test_action(viewer, MENU_ACTION_SCROLL_DOWN) == MENU_ACTION_SCROLL_DOWN);
      test_action(viewer, MENU_ACTION_SELECT);
      CHECK("wheel hands a pending launch to directional navigation",
            !materialui_wheel_scroll(viewer, 1)
            && test_action(viewer, MENU_ACTION_DOWN) == MENU_ACTION_NOOP
            && !viewer->transition_alpha_lock);
      {
         size_t selection = menu_st->selection_ptr;
         test_action(viewer, MENU_ACTION_SELECT);
         CHECK("random navigation interrupts launch without moving",
               test_action(viewer, MENU_ACTION_SCAN) == MENU_ACTION_NOOP
               && menu_st->selection_ptr == selection
               && !viewer->transition_alpha_lock && !viewer->draw_entry_hold_until);
      }
      gfx_thumbnail_set_fade_duration(fade);
      test_action(viewer, MENU_ACTION_SELECT);
      materialui_colors_set_transition_alpha(viewer);
      materialui_colors_reset_transition_alpha(viewer);
      {
         unsigned dims = viewer->last_dims;
         viewer->last_dims = VIDEO_SCALE_PACK(1280, 720);
         materialui_pointer_down(viewer, 640, disp_get_ptr()->header_height + 10,
               0, NULL, NULL, 0);
         CHECK("launch press waits for release", viewer->ignore_launch_press);
         viewer->last_dims = dims;
      }
      materialui_toggle(viewer, false);
      CHECK("leaving the menu clears the launch hold",
            viewer->transition_alpha == 1.0f && !viewer->transition_alpha_lock
            && !viewer->draw_entry_hold_until);
      materialui_toggle(viewer, true);
      test_shortened_playlist_refresh(viewer);
      test_playlist_icon_cache(viewer, getenv("MEDIA_TEST_PLAYLIST_ICONS"));
      CHECK("reopening discards a launch press released outside the menu",
            !viewer->ignore_launch_press);
      {
         gfx_thumbnail_t blank;
         blank.file_hash = 123;
         gfx_thumbnail_init_blank(&blank);
         CHECK("blank thumbnail has no previous file identity", blank.file_hash == 0);
      }
      {
         materialui_scrollbar_t bar = viewer->scrollbar;
         unsigned dims = VIDEO_SCALE_PACK(1280, 720);
         unsigned old_dims = viewer->last_dims;
         float scroll = viewer->scroll_y;
         unsigned grab_y;
         unsigned header = disp_get_ptr()->header_height;
         float height = viewer->content_height;
         float step = viewer->dip_base_unit_size;
         bool active = (viewer->flags & MUI_FLAG_SCROLLBAR_ACTIVE) != 0;
         unsigned margin = viewer->margin;
         int edge;
         viewer->margin = 12;
         viewer->dip_base_unit_size = 108.0f;
         viewer->last_dims = dims;
         for (edge = -1; edge <= 1; edge++)
         {
            float expected;
            viewer->content_height = 1800.0f;
            materialui_scrollbar_init(viewer, dims, header);
            viewer->scroll_y = 400.0f;
            materialui_update_scrollbar(viewer, dims, header, 0);
            grab_y = viewer->scrollbar.y + (edge < 0 ? -12 : edge > 0
                  ? (int)viewer->scrollbar.height + 12 : (int)viewer->scrollbar.height / 2);
            materialui_pointer_down(viewer, viewer->scrollbar.x, grab_y, 0, NULL, NULL, 0);
            CHECK("press grabs the scrollbar", viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED);
            if (edge == 0)
            {
               CHECK("append movie during scrollbar drag",
                     menu_rows_append(list, "later.mp4", "", FILE_TYPE_MOVIE, 0, 0));
               if (failures)
               {
                  main_exit(NULL);
                  return 1;
               }
               materialui_list_insert(viewer, list, "later.mp4", "", "",
                     list->size - 1, FILE_TYPE_MOVIE);
               CHECK("appending preserves scrollbar capture and thumbnail throttling",
                     (viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                     && gfx_thumb_get_ptr()->stream_delay == MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
            }
            viewer->content_height = 2400.0f;
            materialui_scrollbar_init(viewer, dims, header);
            CHECK("scrollbar keeps the drag when row heights change",
                  viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED);
            viewer->scroll_y = viewer->pointer_start_scroll_y;
            materialui_update_scrollbar(viewer, dims, header, 0);
            expected = viewer->scrollbar.y + (edge < 0 ? -12.0f : edge > 0
                  ? viewer->scrollbar.height + 12.0f : 0.5f * viewer->scrollbar.height);
            CHECK("resized thumb preserves the grab point including touch margins",
                  materialui_abs_float(expected - (float)grab_y) <= 1.0f);
            if (edge == 0)
            {
               unsigned added = (unsigned)list->size - 1;
               materialui_node_t *row = (materialui_node_t*)list->list[added].userdata;
               size_t selection = menu_st->selection_ptr;
               struct menu_row_view movie = {0};
               CHECK("appended movie has a layout node", row != NULL);
               if (!row)
               {
                  main_exit(NULL);
                  return 1;
               }
               movie.type = FILE_TYPE_MOVIE;
               row->layout.x = 0;
               row->layout.y = viewer->scroll_y + grab_y - header - 20;
               row->layout.entry_width = 1280;
               row->layout.entry_height = 40;
               CHECK("new movie is under the release point",
                     materialui_pointer_on_row(viewer->scroll_y, list, added, 320, grab_y, header));
               menu_st->input_state.pointer.y_accel = 8.0f;
               materialui_pointer_up(viewer, 320, grab_y, added,
                     MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &movie, 0);
               CHECK("scrollbar release over an appended movie stops drift without opening it",
                     !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                     && !viewer->pointer_press_active && !test_showing(viewer)
                     && menu_st->selection_ptr == selection && !viewer->transition_alpha_lock
                     && menu_st->input_state.pointer.y_accel == 0.0f
                     && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
               menu_rows_pop(list, NULL);
               materialui_pointer_down(viewer, viewer->scrollbar.x, grab_y, 0, NULL, NULL, 0);
               CHECK("scrollbar can be grabbed again", viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED);
               /* Simulate a lost release followed by a fresh list press. */
               materialui_pointer_down(viewer, 320, header + 20, 0, NULL, NULL, 0);
               CHECK("new press after a lost release restores thumbnail timing",
                     !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                     && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
            }
            else if (edge < 0)
            {
               materialui_environ(MENU_ENVIRON_ENABLE_SCREENSAVER, NULL, viewer);
               materialui_environ(MENU_ENVIRON_DISABLE_SCREENSAVER, NULL, viewer);
               CHECK("screensaver wake drops the scrollbar grab and restores thumbnail timing",
                     !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                     && viewer->pointer_press_cancelled
                     && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
               materialui_pointer_up(viewer, 0, 0, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
            }
         }
         /* A temporarily short list hides the thumb, but the same
          * press still owns it if more results arrive before release. */
         viewer->content_height = 0.0f;
         materialui_scrollbar_init(viewer, dims, header);
         CHECK("hidden scrollbar retains capture without throttling thumbnails",
               !(viewer->flags & MUI_FLAG_SCROLLBAR_ACTIVE)
               && (viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
               && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
         viewer->content_height = 1800.0f;
         materialui_scrollbar_init(viewer, dims, header);
         viewer->scroll_y = viewer->pointer_start_scroll_y;
         materialui_update_scrollbar(viewer, dims, header, 0);
         CHECK("returning scrollbar restores the lower grab margin and throttling",
               (viewer->flags & MUI_FLAG_SCROLLBAR_ACTIVE)
               && materialui_abs_float((float)viewer->scrollbar.y
                  + viewer->scrollbar.height + 12.0f - grab_y) <= 1.0f
               && gfx_thumb_get_ptr()->stream_delay == MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
         viewer->content_height = 0.0f;
         materialui_scrollbar_init(viewer, dims, header);
         menu_st->input_state.pointer.y_accel = 8.0f;
         materialui_pointer_up(viewer, 320, grab_y, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK("hidden scrollbar consumes release without launching the movie",
               !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
               && !viewer->pointer_press_active && !viewer->transition_alpha_lock
               && !test_showing(viewer) && menu_st->input_state.pointer.y_accel == 0.0f
               && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
         viewer->margin = margin;
         viewer->scroll_y = scroll;
         viewer->last_dims = old_dims;
         viewer->scrollbar = bar;
         viewer->content_height = height;
         viewer->dip_base_unit_size = step;
         if (active)
            viewer->flags |= MUI_FLAG_SCROLLBAR_ACTIVE;
      }
      viewer->flags |= MUI_FLAG_SCROLLBAR_DRAGGED;
      gfx_thumbnail_set_stream_delay(MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
      materialui_toggle(viewer, false);
      materialui_toggle(viewer, true);
      CHECK("reopening ends scrollbar drag and restores thumbnail timing",
            !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
            && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
      {
         float scroll = viewer->scroll_y;
         viewer->scroll_y = 32.0f;
         menu_st->input_state.pointer.y_accel = 6.0f;
         materialui_toggle(viewer, false);
         materialui_toggle(viewer, true);
         CHECK("closing stops swipe momentum without losing list position",
               menu_st->input_state.pointer.y_accel == 0.0f
               && viewer->scroll_y == 32.0f);
         {
            uint16_t flags = menu_st->input_state.pointer.flags;
            float height = viewer->content_height;
            float step = viewer->dip_base_unit_size;
            viewer->content_height = VIDEO_SCALE_H(viewer->last_dims) + 256.0f;
            viewer->dip_base_unit_size = 64.0f;
            menu_st->input_state.pointer.flags |= MENU_INP_PTR_FLG_PRESSED;
            CHECK("wheel keeps the pressed row under the pointer before dragging",
                  materialui_wheel_scroll(viewer, 1)
                  && !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE));
            menu_st->input_state.pointer.flags |= MENU_INP_PTR_FLG_DRAGGED;
            CHECK("wheel cannot start an animation during a list drag",
                  materialui_wheel_scroll(viewer, 1)
                  && !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE));
            viewer->flags |= MUI_FLAG_SCROLLBAR_DRAGGED;
            gfx_thumbnail_set_stream_delay(MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
            CHECK("wheel leaves a held scrollbar in control",
                  materialui_wheel_scroll(viewer, 1)
                  && (viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                  && !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE));
            menu_st->input_state.pointer.flags = flags;
            CHECK("first wheel notch after release scrolls one step",
                  materialui_wheel_scroll(viewer, 1)
                  && (viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
                  && viewer->scroll_target == 96.0f);
            CHECK("wheel recovers thumbnail timing after a missed scrollbar release",
                  !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                  && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
            CHECK("rapid wheel notches accumulate from the pending target",
                  materialui_wheel_scroll(viewer, 1) && viewer->scroll_target == 160.0f);
            CHECK("wheel reversal starts at the visible position",
                  materialui_wheel_scroll(viewer, -1) && viewer->scroll_target == 0.0f);
            materialui_kill_scroll_animation(viewer, menu_st);
            viewer->scroll_y = -24.0f;
            CHECK("wheel moves a full step inward from top overscroll",
                  materialui_wheel_scroll(viewer, 1) && viewer->scroll_target == 64.0f);
            materialui_kill_scroll_animation(viewer, menu_st);
            {
               float limit = materialui_get_scroll_y_max(viewer,
                     VIDEO_SCALE_H(viewer->last_dims), disp_get_ptr()->header_height);
               size_t selection = menu_st->selection_ptr;
               unsigned caption;
               unsigned saved_nav = viewer->nav_bar_layout_dims;
               unsigned saved_status = viewer->status_bar.height;
               viewer->nav_bar_layout_dims = VIDEO_SCALE_PACK(0, 24);
               viewer->status_bar.height = 12;
               CHECK("narrow placeholder fits the icon without a clipped caption",
                     materialui_missing_thumbnail_size(12, 80, 48, 16, 64, &caption) == 12
                     && !caption);
               CHECK("short placeholder uses the available height",
                     materialui_missing_thumbnail_size(96, 15, 48, 16, 64, &caption) == 15
                     && !caption);
               CHECK("placeholder reserves a caption and gap when both fit",
                     materialui_missing_thumbnail_size(96, 40, 48, 16, 64, &caption) == 16
                     && caption == 24);
               CHECK("landscape borders disappear when the bars fill the window",
                     !materialui_body_height(viewer, 16, 32)
                     && !materialui_body_height(viewer, 56, 32)
                     && !materialui_get_overscroll_max(viewer, 56, 32));
               CHECK("landscape borders include the status bar but the list excludes it",
                     materialui_body_height(viewer, 68, 32) == 12
                     && !materialui_list_view_height(viewer, 68, 32)
                     && materialui_list_view_height(viewer, 69, 32) == 1);
               viewer->nav_bar_layout_dims = saved_nav;
               viewer->status_bar.height = saved_status;
               CHECK("a window shorter than its header has no negative list height",
                     materialui_list_view_height(viewer, 16, 32) == 0.0f
                     && materialui_get_scroll_y_max(viewer, 16, 32) == viewer->content_height);
               CHECK("a list that fits after resize has no scroll range",
                     materialui_get_scroll_y_max(viewer, 65535, 0) == 0.0f);
               viewer->scroll_y = 0.0f;
               CHECK("outward wheel at the top leaves the list at rest",
                     materialui_wheel_scroll(viewer, -1)
                     && viewer->scroll_y == 0.0f
                     && !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
                     && menu_st->selection_ptr == selection);
               CHECK("reversal before the first frame cancels pending wheel travel",
                     materialui_wheel_scroll(viewer, 1)
                     && (viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
                     && materialui_wheel_scroll(viewer, -1)
                     && !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
                     && viewer->scroll_y == 0.0f);
               viewer->scroll_y = limit;
               CHECK("outward wheel at the bottom leaves the list at rest",
                     materialui_wheel_scroll(viewer, 1)
                     && viewer->scroll_y == limit
                     && !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
                     && menu_st->selection_ptr == selection);
               menu_st->input_state.pointer.y_accel = 6.0f;
               CHECK("outward wheel at the bottom stops swipe momentum",
                     materialui_wheel_scroll(viewer, 1)
                     && menu_st->input_state.pointer.y_accel == 0.0f);
               viewer->scroll_y = limit + 24.0f;
               CHECK("wheel moves a full step inward from bottom overscroll",
                     materialui_wheel_scroll(viewer, -1)
                     && viewer->scroll_target == limit - 64.0f);
            }
            materialui_kill_scroll_animation(viewer, menu_st);
            viewer->scroll_y = 32.0f;
            {
               float start = viewer->pointer_start_scroll_y;
               viewer->pointer_start_scroll_y = viewer->scroll_y;
               menu_st->input_state.pointer.flags |= MENU_INP_PTR_FLG_PRESSED;
               materialui_restore_scroll_anchor(viewer, 112.0f,
                     VIDEO_SCALE_H(viewer->last_dims), disp_get_ptr()->header_height);
               CHECK("row growth before dragging preserves the press origin",
                     viewer->pointer_start_scroll_y == 112.0f);
               viewer->scroll_y += 12.0f;
               menu_st->input_state.pointer.flags |= MENU_INP_PTR_FLG_DRAGGED;
               materialui_restore_scroll_anchor(viewer, 84.0f,
                     VIDEO_SCALE_H(viewer->last_dims), disp_get_ptr()->header_height);
               CHECK("shorter rows preserve the finger displacement during a drag",
                     viewer->scroll_y - viewer->pointer_start_scroll_y == 12.0f);
               menu_st->input_state.pointer.flags = flags;
               materialui_restore_scroll_anchor(viewer, 32.0f,
                     VIDEO_SCALE_H(viewer->last_dims), disp_get_ptr()->header_height);
               CHECK("layout after release leaves the press origin alone",
                     viewer->pointer_start_scroll_y == 72.0f);
               viewer->pointer_start_scroll_y = start;
            }
            materialui_wheel_scroll(viewer, 1);
            materialui_restore_scroll_anchor(viewer, 112.0f,
                  VIDEO_SCALE_H(viewer->last_dims), disp_get_ptr()->header_height);
            CHECK("taller rows preserve remaining wheel travel",
                  viewer->scroll_y == 112.0f && viewer->scroll_target == 176.0f);
            materialui_restore_scroll_anchor(viewer, 32.0f,
                  VIDEO_SCALE_H(viewer->last_dims), disp_get_ptr()->header_height);
            CHECK("shorter rows shift the wheel target back",
                  viewer->scroll_target == 96.0f);
            viewer->content_height = height;
            viewer->dip_base_unit_size = step;
         }
         materialui_toggle(viewer, false);
         materialui_toggle(viewer, true);
         CHECK("closing stops wheel motion at the visible position",
               !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE)
               && viewer->scroll_y == 32.0f);
         materialui_animate_scroll(viewer, 96.0f, MUI_ANIM_DURATION_SCROLL,
               MUI_SCROLL_SELECTION);
         materialui_toggle(viewer, false);
         materialui_toggle(viewer, true);
         CHECK("closing preserves navigation to the selected row",
               viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE);
         materialui_kill_scroll_animation(viewer, menu_st);
         viewer->scroll_y = -12.0f;
         viewer->pointer.y_accel = 4.0f;
         materialui_pointer_up(viewer, 0, 0, 0, MENU_INPUT_GESTURE_TAP, NULL, NULL, 0);
         CHECK("release starts a spring above the first row",
               viewer->flags & MUI_FLAG_OVERSCROLL_ACTIVE);
         materialui_toggle(viewer, false);
         materialui_toggle(viewer, true);
         CHECK("reopening settles overscroll at the list boundary",
               !(viewer->flags & MUI_FLAG_OVERSCROLL_ACTIVE)
               && viewer->overscroll_velocity == 0.0f && viewer->scroll_y == 0.0f);
         viewer->scroll_y = scroll;
      }
      {
         menu_input_pointer_t saved = menu_st->input_state.pointer;
         menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
         viewer->flags |= MUI_FLAG_SCROLLBAR_DRAGGED;
         gfx_thumbnail_set_stream_delay(MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("disabling pointer input ends the drag without another click",
               !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
               && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
         test_icon_mvp();
         test_sublabel_view(viewer);
         test_idle_playlist_stream(viewer);
         menu_st->input_state.pointer.type = MENU_POINTER_MOUSE;
         materialui_animate_scroll(viewer, viewer->scroll_y + 64.0f,
               MUI_ANIM_DURATION_SCROLL, MUI_SCROLL_WHEEL);
         menu_st->flags |= MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("opening the keyboard stops an in-flight wheel animation",
               !(viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE));
         materialui_animate_scroll(viewer, viewer->scroll_y + 64.0f,
               MUI_ANIM_DURATION_SCROLL, MUI_SCROLL_SELECTION);
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("keyboard preserves navigation to the selected row",
               viewer->flags & MUI_FLAG_SCROLL_ANIMATION_ACTIVE);
         materialui_kill_scroll_animation(viewer, menu_st);
         viewer->flags |= MUI_FLAG_SCROLLBAR_DRAGGED;
         gfx_thumbnail_set_stream_delay(MUI_THUMBNAIL_STREAM_DELAY_SCROLLBAR_DRAG);
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("opening the keyboard releases the scrollbar and restores thumbnail timing",
               !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
               && gfx_thumb_get_ptr()->stream_delay == viewer->thumbnail_stream_delay);
         viewer->pointer_press_active = false;
         menu_st->input_state.pointer.y_accel = 6.0f;
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("keyboard drags cannot scroll the underlying menu",
               !(viewer->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
               && viewer->pointer.y_accel == 0.0f
               && menu_st->input_state.pointer.y_accel == 0.0f
               && (menu_st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED));
         /* The keyboard consumes the release without calling pointer_up. */
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(viewer->icon_size / 2,
               viewer->sys_bar_height + viewer->icon_size / 2);
         menu_st->input_state.pointer.flags = 0;
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("a release handled by the keyboard clears the cancelled press",
               !viewer->pointer_press_active);
         CHECK("keyboard masks header hover without moving the cursor",
               !materialui_header_action_highlighted(viewer, 0)
               && viewer->pointer.pos == menu_st->input_state.pointer.pos);
         menu_st->flags &= ~MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("header hover returns when the keyboard closes",
               materialui_header_action_highlighted(viewer, 0));
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
         {
            menu_handle_t *menu = menu_st->driver_data;
            const char *saved_text = menu->menu_state_text;
            uint64_t saved_state = menu->state;
            menu->menu_state_text = "Help";
            BIT64_SET(menu->state, MENU_STATE_RENDER_MESSAGEBOX);
            viewer->scroll_y = -12.0f;
            viewer->overscroll_target = 0.0f;
            viewer->overscroll_velocity = 4.0f;
            viewer->flags |= MUI_FLAG_OVERSCROLL_ACTIVE;
            materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
            CHECK("opening a message box settles the list at the top edge",
                  !(viewer->flags & MUI_FLAG_OVERSCROLL_ACTIVE)
                  && viewer->overscroll_velocity == 0.0f && viewer->scroll_y == 0.0f);
            viewer->flags |= MUI_FLAG_SCROLLBAR_DRAGGED;
            menu_st->input_state.pointer.y_accel = 6.0f;
            materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
            CHECK("message box releases the scrollbar and isolates the drag",
                  !(viewer->flags & MUI_FLAG_SCROLLBAR_DRAGGED)
                  && !(viewer->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
                  && menu_st->input_state.pointer.y_accel == 0.0f
                  && (menu_st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED));
            menu->menu_state_text = saved_text;
            menu->state = saved_state;
            menu_st->input_state.pointer.y_accel = 6.0f;
            materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
            CHECK("a held dialog drag stays cancelled after dismissal",
                  viewer->pointer_press_active && viewer->pointer_press_cancelled
                  && !(viewer->pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
                  && menu_st->input_state.pointer.y_accel == 0.0f);
            CHECK("a cancelled dialog drag cannot highlight Back",
                  !materialui_header_action_highlighted(viewer, 0));
            menu_st->input_state.pointer.flags = 0;
            test_release(viewer, 20, 200);
            materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
            CHECK("releasing a dismissed dialog drag restores hover",
                  !viewer->pointer_press_active
                  && materialui_header_action_highlighted(viewer, 0));
         }
         menu_st->input_state.pointer.type = MENU_POINTER_DISABLED;
         viewer->ignore_launch_press = true;
         viewer->media.settings_returning = true;
         materialui_render(viewer, VIDEO_SCALE_PACK(640, 480), false);
         CHECK("closing the viewer ends a pending settings return",
               !menu_media_controls_settings_active(&viewer->media));
         CHECK("disabled pointer cannot leave a launch press pending",
               !viewer->ignore_launch_press);
         menu_st->input_state.pointer = saved;
      }
      config_get_ptr()->bools.input_menu_singleclick_playlists = single_click;
   }
   test_prepare(viewer);
   {
      float delta = anim_get_ptr()->delta_time;
      viewer->browser_thumbnails_enabled = true;
      {
         menu_rows_t *parents = MENU_LIST_GET(menu_st->entries.list, 0);
         struct menu_row *parent = &parents->list[parents->size - 1];
         char *directory = parent->path;
         struct menu_row saved = list->list[0];
         size_t count = list->size;
         unsigned dims = viewer->last_dims;
         unsigned icon = viewer->icon_size;
         viewer->last_dims = VIDEO_SCALE_PACK(1280, 720);
         viewer->icon_size = 48;
         list->size = 1;
#ifdef HAVE_AUDIOMIXER
         list->list[0].type = FILE_TYPE_MUSIC;
         list->list[0].path = (char*)"track.wav";
         CHECK("audio without an artwork loader leaves the list full width",
               !materialui_browser_pane_width(viewer, menu_st));
         if (menu_media_music_supported(list->list[0].path))
         {
            /* A neighbouring album or movie already reserved the pane. */
            unsigned pane = viewer->browser_pane_width;
            size_t selected = menu_st->selection_ptr;
            menu_st->selection_ptr = 0;
            viewer->browser_pane_width = 400;
            materialui_browser_update(viewer, menu_st, false);
            materialui_pointer_down(viewer, 1000, 360, 0, NULL, NULL, 0);
            CHECK("a WAV placeholder accepts a pane press without loading artwork",
                  viewer->pointer_press_in_preview && !viewer->pointer_press_cancelled
                  && !viewer->browser_preview_due && !viewer->browser_thumbnail->music_player
                  && viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
            materialui_cancel_pointer_press(viewer);
            test_release(viewer, 1000, 360);
            viewer->browser_pane_width = pane;
            menu_st->selection_ptr = selected;
         }
         list->list[0].path = (char*)"track.FLAC";
         if (menu_media_music_supported(list->list[0].path))
         {
            CHECK("an album can use the wide preview pane",
                  materialui_browser_pane_width(viewer, menu_st) > 0);
            parent->path = (char*)"media.zip#folder";
            CHECK("archived music leaves the list full width",
                  !materialui_browser_pane_width(viewer, menu_st));
            parent->path = directory;
         }
#endif
         list->list[0].type = FILE_TYPE_MOVIE;
         list->list[0].path = (char*)"unsupported.unknownmedia";
         CHECK("unsupported movies leave the list full width",
               !materialui_browser_pane_width(viewer, menu_st));
#ifdef HAVE_RMP4
         list->list[0].path = (char*)"supported.mp4";
#else
         list->list[0].path = (char*)"supported.webm";
#endif
         CHECK("a supported movie reserves the preview pane",
               materialui_browser_pane_width(viewer, menu_st) > 0);
         parent->path = (char*)"media.zip#folder";
         CHECK("archived movies leave the list full width",
               !materialui_browser_pane_width(viewer, menu_st));
         {
            unsigned pane = viewer->browser_pane_width;
            viewer->last_dims = VIDEO_SCALE_PACK(480, 720);
            viewer->browser_pane_width = materialui_browser_pane_width(viewer, menu_st);
            CHECK("compact archive movies leave no empty icon column",
                  !materialui_reserve_inline_preview(viewer, FILE_TYPE_MOVIE, list->list[0].path));
            CHECK("compact archive movies marked as plain files need no column",
                  !materialui_reserve_inline_preview(viewer, FILE_TYPE_PLAIN, list->list[0].path));
            CHECK("compact archive images still reserve their preview column",
                  materialui_reserve_inline_preview(viewer, FILE_TYPE_IMAGEVIEWER, "photo.png"));
            CHECK("unsupported images leave no empty icon column",
                  !materialui_reserve_inline_preview(viewer, FILE_TYPE_IMAGE, "photo.invalid"));
            parent->path = directory;
            viewer->browser_pane_width = materialui_browser_pane_width(viewer, menu_st);
            CHECK("leaving the archive restores compact movie previews",
                  materialui_reserve_inline_preview(viewer, FILE_TYPE_MOVIE, list->list[0].path));
            viewer->browser_pane_width = pane;
         }
         {
            size_t selected = menu_st->selection_ptr;
            char *movie = list->list[0].path;
            menu_st->selection_ptr = 0;
            viewer->browser_thumbnails_enabled = false;
            parent->path = (char*)"media.zip";
            list->list[0].type = FILE_TYPE_IMAGEVIEWER;
            list->list[0].path = (char*)"first.png";
            materialui_browser_update(viewer, menu_st, false);
            CHECK("Browser directory excludes inserted archive delimiter",
                  materialui_browser_directory_matches(viewer, "media.zip")
                  && !materialui_browser_directory_matches(viewer, "media.zip#")
                  && !materialui_browser_directory_matches(viewer, "media")
                  && !materialui_browser_directory_matches(viewer, NULL));
            CHECK("Browser path owns the archive filename",
                  materialui_browser_name(viewer) == viewer->browser_path + strlen("media.zip#")
                  && !strcmp(materialui_browser_name(viewer), "first.png"));
            list->list[0].path = (char*)"second.png";
            materialui_browser_update(viewer, menu_st, false);
            CHECK("another image at the archive root keeps the archive separator",
                  string_is_equal(viewer->browser_path, "media.zip#second.png"));
            parent->path = (char*)"media.zip#folder";
            materialui_browser_update(viewer, menu_st, false);
            CHECK("an archive subfolder uses a normal path separator",
                  string_is_equal(viewer->browser_path, "media.zip#folder/second.png")
                  || string_is_equal(viewer->browser_path, "media.zip#folder\\second.png"));
            list->list[0].type = FILE_TYPE_MOVIE;
            list->list[0].path = movie;
            materialui_browser_update(viewer, menu_st, false);
            CHECK("switching to a movie inside the same archive clears the path",
                  !*viewer->browser_path);
            CHECK("Browser path reset clears the borrowed name",
                  !viewer->browser_name_offset && !*materialui_browser_name(viewer));
            {
               char oversized[sizeof(viewer->browser_path)];
               memset(oversized, 'a', sizeof(oversized));
               memcpy(oversized + sizeof(oversized) - 5, ".png", 5);
               list->list[0].type = FILE_TYPE_IMAGEVIEWER;
               list->list[0].path = oversized;
               materialui_browser_update(viewer, menu_st, false);
               CHECK("Browser path rejects truncated preview names",
                     !*viewer->browser_path && !viewer->browser_name_offset
                     && !viewer->browser_preview && !viewer->browser_directory_len);
               list->list[0].type = FILE_TYPE_MOVIE;
               list->list[0].path = movie;
            }
            {
               const char *dir, *name;
               const char *path = "art/sub/a.png";
               CHECK("History directory borrows the path prefix",
                     materialui_history_directory(path, &dir, &name) == 8
                     && dir == path && !strcmp(name, "a.png"));
               CHECK("History directory handles bare filenames",
                     materialui_history_directory("b.png", &dir, &name) == 2
                     && !strcmp(dir, "." PATH_DEFAULT_SLASH()) && !strcmp(name, "b.png"));
            }
            parent->path = directory;
            materialui_browser_update(viewer, menu_st, false);
            CHECK("the same movie resolves outside the archive",
                  string_is_equal(materialui_browser_name(viewer), movie));
            list->list[0].type = FILE_TYPE_DIRECTORY;
            materialui_browser_update(viewer, menu_st, false);
            CHECK("a directory with the cached movie name clears the preview",
                  !*viewer->browser_path);
            list->list[0].type = FILE_TYPE_MOVIE;
            materialui_browser_update(viewer, menu_st, false);
            CHECK("the movie resolves again after a same-name directory",
                  string_is_equal(materialui_browser_name(viewer), movie));
            list->list[0].path = (char*)"unsupported.unknownmedia";
            materialui_browser_update(viewer, menu_st, false);
            CHECK("a replaced movie row does not inherit the previous format",
                  !*viewer->browser_path);
            viewer->browser_thumbnails_enabled = true;
            menu_st->selection_ptr = selected;
         }
         list->list[0] = saved;
         list->size = count;
         viewer->last_dims = dims;
         viewer->icon_size = icon;
      }
      anim_get_ptr()->delta_time = 100.0f;
      materialui_browser_update(viewer, menu_st, false);
      CHECK("slow preceding frame does not bypass the preview delay",
            viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
      {
         unsigned dims = viewer->last_dims;
         unsigned pane = viewer->browser_pane_width;
         char initial = viewer->browser_path[viewer->browser_name_offset];
         viewer->last_dims = VIDEO_SCALE_PACK(1280, 720);
         viewer->browser_pane_width = 480;
         {
            unsigned edge = 1280 - VIDEO_SCALE_W(viewer->nav_bar_layout_dims) - 480;
            materialui_pointer_down(viewer, edge - 2, 360, 0, NULL, NULL, 0);
            test_release(viewer, edge + 2, 360);
            CHECK("crossing the preview divider cannot open the viewer",
                  !test_showing(viewer)
                  && viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
         }
         /* Selection changed before the old preview was redrawn. */
         viewer->browser_path[viewer->browser_name_offset] = '?';
         test_release(viewer, 1000, 360);
         CHECK("a stale preview tap cannot open the new selection",
               !test_showing(viewer)
               && viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
         viewer->browser_path[viewer->browser_name_offset] = initial;
         {
            struct menu_row *item = &list->list[menu_st->selection_ptr];
            char *path = item->path;
            materialui_pointer_down(viewer, 1000, 360, 0, NULL, NULL, 0);
            item->path = (char*)"replacement.mp4";
            materialui_browser_update(viewer, menu_st, false);
            test_release(viewer, 1000, 360);
            CHECK("a redrawn preview requires a fresh tap",
                  !test_showing(viewer)
                  && viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
            item->path = path;
            materialui_browser_update(viewer, menu_st, false);
         }
         materialui_pointer_down(viewer, 1000, 360, 0, NULL, NULL, 0);
         materialui_cancel_pointer_press(viewer);
         materialui_cancel_pointer_press(viewer);
         test_release(viewer, 1000, 360);
         CHECK("a late release cannot open a cancelled preview",
               !test_showing(viewer)
               && viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
         /* Another input can open the viewer before a late release. */
         materialui_pointer_down(viewer, 1000, 360, 0, NULL, NULL, 0);
         materialui_cancel_pointer_press(viewer);
         viewer->flags |= MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
         materialui_pointer_up(viewer, 800, 360, 0,
               MENU_INPUT_GESTURE_SWIPE_LEFT, NULL, NULL, 0);
         CHECK("a cancelled preview swipe cannot dismiss the viewer",
               test_showing(viewer));
         viewer->flags &= ~MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
         materialui_pointer_down(viewer, 1000, 360, 0, NULL, NULL, 0);
         materialui_cancel_pointer_press(viewer);
         viewer->flags |= MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
         materialui_pointer_up(viewer, 1000, 360, 0,
               MENU_INPUT_GESTURE_LONG_PRESS, NULL, NULL, 0);
         CHECK("a cancelled preview hold cannot dismiss the viewer",
               test_showing(viewer));
         viewer->flags &= ~MUI_FLAG_SHOW_FULLSCREEN_THUMBNAILS;
         viewer->last_dims = dims;
         viewer->browser_pane_width = pane;
      }
      menu_st->current_time_us += 49000;
      materialui_browser_update(viewer, menu_st, false);
      CHECK("brief selection does not open a movie decoder",
            viewer->browser_thumbnail->status == GFX_THUMBNAIL_STATUS_UNKNOWN);
      menu_st->current_time_us -= 49000;
      viewer->browser_thumbnails_enabled = false;
      materialui_browser_update(viewer, menu_st, false);
      CHECK("hiding a pending preview clears its delay",
            viewer->browser_preview_due == 0);
      viewer->media.settings_returning = true;
      viewer->browser_thumbnail->status = GFX_THUMBNAIL_STATUS_MISSING;
      materialui_browser_update(viewer, menu_st, true);
      CHECK("missing media releases the pending settings return",
            !viewer->media.settings_returning);
      viewer->browser_thumbnail->status = GFX_THUMBNAIL_STATUS_UNKNOWN;
      {
         char initial = viewer->browser_path[viewer->browser_name_offset];
         size_t selected = menu_st->selection_ptr;
         /* The old row now belongs to a different file. */
         viewer->browser_path[viewer->browser_name_offset] = '?';
         viewer->media.settings_returning = true;
         materialui_media_settings_show(viewer);
         CHECK("a removed file cannot reopen the replacement row",
               !test_showing(viewer) && !viewer->media.settings_returning
               && menu_st->selection_ptr == selected);
         viewer->browser_path[viewer->browser_name_offset] = initial;
         {
            struct menu_row *item = &list->list[selected];
            unsigned type = item->type;
            item->type = FILE_TYPE_DIRECTORY;
            viewer->media.settings_returning = true;
            materialui_media_settings_show(viewer);
            CHECK("a same-name directory cannot reopen the viewer",
                  !test_showing(viewer) && !viewer->media.settings_returning);
            materialui_browser_update(viewer, menu_st, false);
            CHECK("a directory with a movie extension has no preview path",
                  !*viewer->browser_path && !viewer->browser_preview);
            item->type = type;
         }
      }
      anim_get_ptr()->delta_time = delta;
   }
#endif
   CHECK("closed browser does not upload hidden video",uploads==0);
   CHECK("movie activation is consumed before core launch",
         test_action(viewer,MENU_ACTION_OK)==MENU_ACTION_NOOP
         &&test_showing(viewer));
   if(failures)goto media_test_done;
#ifdef TEST_MATERIALUI
   {
      bool hidden = viewer->media.mailbox.views[gfx_media_read_slot(&viewer->media.mailbox.slots)].statusbars_hidden;
      if (getenv("MEDIA_TEST_SETTINGS"))
      {
         /* A context reset can discard the texture while Settings is open. */
         gfx_thumbnail_reset(viewer->browser_thumbnail);
         viewer->media.settings_returning = true;
         materialui_browser_update(viewer, menu_st, false);
         CHECK("settings return requests unloaded browser media",
               viewer->browser_thumbnail->status != GFX_THUMBNAIL_STATUS_UNKNOWN);
      }
      viewer->media.mailbox.views[gfx_media_read_slot(&viewer->media.mailbox.slots)].statusbars_hidden = false;
      materialui_render_fullscreen_thumbnails(viewer, disp_get_ptr(), NULL,
            VIDEO_SCALE_PACK(32, 0), 32, menu_st->selection_ptr);
      CHECK("a collapsed viewport keeps the movie viewer open", test_showing(viewer));
      viewer->media.mailbox.views[gfx_media_read_slot(&viewer->media.mailbox.slots)].statusbars_hidden = hidden;
      if (!test_showing(viewer)) goto media_test_done;
   }
#endif
   for(tick=0;tick<2000;tick++)
   {
      render(menu_st);
      if((native_gpu?test_thumbnail(viewer)->texture!=0:uploads!=0)
            &&viewer->media.controls.target.user)break;
      retro_sleep(1);
   }
   if(native_gpu)
   {
      gfx_surface_player_t *player=(gfx_surface_player_t*)test_thumbnail(viewer)->anim_player;
      CHECK("real movie reaches the GPU texture",test_thumbnail(viewer)->texture!=0);
      CHECK("preview uses the decoding worker",player&&player->threaded);
      if(getenv("MEDIA_TEST_HDR_AV1"))
      {
         gfx_surface_t *surface=(gfx_surface_t*)test_thumbnail(viewer)->anim_surface;
         CHECK("HDR AV1 preserves 10-bit samples at the importer",surface&&surface->imported
               &&(surface->import.pixfmt==IMAGE_PIXFMT_P010
                  ||surface->import.pixfmt==IMAGE_PIXFMT_YUV10_FP16));
         CHECK("coded HDR metadata reaches the importer",surface
               &&surface->import.color.max_cll==1000&&surface->import.color.max_fall==400
               &&surface->import.color.transfer==test_hdr_transfer());
      }
      CHECK("preview uses the windowed file feeder",test_thumbnail(viewer)->anim_sess
            &&gfx_anim_preview_windowed((gfx_anim_preview_t*)test_thumbnail(viewer)->anim_sess));
   }
   else CHECK("real movie pixels reach texture boundary",uploads&&uploaded_pixels);
   CHECK("browser media controls are reachable",viewer->media.controls.target.user==test_thumbnail(viewer));
   CHECK("fullscreen statusbar modes", media_statusbars_check(menu_st, &viewer->media, render));
   if (getenv("MEDIA_TEST_MIXED_NAVIGATION"))
   {
      CHECK("mixed media browsing", media_mixed_navigation_check(menu_st,
            argv[1], &viewer->media, test_folder_shown, test_history_ready,
            test_history_image, render));
      goto media_test_done;
   }
   if (getenv("MEDIA_TEST_CADENCE_HZ"))
   {
      CHECK("movie timestamps supply stable source cadence",
            media_cadence_check(menu_st, &viewer->media, render));
   }
   if (folder)
   {
      CHECK("natural folder playback reaches next episode and stops",
            media_folder_drive(menu_st, &viewer->media, render,
                  test_folder_stage, test_folder_shown, viewer));
      test_action(viewer, MENU_ACTION_CANCEL);
      render(menu_st);
      CHECK("Back cancels the folder queue", !test_showing(viewer) && !viewer->media.queue);
#if defined(TEST_MATERIALUI)
      gfx_thumbnail_reset(viewer->browser_thumbnail);
#else
      gfx_thumbnail_reset(&viewer->thumbnails.left);
      gfx_thumbnail_reset(&viewer->thumbnails.right);
#endif
      goto media_test_done;
   }
#ifdef _WIN32
   if (getenv("MEDIA_TEST_MODAL_MODE"))
   {
      CHECK(getenv("MEDIA_TEST_MODAL_AUDIO_ONLY")
            ? "movie audio continues inside the native modal loop without capture"
            : "movie pixels and audio continue inside the native modal loop",
            native_gpu && media_native_modal_playback(menu_st, test_current_target));
      goto media_test_done;
   }
#endif
   if (getenv("MEDIA_TEST_WINDOW_TOGGLE"))
   {
      CHECK("window fullscreen toggles retain seeking and updating pixels",
            native_gpu && media_native_window_toggle(menu_st, render,
               test_current_target));
      goto media_test_done;
   }
   if (getenv("MEDIA_TEST_AUDIO_TRACKS"))
   {
      int selected;
      CHECK("real menu audio selector preserves position and pause",
            media_test_audio_tracks(&viewer->media, menu_st, render_subtitles));
      selected = viewer->media.controls.target.audio_track_index;
      driver_uninit(DRIVER_VIDEO_MASK, DRIVER_LIFETIME_RESET);
      drivers_init(config_get_ptr(), DRIVER_VIDEO_MASK, DRIVER_LIFETIME_RESET, false);
      viewer = (test_viewer_t*)menu_st->userdata;
      CHECK("selected audio survives video reinit",
            media_test_audio_restored(&viewer->media, selected, menu_st, render_subtitles));
      goto media_test_done;
   }
   CHECK("confirm pauses through menu adapter",
         test_action(viewer,MENU_ACTION_OK)==MENU_ACTION_NOOP
         &&gfx_thumbnail_get_playback_state(test_thumbnail(viewer),menu_st->current_time_us,&state)&&state.paused);
   CHECK("sidecar subtitle owner, delay and disable apply",
         media_test_subtitles(&viewer->media, menu_st, render_subtitles));
   if(native_gpu)
   {
      gfx_media_target_t target=viewer->media.controls.target;
      uint32_t first=0,middle=0,again=0;
      unsigned burst;
      for(tick=0;tick<2000&&(test_thumbnail(viewer)->alpha<0.9999f||!test_fade_ready(viewer));tick++)
      { render(menu_st);retro_sleep(1); }
      CHECK("thumbnail fades complete before pixel comparison",test_thumbnail(viewer)->alpha>=0.9999f&&test_fade_ready(viewer));
      CHECK("paused start picture reaches renderer",media_native_seek_capture(menu_st,render,&target,first_video_us,0,0,0,&first));
      if(getenv("MEDIA_TEST_HDR_TIMELINE"))CHECK("start picture has initial HDR metadata",test_hdr_import_matches(viewer,1000,400));
      CHECK("seek changes the rendered movie picture",media_native_seek_capture(menu_st,render,&target,first_video_us+375000,first,1,1,&middle));
      if(getenv("MEDIA_TEST_HDR_TIMELINE"))CHECK("forward seek imports changed HDR metadata",test_hdr_import_matches(viewer,2000,600));
      CHECK("backward seek restores the rendered picture",media_native_seek_capture(menu_st,render,&target,first_video_us,first,-1,2,&again));
      if(getenv("MEDIA_TEST_HDR_TIMELINE"))CHECK("backward seek restores initial HDR metadata",test_hdr_import_matches(viewer,1000,400));
      for(burst=0;burst<16;burst++)
      {
         CHECK("burst request accepted",target.seek(target.user,burst&1?first_video_us+375000:first_video_us,cpu_features_get_time_usec()));
         render(menu_st);retro_sleep(1);
      }
      CHECK("latest burst target reaches renderer while paused",media_native_seek_capture(menu_st,render,&target,first_video_us+375000,first,1,3,&middle));
      if(getenv("MEDIA_TEST_HDR_TIMELINE"))CHECK("latest burst imports changed HDR metadata",test_hdr_import_matches(viewer,2000,600));
      printf("rendered media hashes: %08x %08x %08x\n",first,middle,again);
   }
   render(menu_st);
   selection=(unsigned)menu_st->selection_ptr;
   x=(unsigned)(viewer->media.controls.layout.timeline.x+viewer->media.controls.layout.timeline.w/2);
   y=(unsigned)(viewer->media.controls.layout.timeline.y+1);
   menu_st->input_state.pointer.type=MENU_POINTER_MOUSE;
   menu_st->input_state.pointer.pos=VIDEO_POS_PACK(0,0);menu_st->input_state.pointer.flags=0;render(menu_st);
   menu_st->input_state.pointer.pos=VIDEO_POS_PACK(x,y);menu_st->input_state.pointer.flags=MENU_INP_PTR_FLG_PRESSED;
   render(menu_st);CHECK("timeline press captured",viewer->media.controls.dragging);
   test_release(viewer,x,y);
   CHECK("release keeps fullscreen and browser selection",
         test_showing(viewer)&&menu_st->selection_ptr==selection);
   menu_st->input_state.pointer.flags=0;
   for(tick=0;tick<2000&&seeking;tick++)
   {
      render(menu_st);gfx_thumbnail_get_playback_state(test_thumbnail(viewer),menu_st->current_time_us,&state);
      seeking=state.seeking;retro_sleep(1);
   }
   printf("texture seek: pending=%d paused=%d position_us=%ld ticks=%d\n",
         (int)seeking,(int)state.paused,(long)state.position_us,tick);
   CHECK("seek lands while user pause is preserved",!seeking&&state.paused&&state.position_us>0);
   {
      int64_t position = state.position_us;
      bool restored = false;
      driver_uninit(DRIVER_VIDEO_MASK, DRIVER_LIFETIME_RESET);
      drivers_init(config_get_ptr(), DRIVER_VIDEO_MASK, DRIVER_LIFETIME_RESET, false);
      viewer = (test_viewer_t*)menu_st->userdata;
      old_poke = video->poke;
      if (!native_gpu)
         video->poke = &poke;
      for (tick = 0; tick < 2000 && !restored; tick++)
      {
         render(menu_st);
         restored = gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
               menu_st->current_time_us, &state)
               && !state.seeking && state.paused
               && state.position_us >= position - 100000
               && state.position_us <= position + 100000;
         if (!restored)
            retro_sleep(1);
      }
      CHECK("video reinit preserves the paused movie position", restored);
   }
   CHECK("Stop is consumed by the transport",test_action(viewer,MENU_ACTION_START)==MENU_ACTION_NOOP);
   seeking=true;
   for(tick=0;tick<2000&&seeking;tick++)
   {
      render(menu_st);
      gfx_thumbnail_get_playback_state(test_thumbnail(viewer),menu_st->current_time_us,&state);
      seeking=state.seeking;retro_sleep(1);
   }
   CHECK("Stop lands at the start and stays paused",!seeking&&state.paused&&state.position_us==0);

#if defined(TEST_MATERIALUI)
   {
      unsigned back_x = viewer->icon_size / 2;
      unsigned back_y = viewer->sys_bar_height + viewer->icon_size / 2;
      unsigned bars = config_get_ptr()->uints.media_player_statusbars;
      config_get_ptr()->uints.media_player_statusbars = 2;
      render(menu_st);
      materialui_pointer_down(viewer, back_x, back_y, 0, NULL, NULL, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(back_x, back_y);
      menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
      config_get_ptr()->uints.media_player_statusbars = 1;
      render(menu_st);
      CHECK("revealing the header does not highlight Back",
            !materialui_header_action_highlighted(viewer, 0));
      menu_st->input_state.pointer.flags = 0;
      test_release(viewer, back_x, back_y);
      CHECK("revealing the header cannot trigger Back", test_showing(viewer));
      render(menu_st);
      CHECK("movie controls are active before header Back",
            viewer->media.controls.target.user && !viewer->media.controls.statusbars_hidden);
      {
         gfx_media_rect_t play = viewer->media.controls.layout.buttons[0];
         unsigned px = play.x + play.w / 2;
         unsigned py = play.y + play.h / 2;
         materialui_pointer_down(viewer, px, viewer->media.controls.layout.panel.y - 10,
               0, NULL, NULL, 0);
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(px, py);
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
         render(menu_st);
         CHECK("dragging from the movie onto Play leaves it unhighlighted",
               viewer->media.controls.hover < 0);
         menu_st->input_state.pointer.flags = 0;
         materialui_pointer_up(viewer, px, py, 0, MENU_INPUT_GESTURE_SWIPE_DOWN, NULL, NULL, 0);
         CHECK("a movie drag ending on Play keeps playback paused",
               gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
                  menu_st->current_time_us, &state) && state.paused);
         materialui_pointer_down(viewer, play.x, py, 0, NULL, NULL, 0);
         CHECK("Play captures the initial press", viewer->media.controls.press_target == 0);
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(play.x - 1, py);
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
         render(menu_st);
         CHECK("one pixel of motion keeps Play highlighted before dragging",
               viewer->media.controls.hover == 0);
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(x, y);
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
         render(menu_st);
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(px, py);
         render(menu_st);
         CHECK("a cancelled drag cannot highlight Play again",
               viewer->media.controls.hover < 0);
         menu_st->input_state.pointer.flags = 0;
         materialui_pointer_up(viewer, px, py, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
         CHECK("dragging away and back to Play keeps the movie paused",
               gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
                  menu_st->current_time_us, &state) && state.paused
               && !viewer->media.controls.held && !viewer->media.controls.release_inhibit);
         render(menu_st);
         CHECK("mouse hover returns to Play after release",
               viewer->media.controls.hover == 0);
         materialui_pointer_down(viewer, px, py, 0, NULL, NULL, 0);
         interrupt_media_press(menu_st);
         test_release(viewer, px, py);
         CHECK("a Play press interrupted by a dialog leaves the movie paused",
               gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
                  menu_st->current_time_us, &state) && state.paused);
         /* No idle frame between the cancelled release and the next tap. */
         materialui_pointer_down(viewer, px, py, 0, NULL, NULL, 0);
         test_release(viewer, px, py);
         CHECK("the first Play tap after dismissal resumes playback",
               gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
                  menu_st->current_time_us, &state) && !state.paused);
         materialui_pointer_down(viewer, px, py, 0, NULL, NULL, 0);
         test_release(viewer, px, py);
         CHECK("a second tap pauses playback again",
               gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
                  menu_st->current_time_us, &state) && state.paused);
      }
      materialui_pointer_down(viewer, back_x, back_y, 0, NULL, NULL, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(x, y);
      menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
      render(menu_st);
      CHECK("dragging from Back across the timeline cannot start a seek",
            !viewer->media.controls.held && !viewer->media.controls.dragging);
      menu_st->input_state.pointer.flags = 0;
      materialui_pointer_up(viewer, x, y, 0, MENU_INPUT_GESTURE_SWIPE_RIGHT, NULL, NULL, 0);
      CHECK("a swipe from Back leaves the next playback tap available",
            test_showing(viewer) && !viewer->media.controls.release_inhibit);
      materialui_pointer_down(viewer, x, y, 0, NULL, NULL, 0);
      CHECK("the next timeline press is captured", viewer->media.controls.dragging);
      interrupt_media_press(menu_st);
      CHECK("a message box cancels the scrub without seeking",
            !viewer->media.controls.dragging && !viewer->media.controls.held
            && gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
               menu_st->current_time_us, &state) && !state.seeking && state.position_us == 0);
      test_release(viewer, x, y);
      materialui_pointer_down(viewer, x, y, 0, NULL, NULL, 0);
      CHECK("a fresh scrub works immediately after dialog dismissal",
            viewer->media.controls.dragging);
      {
         void *target = viewer->media.controls.target.user;
         menu_st->flags |= MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
         materialui_render(viewer, viewer->last_dims, false);
         CHECK("keyboard cancels the scrub but keeps the active movie",
               target && viewer->media.controls.target.user == target
               && viewer->media.fullscreen && !viewer->media.controls.dragging
               && !viewer->media.controls.held);
         menu_st->flags &= ~MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
         menu_st->input_state.pointer.flags = 0;
         test_release(viewer, x, y);
         materialui_pointer_down(viewer, x, y, 0, NULL, NULL, 0);
         CHECK("the timeline accepts a fresh press as the keyboard closes",
               viewer->media.controls.dragging);
      }
      {
         gfx_media_controls_t *controls = &viewer->media.controls;
         gfx_media_rect_t play = controls->layout.buttons[0];
         int64_t middle = controls->drag_us;
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(x + 1, y);
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
         render(menu_st);
         CHECK("timeline tap preview stays at the press origin before dragging",
               controls->dragging && controls->drag_us == middle);
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(
               play.x + play.w / 2, play.y + play.h / 2);
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
         render(menu_st);
         CHECK("scrubbing across Play does not highlight it", controls->hover != 0);
         CHECK("scrubbing across Play still tracks horizontal movement",
               controls->dragging && controls->drag_us < middle);
         menu_st->input_state.pointer.flags = 0;
      }
      materialui_pointer_up(viewer, back_x, back_y, 0, MENU_INPUT_GESTURE_NONE, NULL, NULL, 0);
      CHECK("releasing a timeline drag over Back keeps the viewer open",
            test_showing(viewer) && !viewer->media.controls.dragging);
      {
         unsigned dims = viewer->last_dims;
         materialui_pointer_down(viewer, back_x, back_y, 0, NULL, NULL, 0);
         menu_st->input_state.pointer.pos = VIDEO_POS_PACK(back_x, back_y);
         menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
         materialui_render(viewer, VIDEO_SCALE_PACK(VIDEO_SCALE_H(dims),
               VIDEO_SCALE_W(dims)), false);
         materialui_render(viewer, dims, false);
         menu_st->input_state.pointer.flags = 0;
         test_release(viewer, back_x, back_y);
         CHECK("rotating during a Back press keeps the movie open",
               test_showing(viewer) && menu_st->selection_ptr == selection);
      }
      materialui_pointer_down(viewer, back_x, back_y, 0, NULL, NULL, 0);
      menu_st->input_state.pointer.pos = VIDEO_POS_PACK(back_x, back_y);
      menu_st->input_state.pointer.flags = MENU_INP_PTR_FLG_PRESSED;
      render(menu_st);
      CHECK("pressing visible Back highlights the arrow",
            materialui_header_action_highlighted(viewer, 0));
      menu_st->input_state.pointer.flags = 0;
      test_release(viewer, back_x, back_y);
      config_get_ptr()->uints.media_player_statusbars = bars;
      CHECK("header Back closes the movie without leaving the list",
            !test_showing(viewer) && menu_st->selection_ptr == selection);
      render(menu_st);
   }
#else
   test_action(viewer,MENU_ACTION_CANCEL);render(menu_st);
#endif
   CHECK("Back closes the browser movie viewer",!test_showing(viewer));
#if defined(TEST_MATERIALUI)
   CHECK("closed browser movie is suspended",viewer->browser_suspended);
   test_action(viewer,MENU_ACTION_OK);render(menu_st);
   CHECK("reopening retains user pause",gfx_thumbnail_get_playback_state(test_thumbnail(viewer),
         menu_st->current_time_us,&state)&&state.paused);
#else
   CHECK("disabled thumbnails do not keep a hidden movie running",
         !viewer->thumbnails.left.anim_player&&!viewer->thumbnails.right.anim_player);
   gfx_thumbnail_request_file(menu_st->thumbnail_path_data->content_path,&viewer->thumbnails.right,0);
   gfx_thumbnail_set_paused(&viewer->thumbnails.right,true,menu_st->current_time_us);
   test_action(viewer,MENU_ACTION_OK);render(menu_st);
   CHECK("activation reuses an existing matching paused preview",
         gfx_thumbnail_get_playback_state(test_thumbnail(viewer),menu_st->current_time_us,&state)&&state.paused);
#endif
#if defined(TEST_MATERIALUI)
   CHECK("ordinary file installed",menu_rows_append(list,"notes.txt","",FILE_TYPE_PLAIN,0,0));
   menu_st->driver_ctx->list_insert(viewer,list,"notes.txt",directory,"",1,FILE_TYPE_PLAIN);
   menu_st->selection_ptr=1;render(menu_st);
   CHECK("ordinary file retires browser movie and controls",!*viewer->browser_path&&!viewer->media.controls.target.user);
   viewer->first_onscreen_entry=viewer->last_onscreen_entry=1;
   CHECK("ordinary file retains existing activation action",test_action(viewer,MENU_ACTION_OK)==MENU_ACTION_OK&&!test_showing(viewer));
   {
      float fade = gfx_thumb_get_ptr()->fade_duration;
      size_t next = list->size;
      CHECK("second movie installed", menu_rows_append(list, "next.mp4", "", FILE_TYPE_MOVIE, 0, 0));
      menu_st->driver_ctx->list_insert(viewer, list, "next.mp4", directory, "", next, FILE_TYPE_MOVIE);
      gfx_thumbnail_set_fade_duration(150.0f);
      menu_st->selection_ptr = 0;
      test_prepare(viewer);
      test_action(viewer, MENU_ACTION_OK);
      CHECK("movie viewer reopened", test_showing(viewer));
      viewer->fullscreen_thumbnail_alpha = 0.4f;
      test_action(viewer, MENU_ACTION_CANCEL);
      CHECK("Back clears a partially visible movie immediately",
            !test_showing(viewer) && viewer->fullscreen_thumbnail_alpha == 0.0f);
      test_action(viewer, MENU_ACTION_OK);
      CHECK("movie reopens after a partial fade", test_showing(viewer));
      viewer->fullscreen_thumbnail_alpha = 1.0f;
      test_action(viewer, MENU_ACTION_CANCEL);
      CHECK("Back clears the current movie immediately", !test_showing(viewer)
            && viewer->fullscreen_thumbnail_alpha == 0.0f);
      viewer->fullscreen_thumbnail_alpha = 0.6f;
      test_action(viewer, MENU_ACTION_OK);
      CHECK("reopening the same movie reverses its fade without a flash",
            test_showing(viewer) && viewer->fullscreen_thumbnail_alpha == 0.6f);
      test_action(viewer, MENU_ACTION_CANCEL);
      menu_st->selection_ptr = next;
      materialui_browser_update(viewer, menu_st, false);
      CHECK("new selection cannot inherit the previous viewer fade",
            viewer->fullscreen_thumbnail_alpha == 0.0f);
      gfx_thumbnail_set_fade_duration(fade);
   }
   gfx_thumbnail_reset(test_thumbnail(viewer));
#else
   gfx_thumbnail_reset(&viewer->thumbnails.left);gfx_thumbnail_reset(&viewer->thumbnails.right);
#endif
media_test_done:
   gfx_thumbnail_anim_worker_deinit();video->poke=old_poke;
   main_exit(NULL);printf("texture menu media: %u failure(s)\n",failures);return failures?1:0;
}
