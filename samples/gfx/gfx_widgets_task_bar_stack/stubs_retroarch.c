/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (stubs_retroarch.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (stubs_retroarch.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Everything gfx/gfx_widgets.c reaches for outside itself.
 *
 * The font metrics are the load-bearing ones.  gfx_widgets.c sizes
 * every message box from font_driver_get_message_width(), and the
 * width it gets back decides how many glyphs it will try to fit and
 * therefore how much it writes.  A stub returning zero would make the
 * layout arithmetic trivially satisfiable and hide exactly the
 * overflows this is looking for, so these return a plausible
 * proportional-ish width instead: it does not have to match any real
 * font, only to grow with the string and not be zero.
 *
 * The ten gfx_widget_t instances are the individual widgets, defined
 * under gfx/widgets.  Linking those would drag in the whole frontend;
 * they are dummies here with every hook NULL, which gfx_widgets.c
 * already handles because a build without HAVE_CHEEVOS or HAVE_NETWORKING
 * omits several of them for real.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <compat/strl.h>
#include <boolean.h>
#include <features/features_cpu.h>

#include "../../../gfx/gfx_widgets.h"
#include "../../../gfx/gfx_display.h"
#include "../../../gfx/gfx_animation.h"
#include "../../../retroarch.h"
#include "../../../configuration.h"
#include "../../../msg_hash.h"

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
bool stub_win32_modal_active;
bool win32_message_modal_active(void) { return stub_win32_modal_active; }
#endif

/* --- singletons --- */
static char s_video_state[1 << 16];
video_driver_state_t *video_state_get_ptr(void)
{ return (video_driver_state_t*)s_video_state; }

static const char paused_label[] = "Paused";
unsigned borrowed_pause_draws;
unsigned pause_measures;
bool alternate_pause_label;
bool alternate_edit_label;
unsigned remote_measures;
unsigned error_measures;
bool wide_error_label;
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   if (msg == MSG_REMOTE_PAD_EDIT)
      return alternate_edit_label ? "Modify" : "Edit";
   if (msg == MSG_REWINDING)
      return "Rewind";
   if (msg == MSG_FAST_FORWARD)
      return "Fast forward";
   if (msg == MSG_SLOW_MOTION)
      return "Slow motion";
   if (msg == MSG_PAUSED)
      return alternate_pause_label ? "Pause" : paused_label;
   if (msg == MSG_ERROR)
      return wide_error_label ? "Wide translated error" : "Long translated error";
   return "stub message";
}

unsigned *msg_hash_get_uint(enum msg_hash_action type)
{ static unsigned v; (void)type; return &v; }

/* --- font metrics --- */
unsigned leaderboard_measures, score_measures, progress_measures;
bool narrow_score_digit;
unsigned status_measures;
unsigned superseded_measures;
size_t last_measured_draw_len;

int font_driver_get_message_width(void *font_data, const char *msg,
      size_t len, float scale)
{
   (void)font_data;
   if (!msg)
      return 0;
   if (len == 1 && msg[0] == '1')
   {
      score_measures++;
      if (narrow_score_digit)
         return 6;
   }
   if (!strcmp(msg, "Burst") || !strcmp(msg, "2/10"))
      progress_measures++;
   if (!strcmp(msg, "RA ...") || !strcmp(msg, "! RA !"))
      leaderboard_measures++;
   if (!strcmp(msg, "Older"))
      superseded_measures++;
   if (!strcmp(msg, "Edit") || !strcmp(msg, "Modify"))
      remote_measures++;
   if (!strcmp(msg, "Long translated error") || !strcmp(msg, "Wide translated error"))
   {
      error_measures++;
      return wide_error_label ? 244 : 180;
   }
   if (msg == paused_label || !strcmp(msg, "Pause"))
      pause_measures++;
   if (msg == dispwidget_get_ptr()->gfx_widgets_status_text)
      status_measures++;
   if (len == 0)
      len = strlen(msg);
   /* Deliberately non-zero and proportional: a zero here would make
    * every "does this fit" test in gfx_widgets.c succeed and the
    * layout paths would never be stressed. */
   return (int)(len * 10 * (scale > 0.0f ? scale : 1.0f));
}

/* Bumped by the real font_driver when a font is freed or rebuilt;
 * gfx_widgets_font_sync() watches it. Constant here: the stub fonts
 * never change underneath. */
uint32_t font_driver_get_generation(void) { return 1; }

/* gfx_widgets asks which font the menu language wants. English here:
 * these tests are about widget layout, not the language mapping. */
/* Records that a font follows the menu language. Nothing to record
 * here: the stub fonts are never rebuilt. */
void font_driver_set_language_font(font_data_t *font,
      const char *pkg_dir, const char *default_path)
{
   (void)font; (void)pkg_dir; (void)default_path;
}

const char *font_driver_language_font_file(void) { return NULL; }

void font_driver_bind_block(void *font_data, void *block)
{ (void)font_data; (void)block; }
void font_driver_free(font_data_t *font) { (void)font; }

/* Retiring a font for a deferred release. No frame clock here and
 * nothing owning a GPU atlas, so this is the same no-op as the free
 * above. */
void font_driver_free_deferred(font_data_t *font) { (void)font; }

/* Whether the font already loaded is the one being asked for.
 * gfx_display_font_file() below never produces one, so the honest
 * answer is always no, which keeps gfx_widgets_font_init() on the
 * build path these tests exercise. */
bool font_driver_matches(const font_data_t *font,
      const char *path, float size)
{ (void)font; (void)path; (void)size; return false; }

/* The widgets turn blending on and off through gfx_display now, and
 * send its batch out at the end of their frame. Nothing draws here. */
static gfx_display_t stub_disp;
gfx_display_t *disp_get_ptr(void) { return &stub_disp; }
int menu_driver_media_startup_token(void) { return 0; }
void gfx_display_flush_batch(gfx_display_t *p_disp) { (void)p_disp; }
void gfx_display_blend_begin(gfx_display_ctx_driver_t *dispctx, void *data)
{ (void)dispctx; (void)data; }
void gfx_display_blend_end(gfx_display_ctx_driver_t *dispctx, void *data)
{ (void)dispctx; (void)data; }

/* --- display: signatures copied from gfx/gfx_display.h --- */
void gfx_display_set_output_dims(gfx_display_t *p_disp,
      unsigned output_dims)
{ (void)p_disp; (void)output_dims; }
unsigned gfx_display_output_dims(const gfx_display_t *p_disp,
      unsigned video_dims)
{ (void)p_disp; return video_dims; }
float video_driver_ui_display_aspect(void) { return 0.0f; }
#ifdef TEST_VOLUME_WIDGET
void test_volume_quad(int x, int y, unsigned w, unsigned h, const float *color);
#endif

void gfx_display_draw_quad(gfx_display_t *p_disp, void *data,
      unsigned video_dims,
      int x, int y, unsigned dims,
      unsigned ref_dims, float *color, uintptr_t *texture)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned w            = VIDEO_SCALE_W(dims);
   unsigned h            = VIDEO_SCALE_H(dims);
   unsigned width        = VIDEO_SCALE_W(ref_dims);
   unsigned height       = VIDEO_SCALE_H(ref_dims);
#ifdef TEST_VOLUME_WIDGET
   test_volume_quad(x, y, w, h, color);
#endif
 (void)p_disp; (void)data; (void)video_width; (void)video_height;
  (void)x; (void)y; (void)w; (void)h; (void)width; (void)height;
  (void)color; (void)texture; }

