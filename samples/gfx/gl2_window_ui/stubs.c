/* The frontend symbols gfx/drivers/gl2.c refers to. The menu's frame
 * is counted, with the window bound when it ran. */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "../../../configuration.h"
#include "../../../runloop.h"
#include "../../../record/record_driver.h"
#include "../../../gfx/video_driver.h"
#include "../../../gfx/video_thread_wrapper.h"
#include "../../../gfx/font_driver.h"
#include "../../../gfx/drivers_shader/shader_glsl.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_media_browser.h"
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <glsym/glsym.h>

/* The main preset's instance, as gl2_shader_init makes it */
void *stub_glsl_main_data;

/* An own instance's: one earlier frame read, stub_glsl_own_read called
 * at each read */
void *stub_glsl_own_data;
void (*stub_glsl_own_read)(void);

/* What a picture's OriginalAspect was last given */
float stub_media_aspect;

void RARCH_LOG(const char *fmt, ...)  { va_list ap; va_start(ap, fmt); printf("      [log] "); vprintf(fmt, ap); va_end(ap); }
void RARCH_WARN(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("      [warn] "); vprintf(fmt, ap); va_end(ap); }
void RARCH_ERR(const char *fmt, ...)  { va_list ap; va_start(ap, fmt); printf("      [err] "); vprintf(fmt, ap); va_end(ap); }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }

static settings_t stub_settings;
settings_t *config_get_ptr(void) { return &stub_settings; }
retro_time_t cpu_features_get_time_usec(void) { return 0; }
retro_perf_tick_t cpu_features_get_perf_counter(void) { return 0; }
retro_time_t cpu_features_perf_to_usec(retro_perf_tick_t ticks)
{ (void)ticks; return 0; }
uint64_t cpu_features_get(void) { return 0; }
uint32_t runloop_get_flags(void) { return 0; }
static recording_state_t stub_recording;
recording_state_t *recording_state_get_ptr(void) { return &stub_recording; }
const char *path_get_extension(const char *path) { (void)path; return ""; }
static video_driver_state_t stub_video;
video_driver_state_t *video_state_get_ptr(void) { return &stub_video; }

void font_driver_render_msg(void *data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font_data)
{ (void)data; (void)msg; (void)msg_len; (void)params; (void)font_data; }
void font_driver_resolve_params(const struct font_params *params,
      font_params_resolved_t *out) { (void)params; (void)out; }
int font_renderer_create_default(const font_renderer_driver_t **drv,
      void **handle, const char *font_path, unsigned font_size,
      enum font_atlas_format fmt)
{ (void)drv; (void)handle; (void)font_path; (void)font_size; (void)fmt; return 0; }
int font_renderer_create_with_preload(const font_renderer_driver_t **drv,
      void **handle, const char *font_path, unsigned font_size,
      enum font_atlas_format fmt, bool preload_ascii)
{ (void)drv; (void)handle; (void)font_path; (void)font_size; (void)fmt;
  (void)preload_ascii; return 0; }
int font_renderer_get_message_width(const font_renderer_driver_t *renderer,
      void *renderer_data, const char *msg, size_t msg_len, float scale)
{ (void)renderer; (void)renderer_data; (void)msg; (void)msg_len; (void)scale; return 0; }

void image_texture_free(struct texture_image *img) { (void)img; }
bool image_texture_load(struct texture_image *img, const char *path)
{ (void)img; (void)path; return false; }
void image_yuv_coefficients(unsigned flags, float c[6]) { (void)flags; memset(c, 0, 6 * sizeof(float)); }

unsigned stub_menu_frames;
unsigned stub_menu_bound;
unsigned stub_bound_window;
const char *menu_driver_ident(void) { return ""; }
bool menu_driver_frame_before_texture(bool menu_is_alive, video_frame_info_t *video_info)
{
   (void)menu_is_alive; (void)video_info;
   stub_menu_frames++;
   stub_menu_bound = stub_bound_window;
   return false;
}
void menu_driver_frame_after_texture(video_frame_info_t *info) { (void)info; }

void rglgen_resolve_symbols(rglgen_proc_address_t proc) { (void)proc; }

