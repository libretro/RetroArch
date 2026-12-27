/* The load content animation's icon.
 *
 * A start is resolved on the caller's thread and applied by the
 * widgets' owner. The icon is looked up under the directory the
 * widgets set at init, by the core's database name and then the
 * 'retroarch' fallback; the owner then loads it. Each case starts
 * the animation from a thread other than the owner's and checks
 * that the owner loads the icon the directory holds.
 *
 * The widget's source is included for its state. The surface takes
 * the pixels while the widget retains its local descriptor. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define RMDIR(p) _rmdir(p)
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0700)
#define RMDIR(p) rmdir(p)
#endif

#include <rthreads/rthreads.h>

#include "../../../gfx/widgets/gfx_widget_load_content_animation.c"

static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); fails++; } } while (0)

/* --- the frontend this widget reads --- */
static dispgfx_widget_t   test_dispwidget;
static core_info_t        test_core;
static char               test_core_path[] = "/cores/pcsx2_libretro.so";
static char               test_core_name[] = "LRPS2";
static char               test_core_id[]   = "pcsx2_libretro";
static const char        *test_content     = "/roms/Soulcalibur III (USA).chd";
static char               submitted[PATH_MAX_LENGTH];
static int                stills;
static gfx_surface_t     *still_handle     = (gfx_surface_t*)&stills;

dispgfx_widget_t *dispwidget_get_ptr(void) { return &test_dispwidget; }

const char *path_get(enum rarch_path_type type)
{
   if (type == RARCH_PATH_CONTENT)
      return test_content;
   if (type == RARCH_PATH_CORE)
      return test_core_path;
   return NULL;
}

bool core_info_find(const char *core_path, core_info_t **info)
{
   (void)core_path;
   *info = &test_core;
   return true;
}

bool path_is_valid(const char *path)
{
   struct stat st;
   return path && stat(path, &st) == 0;
}

static struct playlist_entry test_entry;
static char *playlist_path;
playlist_t *playlist_get_cached(void)
{
   return playlist_path ? (playlist_t*)&test_entry : NULL;
}
char *playlist_get_conf_path(playlist_t *p) { (void)p; return playlist_path; }
void playlist_get_index(playlist_t *p, size_t i,
      const struct playlist_entry **e) { (void)p; (void)i; *e = NULL; }
void playlist_get_index_by_path(playlist_t *p, const char *s,
      const struct playlist_entry **e) { (void)p; (void)s; *e = &test_entry; }
bool playlist_index_is_valid(playlist_t *p, size_t i, const char *a,
      const char *b) { (void)p; (void)i; (void)a; (void)b; return false; }
struct menu_state *menu_state_get_ptr(void)
{
   static struct menu_state st;
   return &st;
}

gfx_surface_t *gfx_surface_new_still(enum texture_filter_type f)
{ (void)f; stills++; return still_handle; }
bool gfx_surface_submit_file(gfx_surface_t *s, const char *path, bool rgba)
{
   (void)s; (void)rgba;
   strlcpy(submitted, path, sizeof(submitted));
   return true;
}
void gfx_surface_free(gfx_surface_t *s) { (void)s; }

/* The capped load: the size asked for, and the image handed over */
static unsigned           capped_at;
static int                capped_submits;
const struct image_row_sink image_texture_downscale_sink = { 0 };
bool image_texture_load_request_sink(struct texture_image *img,
      const char *path, const image_texture_request_t *req,
      unsigned cap, const struct image_row_sink *sink)
{
   (void)req;
   img->pixels = (uint32_t*)calloc(1, sizeof(uint32_t));
   if (!img->pixels)
      return false;
   strlcpy(submitted, path, sizeof(submitted));
   capped_at = (sink == &image_texture_downscale_sink) ? cap : 0;
   return true;
}
bool image_texture_scale(struct texture_image *img,
      unsigned upscale_threshold, unsigned downscale_cap)
{ (void)img; (void)upscale_threshold; (void)downscale_cap; return true; }
void image_texture_free(struct texture_image *img)
{ free(img->pixels); img->pixels = NULL; }
bool gfx_surface_take_image(gfx_surface_t *s, struct texture_image *img)
{
   (void)s;
   if (!img->pixels)
      return false;
   image_texture_free(img);
   capped_submits++;
   return true;
}
bool gfx_surface_wants_rgba(void) { return true; }
enum texture_filter_type gfx_display_texture_filter(void)
{ return (enum texture_filter_type)0; }