/* Recording variant: the point of this sample is where things land,
 * and rect_y is local to a static function. */
#define TEXT_RECORD_MAX 512
static char  s_rec_text[TEXT_RECORD_MAX][256];
static float s_rec_x[TEXT_RECORD_MAX];
static float s_rec_y[TEXT_RECORD_MAX];
static int   s_rec_count;

unsigned measured_draws;
void text_record_reset(void) { s_rec_count = 0; measured_draws = 0; }
int  text_record_count(void) { return s_rec_count; }
const char *text_record_text(int i) { return s_rec_text[i]; }
float text_record_x(int i) { return s_rec_x[i]; }
float text_record_y(int i) { return s_rec_y[i]; }

uint32_t last_measured_color;
void gfx_display_draw_text_len(
      const font_data_t *font, const char *text, size_t len,
      float x, float y, unsigned dims,
      uint32_t color, enum text_alignment text_align,
      float scale, bool shadows_enable, float shadow_offset,
      bool draw_outside)
{
   measured_draws++;
   last_measured_draw_len = len;
   last_measured_color = color;
   if (text == paused_label)
      borrowed_pause_draws++;
   if (len != strlen(text))
      abort();
   gfx_display_draw_text(font, text, x, y, dims, color, text_align,
         scale, shadows_enable, shadow_offset, draw_outside);
}