void video_context_driver_free(void) { }
/* A context that runs GLSL, for gl2_shader_init */
bool video_context_driver_get_flags(gfx_ctx_flags_t *flags)
{ BIT32_SET(flags->flags, GFX_CTX_FLAGS_SHADERS_GLSL); return true; }
const gfx_ctx_driver_t *video_context_driver_init_first(void *data,
      const char *ident, enum gfx_ctx_api api, unsigned major, unsigned minor,
      bool hw_render_ctx, void **ctx_data)
{ (void)data; (void)ident; (void)api; (void)major; (void)minor; (void)hw_render_ctx; (void)ctx_data; return NULL; }
bool video_context_driver_set(const gfx_ctx_driver_t *data) { (void)data; return false; }
bool video_context_driver_set_flags(gfx_ctx_flags_t *flags) { (void)flags; return false; }
bool video_coord_array_append(video_coord_array_t *ca,
      const video_coords_t *coords, unsigned count)
{ (void)ca; (void)coords; (void)count; return false; }
unsigned stub_attached;
unsigned stub_closed;
unsigned stub_close_restore;
unsigned stub_close_edit[RETRO_VIDEO_VIEWS_MAX];
unsigned stub_generation;
static void stub_post_close(unsigned restore, const unsigned *edit,
      unsigned screens)
{
   unsigned i;
   if (restore != stub_close_restore)
      return;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if ((screens & (1u << i)) && edit[i] == stub_close_edit[i])
         stub_closed |= 1u << i;
}
void video_driver_attach_windows(unsigned screens, unsigned restore)
{ (void)restore; stub_attached |= screens; }
void video_driver_cached_frame(void) { }
void video_driver_cached_frame_retire(void) { }
void video_driver_close_windows(const video_windows_frame_t *frame,
      unsigned screens)
{
   unsigned i;
   unsigned edit[RETRO_VIDEO_VIEWS_MAX];
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      edit[i] = frame->settings[i].edit;
   stub_post_close(frame->restore, edit, screens);
}
void video_driver_close_held_windows(const video_windows_held_t *held,
      unsigned screens)
{
   stub_post_close(held->restore, held->closed_screen_edit, screens);
}
void video_driver_hw_context_shared_note(bool shared) { (void)shared; }
uint32_t video_driver_get_disp_flags(void) { return 0; }
struct retro_hw_render_callback *video_driver_get_hw_context(void)
{ static struct retro_hw_render_callback cb; return &cb; }
unsigned video_driver_get_output_dims(void) { return 0; }
void video_driver_modify_disp_flags(uint32_t set_bits, uint32_t clear_bits) { (void)set_bits; (void)clear_bits; }
void video_driver_publish_window_bounds(unsigned window, unsigned screens,
      unsigned edit, unsigned pos, unsigned dims, bool moved)
{ (void)window; (void)screens; (void)edit; (void)pos; (void)dims; (void)moved; }
void video_driver_publish_window_focus(unsigned window,
      unsigned generation, bool focused)
{ (void)window; (void)generation; (void)focused; }
void video_driver_publish_window_layout(unsigned window,
      unsigned generation, unsigned display,
      const video_views_layout_t *layout,
      const video_views_map_t *core_map, unsigned core_dims,
      unsigned window_dims)
{ (void)window; (void)generation; (void)display; (void)layout; (void)core_map; (void)core_dims; (void)window_dims; }
video_views_layout_t *video_driver_lend_window_layout(unsigned window)
{
   static video_views_layout_t slot[RETRO_VIDEO_VIEWS_MAX];
   return (window && window < RETRO_VIDEO_VIEWS_MAX) ? &slot[window] : NULL;
}
void video_driver_set_output_dims(unsigned dims) { (void)dims; }
bool video_driver_test_all_flags(enum display_flags testflag) { (void)testflag; return false; }
bool video_driver_thread_wrapper_active(void) { return false; }
void video_driver_update_viewport(struct video_viewport *vp, bool force_full,
      bool keep_aspect, bool y_down)
{ (void)vp; (void)force_full; (void)keep_aspect; (void)y_down; }
void video_driver_views_publish_caps(unsigned caps) { (void)caps; }
void video_driver_views_without_blends(video_frame_info_t *info, unsigned dims)
{ (void)info; (void)dims; }
unsigned video_driver_window_generation(void) { return ++stub_generation; }
int video_driver_get_screen_names(video_views_names_t *out)
{ memset(out, 0, sizeof(*out)); return 0; }
void video_driver_window_layout_screens(const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned screens,
      unsigned dims, video_views_layout_t *out)
{ (void)frame; (void)settings; (void)screens; (void)dims; (void)out; }
video_views_layout_t *video_driver_window_layout_lent(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned window,
      unsigned screens, unsigned dims)
{
   video_views_layout_t *out = video_driver_lend_window_layout(window);
   if (out)
      video_driver_window_layout_screens(frame, settings, screens, dims,
            out);
   return out;
}
void (*stub_window_layout_caps_hook)(unsigned caps,
      video_views_layout_t *out);

video_views_layout_t *video_driver_window_layout_lent_caps(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned window,
      unsigned screens, unsigned dims, unsigned caps)
{
   video_views_layout_t *out = video_driver_window_layout_lent(frame, settings,
         window, screens, dims);
   if (out && stub_window_layout_caps_hook)
      stub_window_layout_caps_hook(caps, out);
   return out;
}
video_views_layout_t *video_driver_window_layout_blank(unsigned window,
      unsigned dims)
{
   video_views_layout_t *out = video_driver_lend_window_layout(window);
   if (out)
   {
      memset(out, 0, sizeof(*out));
      out->canvas_dims = dims;
   }
   return out;
}
const char *video_shader_get_current_shader_preset(void) { return NULL; }
enum rarch_shader_type video_shader_get_type_from_ext(const char *ext, bool *is_preset)
{ (void)ext; (void)is_preset; return RARCH_SHADER_NONE; }
const char *video_shader_type_to_str(enum rarch_shader_type type) { (void)type; return ""; }
void video_thread_call_on_waiter(void (*fn)(void *data), void *data) { fn(data); }
bool video_thread_hw_allowed(void) { return false; }
uint64_t video_thread_swap_count(void) { return 0; }
uintptr_t video_thread_texture_handle(void *data, custom_command_method_t func)
{ (void)data; (void)func; return 0; }