static unsigned reject_phases;
static unsigned attempted_phases;
static bool accept_phase(void)
{
   unsigned bit = 1u << p_w_load_content_animation_st.status;
   attempted_phases |= bit;
   return !(reject_phases & bit);
}
bool gfx_animation_push_widget(gfx_animation_ctx_entry_t *e)
{ (void)e; return accept_phase(); }
bool gfx_animation_kill_widget_by_tag(uintptr_t *t) { (void)t; return true; }
bool gfx_animation_timer_start_widget(float *t, gfx_timer_ctx_entry_t *e)
{ (void)t; (void)e; return accept_phase(); }
int font_driver_get_message_width(void *f, const char *m, size_t l, float s)
{ (void)f; (void)m; (void)s; return (int)l * 8; }
void gfx_display_blend_begin(gfx_display_ctx_driver_t *d, void *u) { (void)d; (void)u; }
void gfx_display_blend_end(gfx_display_ctx_driver_t *d, void *u) { (void)d; (void)u; }
static unsigned borrowed;
static void check_tint(float *color)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;
   float *palette[] = { state->bg_underlay_color, state->bg_shadow_top_color,
      state->bg_shadow_bottom_color, state->bg_color, state->icon_color,
      state->margin_shadow_left_color, state->margin_shadow_right_color };
   if (borrowed < 7 && color == palette[borrowed])
      borrowed++;
}
void gfx_display_draw_quad(gfx_display_t *p, void *d, unsigned vd, int x,
      int y, unsigned dims, unsigned rd, float *c, uintptr_t *t)
{ (void)p; (void)d; (void)vd; (void)x; (void)y; (void)dims; (void)rd; check_tint(c); (void)t; }
void gfx_widgets_draw_icon(void *u, void *d, unsigned vd, unsigned id,
      uintptr_t t, float x, float y, float r, float c, float s, float *col)
{ (void)u; (void)d; (void)vd; (void)id; (void)t; (void)x; (void)y; (void)r; (void)c; (void)s; check_tint(col); }
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   (void)msg;
   return "Preview";
}
static float last_text_y;
static uint32_t previous_color, last_color;
static unsigned draws;
static bool saw_progress;
static bool saw_prefix;
void gfx_widgets_draw_text_len(gfx_widget_font_data_t *f, const char *t, size_t len,
      float x, float y, unsigned dims, uint32_t c,
      enum text_alignment a, bool o)
{
   (void)f; (void)x; (void)y; (void)dims; (void)c; (void)a; (void)o;
   CHECK(len == strlen(t), "draw uses stored byte count");
   if (!strncmp(t, "100%  xxx", 9))
      saw_prefix = true;
   if (!strcmp(t, "RetroArch  100%"))
      saw_progress = true;
   previous_color = last_color;
   last_color = c;
   last_text_y = y;
   draws++;
}
void gfx_widgets_flush_text(unsigned vd, gfx_widget_font_data_t *f)
{ (void)vd; (void)f; }

/* --- the producer, on a thread of its own --- */
static bool started;

static void producer(void *unused)
{
   (void)unused;
   started = gfx_widget_start_load_content_animation();
}

static void start_and_apply(void)
{
   sthread_t *t;
   submitted[0] = '\0';
   stills       = 0;
   if ((t = sthread_create(producer, NULL)))
      sthread_join(t);
   gfx_widget_load_content_animation.iterate(&test_dispwidget,
         0, false, "", NULL, true);
}

static void touch(const char *dir, const char *file)
{
   char path[PATH_MAX_LENGTH];
   FILE *f;
   fill_pathname_join_special(path, dir, file, sizeof(path));
   if ((f = fopen(path, "wb")))
      fclose(f);
}