void gfx_display_draw_text(const font_data_t *font, const char *text,
      float x, float y, unsigned dims, uint32_t color,
      enum text_alignment text_align, float scale,
      bool shadows_enable, float shadow_offset, bool draw_outside)
{ (void)font; (void)dims;
  (void)color; (void)text_align; (void)scale; (void)shadows_enable;
  (void)shadow_offset; (void)draw_outside;
  if (text && s_rec_count < TEXT_RECORD_MAX)
  {
     strlcpy(s_rec_text[s_rec_count], text, sizeof(s_rec_text[0]));
     s_rec_x[s_rec_count] = x;
     s_rec_y[s_rec_count] = y;
     s_rec_count++;
  }
}

/* gfx_widgets_draw_icon() reaches the display driver through this
 * rather than through one of the helpers below, so it needs its own
 * stub even though nothing here draws. */
void gfx_display_draw(gfx_display_ctx_driver_t *dispctx,
      gfx_display_ctx_draw_t *draw, void *data,
      unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
 (void)dispctx; (void)draw; (void)data;
  (void)video_width; (void)video_height; }

void gfx_display_rotate_z(gfx_display_t *p_disp, math_matrix_4x4 *matrix,
      float cosine, float sine, void *data)
{ (void)p_disp; (void)matrix; (void)cosine; (void)sine; (void)data; }

void gfx_display_scissor_begin(gfx_display_t *p_disp, void *userdata,
      unsigned video_dims, int x, int y, unsigned dims)
{ (void)p_disp; (void)userdata; (void)video_dims;
  (void)x; (void)y; (void)dims; }

enum texture_filter_type gfx_display_texture_filter(void)
{ return TEXTURE_FILTER_LINEAR; }

/* gfx_widgets_init() bails immediately on a false here, so the whole
 * sweep would report a clean pass having initialised nothing.  The
 * harness asserts pushes > 0 to catch that, and this returns true so
 * it does not have to. */
bool gfx_display_init_first_driver(gfx_display_t *p_disp,
      bool video_is_threaded)
{ (void)p_disp; (void)video_is_threaded; return true; }

float gfx_display_get_dpi_scale(gfx_display_t *p_disp, void *settings_data,
      unsigned dims, bool fullscreen, bool is_widget)
{ (void)p_disp; (void)settings_data; (void)dims;
  (void)fullscreen; (void)is_widget; return 1.0f; }

