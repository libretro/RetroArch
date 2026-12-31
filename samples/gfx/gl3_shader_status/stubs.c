/* What gfx/drivers_shader/shader_gl3.c links against beyond the code
 * under test: none of it but rslc's printer is reached by
 * gl3_cross_compile_program, so each is an empty stand-in. Declared
 * here without the headers, as only their names have to resolve. */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* rslc: a source for each stage it prints, and for each of the
 * driver's own stages a one-word module beside it */
static char *stub_text(void)
{
   static const char text[] = "void main() {}\n";
   char *s = (char*)malloc(sizeof(text));
   if (s)
      memcpy(s, text, sizeof(text));
   return s;
}
char *slang_print_stage(const char *source, bool fragment, const void *t)
{ (void)source; (void)fragment; (void)t; return stub_text(); }
struct slang_blob *slang_blob_adopt_words(uint32_t *words, size_t nwords);
bool slang_compile_builtin(const char *source, bool fragment,
      const void *t, struct slang_blob **blob, char **text)
{
   uint32_t *word = (uint32_t*)calloc(1, sizeof(*word));
   (void)source; (void)fragment; (void)t;
   *blob = word ? slang_blob_adopt_words(word, 1) : NULL;
   *text = stub_text();
   return *blob && *text;
}
bool slang_compile_remapped(void) { return false; }
unsigned test_colour_compiles;
bool test_colour_refused;
bool slang_compile_colour(const char *path,
      const uint32_t *vs, size_t vs_words,
      const uint32_t *fs, size_t fs_words, bool source,
      const void *target, void *include_cache, int *verdict,
      struct slang_blob **vb, struct slang_blob **fb, char **vt, char **ft)
{
   (void)path; (void)vs; (void)vs_words; (void)fs; (void)fs_words;
   (void)source; (void)target; (void)include_cache;
   test_colour_compiles++;
   *verdict = test_colour_refused ? 2 : 0;
   *vb = *fb = NULL;
   *vt = *ft = NULL;
   return true;
}
void rslc_result_free(void *r) { (void)r; }

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }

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
int  video_shader_load_preset_beside(const char *p, void *s, const void *b,
      void **f)
{ (void)p; (void)s; (void)b; (void)f; return 0; }
void video_shader_copy(void *d, const void *s) { (void)d; (void)s; }
/* A test that follows what is drawn into framebuffers hooks this. */
void (*test_framebuffer_copied)(unsigned fb_id);
void gl3_framebuffer_copy(unsigned fb_id, unsigned program, unsigned vbo,
      unsigned w, unsigned h, unsigned image)
{
   (void)program; (void)vbo; (void)w; (void)h; (void)image;
   if (test_framebuffer_copied)
      test_framebuffer_copied(fb_id);
}
/* A copy out of part of a texture: the last one's arguments */
struct test_partial_copy
{
   unsigned fb_id, vbo, w, h, image, calls;
   float ox, oy, rx, ry;
};
struct test_partial_copy test_partial_copy;
void gl3_framebuffer_copy_partial(unsigned fb_id, unsigned program,
      unsigned vbo, float *vbo_rect, unsigned w, unsigned h, unsigned image,
      float ox, float oy, float rx, float ry)
{
   (void)program;
   (void)vbo_rect;
   test_partial_copy.fb_id = fb_id;
   test_partial_copy.vbo   = vbo;
   test_partial_copy.w     = w;
   test_partial_copy.h     = h;
   test_partial_copy.image = image;
   test_partial_copy.ox    = ox;
   test_partial_copy.oy    = oy;
   test_partial_copy.rx    = rx;
   test_partial_copy.ry    = ry;
   test_partial_copy.calls++;
}
uint32_t gl3_get_cross_compiler_target_version(void) { return 430; }
int  gl3_spirv_binary_supported(void) { return 0; }
void spirv_opengl_lower(void) { }
int  image_texture_load(void *t, const char *p) { (void)t; (void)p; return 0; }
void image_texture_free(void *t) { (void)t; }

int  glslang_compile_shader(void) { return 0; }
int  glslang_compile_shader_cached(void) { return 0; }
int  glslang_compile_shader_text(void) { return 0; }
const char *glslang_format_to_string(int f) { (void)f; return ""; }
void *glslang_include_cache_new(void) { return NULL; }
void *glslang_include_cache_ref(void *c) { return c; }
void glslang_include_cache_free(void *c) { (void)c; }
void video_shader_files_free(void *f) { (void)f; }
void glslang_last_pass_init(const void *s, void *c, void *state)
{ (void)s; (void)c; (void)state; }
int slang_last_pass_feedback(void *s, const void *o)
{ (void)s; (void)o; return 0; }
unsigned glslang_num_miplevels(unsigned w, unsigned h) { (void)w; (void)h; return 1; }
void glslang_output_free(void *o) { (void)o; }
int  slang_reflect_pass(void) { return 0; }
void slang_reflection_free(void *r) { (void)r; }
void slang_reflection_init(void *r) { (void)r; }
void slang_semantic_name_map_free(void *m) { (void)m; }
int  slang_semantic_name_map_set_unique(void) { return 0; }
void slang_texture_semantic_name_map_free(void *m) { (void)m; }
int  slang_texture_semantic_name_map_set_unique(void) { return 0; }

#ifdef STUB_GL11
void glBindTexture(void) { }
void glClear(void) { }
void glClearColor(void) { }
void glColorMask(void) { }
void glCopyTexSubImage2D(void) { }
void glDeleteTextures(void) { }
void glDisable(void) { }
void glDrawArrays(void) { }
void glEnable(void) { }
void glGenTextures(void) { }
unsigned glGetError(void) { return 0; }
void glGetIntegerv(unsigned pname, int *v) { (void)pname; *v = 0; }
void glPixelStorei(void) { }
void glScissor(void) { }
void glTexParameteri(void) { }
void glTexSubImage2D(void) { }
void glViewport(void) { }
#endif
