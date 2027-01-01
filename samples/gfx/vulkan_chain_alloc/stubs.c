/* What gfx/drivers_shader/shader_vulkan.c links against beyond the
 * chain creation under test: none of it is reached there, so each is an empty stand-in, declared without
 * the headers as only the names have to resolve. */

#include <stddef.h>
#include <stdint.h>

void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }

const char *msg_hash_to_str(unsigned id) { (void)id; return ""; }
/* The shader readers of sensors, the borrows of their snapshot, the
 * frame last borrowed for and how many borrows were for another than
 * the one before */
int      test_sensor_readers;
unsigned test_sensor_borrows;
uint64_t test_sensor_frame;
unsigned test_sensor_frame_changes;
static const float test_sensor_noughts[9];
void input_driver_shader_sensors_ref(void)   { test_sensor_readers++; }
void input_driver_shader_sensors_unref(void) { test_sensor_readers--; }
const float *input_driver_sensor_snapshot_borrow(uint64_t frame)
{
   if (test_sensor_borrows++ && frame != test_sensor_frame)
      test_sensor_frame_changes++;
   test_sensor_frame = frame;
   return test_sensor_noughts;
}
int  video_shader_load_preset_into_shader(const char *p, void *s)
{ (void)p; (void)s; return 0; }
void video_shader_copy(void *d, const void *s) { (void)d; (void)s; }
int  video_shader_load_preset_beside(const char *p, void *s, const void *b,
      void **f)
{ (void)p; (void)s; (void)b; (void)f; return 0; }
uint32_t video_driver_get_disp_flags(void) { return 0; }

int  glslang_compile_shader(void) { return 0; }
int  glslang_compile_shader_cached(void) { return 0; }
const char *glslang_format_to_string(int f) { (void)f; return ""; }
void *glslang_include_cache_new(void) { return NULL; }
void *glslang_include_cache_ref(void *c) { return c; }
void glslang_include_cache_free(void *c) { (void)c; }
void video_shader_files_free(void *f) { (void)f; }
int slang_last_pass_feedback(void *s, const void *o)
{ (void)s; (void)o; return 0; }
int  slang_compile_remapped(void) { return 0; }
int  slang_compile_colour(void) { return 0; }
void rslc_result_free(void *r) { (void)r; }
unsigned glslang_num_miplevels(unsigned w, unsigned h) { (void)w; (void)h; return 1; }
void glslang_output_free(void *o) { (void)o; }
void glslang_output_init(void *o) { (void)o; }
int  slang_reflect_pass(void) { return 0; }
void slang_reflection_free(void *r) { (void)r; }
void slang_reflection_init(void *r) { (void)r; }
void slang_semantic_name_map_free(void *m) { (void)m; }
int  slang_semantic_name_map_set_unique(void) { return 0; }
void slang_texture_semantic_name_map_free(void *m) { (void)m; }
int  slang_texture_semantic_name_map_set_unique(void) { return 0; }

void vulkan_debug_mark_image(void) { }
void vulkan_debug_mark_memory(void) { }
int  vulkan_is_hdr10_format(int f) { (void)f; return 0; }

int slang_compile_planar(void) { return 0; }
unsigned test_frame_reads[2], test_frame_counts; /* of the first pass, and the rest */
unsigned slang_stage_frame_reads(const unsigned *words, size_t n, _Bool source)
{ (void)words; (void)n; test_frame_counts++; return test_frame_reads[source ? 0 : 1]; }

/* features/features_cpu.h: threads enough for builds to overlap */
unsigned cpu_features_get_core_amount(void) { return 4; }