/* Inspect borrowed rasters synchronously without retaining their pixels. */
#ifdef TEST_VOLUME_WIDGET
bool stub_capture_icons;
unsigned stub_icon_count;
unsigned stub_icon_pixels;
bool stub_decline_pause;
unsigned stub_icon_files;
unsigned stub_icon_ink[MENU_WIDGETS_ICON_LAST];
static gfx_surface_t stub_icons[MENU_WIDGETS_ICON_LAST];
#endif
gfx_surface_t *gfx_surface_still(gfx_surface_t **slot,
      enum texture_filter_type filter)
{
   (void)filter;
#ifdef TEST_VOLUME_WIDGET
   if (stub_capture_icons)
   {
      unsigned i;
      for (i = 0; i < MENU_WIDGETS_ICON_LAST; i++)
         if (slot == &dispwidget_get_ptr()->gfx_widgets_icons_textures[i])
            return *slot = &stub_icons[i];
   }
#endif
   (void)slot;
   return NULL;
}
bool gfx_surface_submit_path(gfx_surface_t *s, const char *path,
      bool supports_rgba)
{
#ifdef TEST_VOLUME_WIDGET
   if (stub_capture_icons)
      stub_icon_files++;
#endif
   (void)s; (void)path; (void)supports_rgba;
   return false;
}
bool gfx_surface_submit_image_now_borrowed(gfx_surface_t *s,
      struct texture_image *img)
{
#ifdef TEST_VOLUME_WIDGET
   if (stub_capture_icons)
   {
      unsigned i, ink = 0;
      if (stub_decline_pause && s == &stub_icons[MENU_WIDGETS_ICON_PAUSED])
         return false;
      for (i = 0; i < img->width * img->height; i++)
         ink += img->pixels[i] >> 24;
      stub_icon_ink[s - stub_icons] = ink;
      stub_icon_pixels += img->width * img->height;
      stub_icon_count++;
      return true;
   }
#endif
   (void)s; (void)img;
   return false;
}
bool gfx_surface_submit_buffer(gfx_surface_t *s,
      enum image_type_enum type, const void *buf, size_t len,
      bool supports_rgba)
{ (void)s; (void)type; (void)buf; (void)len; (void)supports_rgba;
  return false; }
void gfx_surface_free(gfx_surface_t *s) { (void)s; }

bool stub_stack_font;
font_data_t *gfx_display_font_file(gfx_display_t *p_disp, const char *fontpath,
      float font_size, bool is_threaded)
{
   static font_data_t font;
   (void)p_disp; (void)fontpath; (void)is_threaded;
   if (!stub_stack_font)
      return NULL;
   font.metrics.height = font_size;
   font.metrics.ascender = font_size * 0.8f;
   font.metrics.descender = -font_size * 0.2f;
   return &font;
}

/* --- animation --- */
bool stub_finish_animation;
bool stub_reject_animation;
unsigned stub_animation_attempts;
gfx_animation_ctx_entry_t stub_stack_move;
#ifdef TEST_PROGRESS_WIDGET
gfx_timer_ctx_entry_t *stub_capture_timer;
gfx_animation_ctx_entry_t *stub_capture_fade;
#endif
bool gfx_animation_push_widget(gfx_animation_ctx_entry_t *entry)
{
#ifdef TEST_PROGRESS_WIDGET
   if (stub_capture_fade)
   {
      stub_capture_fade->cb = entry->cb;
      stub_capture_fade->userdata = entry->userdata;
   }
#endif
   stub_animation_attempts++;
   if (stub_reject_animation)
      return false;
   if (stub_stack_font && entry->cb)
   {
      stub_stack_move.cb = entry->cb;
      stub_stack_move.userdata = entry->userdata;
   }
   if (stub_finish_animation)
      *entry->subject = entry->target_value;
   return true;
}
uintptr_t stub_last_killed_animation_tag;
bool gfx_animation_kill_widget_by_tag(uintptr_t *tag)
{ stub_last_killed_animation_tag = *tag; return true; }
unsigned stub_timer_starts;
bool stub_reject_timer;
bool gfx_animation_timer_start_widget(float *timer,
      gfx_timer_ctx_entry_t *timer_entry)
{
#ifdef TEST_PROGRESS_WIDGET
   if (stub_capture_timer)
      *stub_capture_timer = *timer_entry;
#else
   (void)timer_entry;
#endif
   stub_timer_starts++;
   if (timer)
      *timer = 0.0f;
   return !stub_reject_timer;
}
void gfx_animation_widgets_own(bool worker) { (void)worker; }
void gfx_animation_update_widgets(retro_time_t current_time,
      float ticker_speed, unsigned video_dims)
{ (void)current_time; (void)ticker_speed; (void)video_dims; }

/* --- the threaded video worker's widget step and its text handoff,
 *     which no test here drives --- */
static settings_t s_settings;
settings_t *config_get_ptr(void) { return &s_settings; }
retro_time_t cpu_features_get_time_usec(void) { return 0; }
char stub_status[NAME_MAX_LENGTH];
size_t stub_status_len;
void video_thread_status_text(const char *s, size_t len)
{
   stub_status_len = gfx_widgets_copy_status(stub_status, s, len);
}
bool video_driver_thread_wrapper_active(void) { return false; }
bool video_thread_run_queued(custom_command_method_t func, void *data)
{ (void)func; (void)data; return false; }