static void stub_glsl_use(void *data, void *shader_data, unsigned index,
      bool set_active)
{ (void)data; (void)shader_data; (void)index; (void)set_active; }
static void *stub_glsl_init(void *data, const char *path)
{ (void)data; (void)path; return stub_glsl_main_data; }
static unsigned stub_glsl_prev_textures(void *data)
{
   if (!data || data != stub_glsl_own_data)
      return 0;
   if (stub_glsl_own_read)
      stub_glsl_own_read();
   return 1;
}
/* An instance is its preset */
static struct video_shader *stub_glsl_current_shader(void *data)
{ return (struct video_shader*)data; }
const shader_backend_t gl_glsl_backend = {
   .init               = stub_glsl_init,
   .use                = stub_glsl_use,
   .get_prev_textures  = stub_glsl_prev_textures,
   .get_current_shader = stub_glsl_current_shader };
bool gl_glsl_draw_mesh(void *shader_data, unsigned vbo, unsigned ibo,
      unsigned count, bool strip, const float *mvp, const float *tint)
{ (void)shader_data; (void)vbo; (void)ibo; (void)count; (void)strip; (void)mvp; (void)tint; return false; }
bool gl_glsl_draw_music_mesh(void *data, unsigned vbo, unsigned count,
      const float *mvp, const float *tint, const float *music)
{ (void)data; (void)vbo; (void)count; (void)mvp; (void)tint; (void)music; return false; }
void gl_glsl_set_context_type(bool core_profile, unsigned major, unsigned minor)
{ (void)core_profile; (void)major; (void)minor; }
/* The first pass reading in place: whether it may, and what each view
 * asked of it */
bool     stub_in_place_ok;
unsigned stub_in_place_begins;
unsigned stub_in_place_ends;
bool     stub_in_place_flipped;
unsigned stub_in_place_pos[8];
unsigned stub_in_place_dims[8];
unsigned stub_in_place_frame_h;
unsigned stub_in_place_tex_dims;
bool gl_glsl_in_place(void *shader_data, unsigned filter, unsigned wrap)
{ (void)shader_data; (void)filter; (void)wrap; return stub_in_place_ok; }
void gl_glsl_in_place_begin(void *shader_data, bool flipped,
      unsigned view_pos, unsigned view_dims, unsigned frame_h,
      unsigned tex_dims)
{
   (void)shader_data;
   if (stub_in_place_begins < 8)
   {
      stub_in_place_pos[stub_in_place_begins]  = view_pos;
      stub_in_place_dims[stub_in_place_begins] = view_dims;
   }
   stub_in_place_begins++;
   stub_in_place_flipped  = flipped;
   stub_in_place_frame_h  = frame_h;
   stub_in_place_tex_dims = tex_dims;
}
void gl_glsl_in_place_end(void *shader_data)
{ (void)shader_data; stub_in_place_ends++; }
void *gl_glsl_load_begin(const char *path, const struct video_shader *lent,
      struct video_shader *parsed)
{ (void)path; (void)lent; (void)parsed; return NULL; }
unsigned gl_glsl_load_steps(const void *data)
{ (void)data; return 0; }
bool gl_glsl_load_step(void *data, unsigned step, void *files)
{ (void)files; (void)data; (void)step; return false; }
unsigned gl_glsl_first_draws(const void *data)
{ (void)data; return 0; }
void gl_glsl_first_draw(void *data, unsigned draw,
      const gl_glsl_targets_t *targets)
{ (void)data; (void)draw; (void)targets; }
void gl_glsl_set_media_aspect(void *data, float aspect)
{ (void)data; stub_media_aspect = aspect; }
void gl_glsl_set_rotation_override(void *data, int rot)
{ (void)data; (void)rot; }
void gl_glsl_set_viewer_hdr(bool enabled) { (void)enabled; }

struct gl_planar_sample;
bool gl_glsl_set_media_planar(void *data, const struct gl_planar_sample *sample, bool ask)
{ (void)data; (void)sample; return false; }
bool gl_glsl_media_planar_pays(void *data, unsigned source_dims, unsigned dims)
{ (void)data; (void)source_dims; (void)dims; return false; }

/* presets loaded beside the frames: no tasks here */
bool task_queue_is_threaded(void) { return false; }
uintptr_t sthread_get_current_thread_id(void) { return 1; }

/* No shader preview is asked for here */
bool menu_quick_shader_preview_changed(char **last, const char *extension)
{ (void)last; (void)extension; return false; }
void menu_quick_shader_preview_set_active(bool active) { (void)active; }
bool menu_quick_shader_preview_take(char **path)
{ (void)path; return false; }
int menu_quick_shader_split(unsigned dims, bool available)
{ (void)dims; (void)available; return 0; }
bool video_shader_preview_start(const char *path)
{ (void)path; return false; }