int main(void)
{
   char root[] = "load_content_icon_test.dir";
   char png[PATH_MAX_LENGTH];
   char want[PATH_MAX_LENGTH];
   gfx_widget_load_content_animation_state_t *state =
         &p_w_load_content_animation_st;

   fill_pathname_join_special(png, root, "png", sizeof(png));
   MKDIR(root);
   MKDIR(png);

   test_core.path              = test_core_path;
   test_core.display_name      = test_core_name;
   test_core.core_file_id.str  = test_core_id;
   test_core.databases         = (char*)"||Sony - PlayStation 2|";

   /* The widgets' init: the directory, then the widget's reset */
   strlcpy(test_dispwidget.monochrome_png_path, png,
         sizeof(test_dispwidget.monochrome_png_path));
   gfx_widget_load_content_animation.context_reset(true, 0, false, "",
         NULL, test_dispwidget.monochrome_png_path,
         test_dispwidget.gfx_widgets_path);

   /* Progress queued before a start must not carry into the new load. */
   gfx_widget_set_load_content_progress(73);

   /* 1. The system's own icon */
   touch(png, "Sony - PlayStation 2.png");
   touch(png, "retroarch.png");
   start_and_apply();
   fill_pathname_join_special(want, png, "Sony - PlayStation 2.png",
         sizeof(want));
   CHECK(started, "the animation starts");
   CHECK(state->progress == -1, "start resets earlier queued progress");
   gfx_widget_set_load_content_progress(12);
   gfx_widget_set_load_content_progress(87);
   gfx_widget_load_content_animation_apply_pending();
   CHECK(state->progress == 87, "progress follows queue order");
   gfx_widget_set_load_content_progress(101);
   gfx_widget_load_content_animation_apply_pending();
   CHECK(state->progress == 100, "progress stays capped");
   gfx_widget_set_load_content_progress(-1);
   gfx_widget_load_content_animation_apply_pending();
   CHECK(state->progress == -1, "progress can be hidden");
   CHECK(state->current->has_icon, "the system's icon is found");
   CHECK(stills == 1 && string_is_equal(submitted, want),
         "the owner loads the system's icon");
   gfx_widget_load_content_animation_reset();

   /* Reject successive phases. Each skipped phase must hand control
    * to the next, releasing the record when even fade-out fails. */
   {
      unsigned phase;
      unsigned expected = 0;
      for (phase = GFX_WIDGET_LOAD_CONTENT_FADE_IN;
           phase <= GFX_WIDGET_LOAD_CONTENT_FADE_OUT; phase++)
      {
         reject_phases = expected;
         expected |= 1u << phase;
         attempted_phases = 0;
         start_and_apply();
         CHECK(state->current == &load_content_slot, "sequential load reuses record");
         CHECK(attempted_phases == expected && (unsigned)state->status == phase,
               "first accepted transition owns the animation");
         gfx_widget_load_content_animation_reset();
      }
      reject_phases = expected;
      attempted_phases = 0;
      start_and_apply();
      CHECK(attempted_phases == expected && !state->current && !state->icon_texture &&
            state->status == GFX_WIDGET_LOAD_CONTENT_IDLE, "all transitions refused");
      CHECK(!retro_atomic_load_relaxed_int(&load_content_slot_busy), "failed start releases slot");
      reject_phases = 0;
   }

   /* The displayed label is shortened only after the icon lookup. */
   {
      char path[] = "lists/ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234.lpl";
      char history[] = "lists/content_history.lpl";
      const char *icon = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz1234.png";
      playlist_path = path;
      touch(png, icon);
      start_and_apply();
      fill_pathname_join_special(want, png, icon, sizeof(want));
      CHECK(string_is_equal(submitted, want), "full playlist name selects icon");
      CHECK(state->current->system_name_len == 54 &&
            string_is_equal(state->current->system_name,
               "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxy..."),
            "long playlist label retains ellipsis");
      gfx_widget_load_content_animation_reset();
      remove(want);

      memcpy(path + 6 + 50, "\xe2\x82\xac", 3);
      start_and_apply();
      CHECK(state->current->system_name_len == 53 &&
            !strcmp(state->current->system_name + 50, "..."),
            "ellipsis does not split UTF-8");
      gfx_widget_load_content_animation_reset();

      playlist_path = history;
      start_and_apply();
      CHECK(string_is_equal(state->current->system_name, test_core_name),
            "history playlist falls back to core name");
      gfx_widget_load_content_animation_reset();
      playlist_path = NULL;
   }

   /* 2. No icon for the system: the 'retroarch' one */
   fill_pathname_join_special(want, png, "Sony - PlayStation 2.png",
         sizeof(want));
   remove(want);
   start_and_apply();
   fill_pathname_join_special(want, png, "retroarch.png", sizeof(want));
   CHECK(state->current->has_icon, "the fallback icon is found");
   CHECK(stills == 1 && string_is_equal(submitted, want),
         "the owner loads the fallback icon");
   gfx_widget_load_content_animation_reset();

   /* 3. Laid out: the icon is made at the size it is drawn, and made
    *    again when a new layout changes that size */
   test_dispwidget.gfx_widget_fonts.regular.line_height = 20;
   test_dispwidget.gfx_widget_fonts.bold.line_height    = 25;
   gfx_widget_load_content_animation.layout(&test_dispwidget, false,
         "", NULL);
   CHECK(state->icon_y == ((float)VIDEO_SCALE_H(test_dispwidget.last_video_dims)
            - state->icon_size) * 0.5f && state->bg_y <= state->icon_y,
         "small viewports centre the icon without unsigned wrap");
   capped_at      = 0;
   capped_submits = 0;
   start_and_apply();
   CHECK(state->icon_size == 72 && capped_at == 72 && capped_submits == 1
         && string_is_equal(submitted, want),
         "the icon is loaded at the size it is drawn");
   /* A directory too long for the filename must not submit a partial
    * path or lose the filename needed by the next valid reset. */
   {
      char oversized[PATH_MAX_LENGTH];
      memset(oversized, 'x', sizeof(oversized) - 1);
      oversized[sizeof(oversized) - 1] = 0;
      gfx_widget_load_content_animation.context_reset(true, 0, false, "",
            NULL, oversized, test_dispwidget.gfx_widgets_path);
      CHECK(capped_submits == 1 && !state->icon_texture,
            "oversized directory skips the truncated path");
   }
   /* A reset changes the directory for this icon and later resizes. */
   gfx_widget_load_content_animation.context_reset(true, 0, false, "",
         NULL, root, test_dispwidget.gfx_widgets_path);
   fill_pathname_join_special(want, root, "retroarch.png", sizeof(want));
   CHECK(capped_submits == 2 && string_is_equal(submitted, want),
         "context reset switches the active artwork directory");
   submitted[0] = '\0';
   test_dispwidget.gfx_widget_fonts.regular.line_height = 30;
   capped_at = 0;
   gfx_widget_load_content_animation.layout(&test_dispwidget, false,
         "", NULL);
   CHECK(state->icon_size == 88 && capped_at == 88 && capped_submits == 3
         && string_is_equal(submitted, want),
         "a new size makes the icon again");
   capped_at = 0;
   gfx_widget_load_content_animation.layout(&test_dispwidget, false,
         "", NULL);
   CHECK(capped_at == 0 && capped_submits == 3,
         "the same size keeps the icon");
   gfx_widget_load_content_animation_reset();

   /* 4. No icons at all: none is loaded */
   fill_pathname_join_special(want, png, "retroarch.png", sizeof(want));
   remove(want);
   start_and_apply();
   CHECK(started && !state->current->has_icon && stills == 0,
         "with no icon the animation still starts, without one");
   gfx_widget_load_content_animation_reset();

   /* A full base title still has room for the longest suffix. */
   {
      static gfx_display_t display;
      static video_frame_info_t info;
      char title[600];
      memset(title, 'x', sizeof(title) - 1);
      title[sizeof(title) - 1] = 0;
      test_content = title;
      memcpy(title + 509, "\xe2\x82\xac", 3);
      start_and_apply();
      CHECK(state->current->content_name_len == 509 &&
            strlen(LOAD_CONTENT_TITLE(state->current)) == 509, "title keeps whole characters");
      gfx_widget_load_content_animation_reset();
      memset(title + 509, 'x', 3);
      test_dispwidget.last_video_dims = VIDEO_SCALE_PACK(6000, 720);
      start_and_apply();
      state->p_disp = &display;
      state->status = GFX_WIDGET_LOAD_CONTENT_WAIT;
      info.dims = VIDEO_SCALE_PACK(1280, 720);
      info.widget_load_title_color = 0xffaa11;
      info.widget_load_system_color = 0x31aaff;
      CHECK(state->current->content_name_len == 511, "base title is bounded");
      gfx_widget_set_load_content_progress_state(100);
      CHECK(!strcmp(LOAD_CONTENT_TITLE(state->current) + 511, "  100%"), "full suffix");
      borrowed = 0;
      gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
      CHECK(previous_color == 0xffaa11ff && last_color == 0x31aaffff,
            "independent title and system colors during loading");
      CHECK(borrowed == 7, "steady frame borrows every tint in draw order");
      {
         float scratch[16];
         float *base = state->bg_shadow_top_color;
         CHECK(load_content_tint(base, 0.5f, scratch) == scratch,
               "fade uses local scratch");
         CHECK(scratch[3] == 0.2f && scratch[7] == 0.2f &&
               scratch[11] == 0 && scratch[15] == 0 && base[3] == 0.4f,
               "fade preserves gradient and base opacity");
      }
      gfx_widget_set_load_content_progress_state(7);
      CHECK(!strcmp(LOAD_CONTENT_TITLE(state->current) + 511, "  7%"), "shorter suffix");
      gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
      gfx_widget_set_load_content_progress_state(-1);
      CHECK(strlen(LOAD_CONTENT_TITLE(state->current)) == 511, "hidden suffix restores title");
      gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
      CHECK(draws == 6, "title and system drawn at all three stages");
      {
         float top, center;
         test_dispwidget.last_video_dims = info.dims;
         gfx_widget_load_content_animation.layout(&test_dispwidget, false, "", NULL);
         gfx_widget_set_load_content_progress_state(100);
         gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
         CHECK(saw_prefix && strlen(LOAD_CONTENT_TITLE(state->current)) == 511,
               "overflow keeps progress visible before the intact title");
         test_dispwidget.last_video_dims = VIDEO_SCALE_PACK(6000, 720);
         gfx_widget_load_content_animation.layout(&test_dispwidget, false, "", NULL);
         CHECK(!strcmp(LOAD_CONTENT_TITLE(state->current) + 511, "  100%"),
               "wide resize restores suffix without another progress update");
         test_dispwidget.last_video_dims = info.dims;
         gfx_widget_load_content_animation.layout(&test_dispwidget, false, "", NULL);
         gfx_widget_set_load_content_progress_state(7);
         CHECK(!strncmp(LOAD_CONTENT_TITLE(state->current) - 4, "7%  x", 5),
               "short percentage abuts title");
         gfx_widget_set_load_content_progress_state(-1);
         info.widget_load_position = 1;
         gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
         top = last_text_y;
         info.widget_load_position = 2;
         gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
         center = last_text_y;
         info.widget_load_position = 3;
         gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
         CHECK(top < center && center < last_text_y, "three vertical banner positions");
         info.widget_load_placing = true;
         info.widget_preview_sample = 5;
         info.widget_load_position = 1;
         gfx_widget_load_content_animation_frame(&info, &test_dispwidget);
         CHECK(previous_color == 0xffaa11ff && last_color == 0x31aaffff,
               "preview uses the same title and system colors");
         CHECK(saw_progress, "preview draws selected percentage");
         CHECK(last_text_y == top + 60.0f, "top preview clears toolbar");
         CHECK(state->status == GFX_WIDGET_LOAD_CONTENT_WAIT &&
               strlen(LOAD_CONTENT_TITLE(state->current)) == 511, "preview preserves live title and phase");
         info.widget_load_placing = false;
      }
      gfx_widget_set_load_content_progress_state(80);
      CHECK(gfx_widget_start_load_content_animation(), "queue replacement");
      CHECK(load_content_pending != state->current, "replacement owns independent storage");
      gfx_widget_load_content_animation_apply_pending();
      CHECK(state->current && state->progress == -1, "replacement resets progress");
      gfx_widget_set_load_content_progress(73);
      CHECK(gfx_widget_start_load_content_animation(), "superseded start");
      gfx_widget_set_load_content_progress(99);
      CHECK(gfx_widget_start_load_content_animation(), "latest start");
      gfx_widget_set_load_content_progress(0);
      gfx_widget_load_content_animation_apply_pending();
      CHECK(state->current && state->progress == 0, "zero follows latest start");
      CHECK(gfx_widget_start_load_content_animation(), "queue pending start");
   }

   gfx_widget_set_load_content_progress(42);
   gfx_widget_load_content_animation.free();
   CHECK(!state->current, "teardown releases the active start");
   CHECK(!retro_atomic_load_relaxed_int(&load_content_slot_busy), "teardown releases slot");
   RMDIR(png);
   RMDIR(root);

   if (fails)
   {
      printf("%d failure(s)\n", fails);
      return 1;
   }
   printf("load_content_icon_test: all checks passed\n");
   return 0;
}