/* --- video driver --- */
uint32_t video_driver_get_disp_flags(void) { return 0; }
unsigned video_frame_ui_layer_dims(const video_frame_info_t *video_info,
      unsigned layer)
{ (void)layer; return video_info->dims; }
bool video_driver_get_viewport_info(struct video_viewport *vp)
{ (void)vp; return false; }
void video_driver_monitor_reset(void) { }
bool video_driver_texture_unload(uintptr_t *id) { (void)id; return true; }
void video_coord_array_free(video_coord_array_t *ca) { (void)ca; }

/* --- the individual widgets --- */
#define STUB_WIDGET(name) const gfx_widget_t name = { 0 }

#ifndef TEST_SCREENSHOT_WIDGET
STUB_WIDGET(gfx_widget_screenshot);
#else
unsigned stub_shot_submits, stub_shot_tickers;
gfx_surface_t *stub_shot_next;
static gfx_surface_t shot_surfaces[2];
gfx_surface_t *gfx_surface_new_still(enum texture_filter_type filter)
{
   (void)filter;
   stub_shot_next = &shot_surfaces[stub_shot_submits % 2];
   memset(stub_shot_next, 0, sizeof(*stub_shot_next));
   return stub_shot_next;
}
bool gfx_surface_submit_path_capped(gfx_surface_t *s, const char *path,
      bool rgba, unsigned cap)
{
   (void)rgba; (void)cap;
   stub_shot_submits++;
   s->decoding = !strcmp(path, "delayed");
   return true;
}
enum texture_filter_type gfx_display_texture_filter_latched(void)
{ return gfx_display_texture_filter(); }
gfx_animation_t *anim_widgets_get_ptr(void)
{ static gfx_animation_t anim; return &anim; }
bool gfx_animation_ticker_widget(gfx_animation_ctx_ticker_t *ticker)
{
   stub_shot_tickers++;
   strlcpy(ticker->s, ticker->str, ticker->s_len);
   return true;
}
#endif
#ifndef TEST_VOLUME_WIDGET
STUB_WIDGET(gfx_widget_volume);
#endif
#ifndef TEST_GENERIC_WIDGET
STUB_WIDGET(gfx_widget_generic_message);
#endif
#ifndef TEST_LIBRETRO_WIDGET
STUB_WIDGET(gfx_widget_libretro_message);
#endif
#ifndef TEST_PROGRESS_WIDGET
STUB_WIDGET(gfx_widget_progress_message);
#endif
STUB_WIDGET(gfx_widget_load_content_animation);
STUB_WIDGET(gfx_widget_camera_pip);
#ifdef TEST_ACHIEVEMENT_WIDGET
gfx_surface_t *rcheevos_get_badge_texture(const char *badge, bool locked, bool download)
{
   (void)badge; (void)locked; (void)download;
   return NULL;
}
#else
STUB_WIDGET(gfx_widget_achievement_popup);
#endif
#ifdef TEST_ACHIEVEMENT_WIDGET
bool stub_badge_pending;
gfx_surface_t *rcheevos_get_badge_texture_ex(const char *badge, bool locked,
      bool download, bool *pending)
{
   *pending = stub_badge_pending;
   return rcheevos_get_badge_texture(badge, locked, download);
}
#else
STUB_WIDGET(gfx_widget_leaderboard_display);
#endif
STUB_WIDGET(gfx_widget_netplay_chat);
STUB_WIDGET(gfx_widget_netplay_ping);

/* Producers ask the surface layer what the driver wants before they
 * decode; with no driver here the answer is what a software path
 * takes: ARGB words. */
bool gfx_surface_wants_rgba(void)
{
   return false;
}

/* No frame here carries a core's views, so widgets lay out at the
 * output size. */
unsigned video_views_ui_dims(const video_views_layout_t *layout,
      unsigned dims)
{
   (void)layout;
   return dims;
}
