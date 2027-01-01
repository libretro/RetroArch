/* gfx/drivers_shader/shader_gl3.c's filter chain creation with each
 * allocation it makes failed in turn: gl3_chain_new() gives a chain
 * with every pass it was asked for, or none, and what a failed one
 * made is freed (ASan, LSan).
 *
 * The file is compiled into this one (gl3_chain_new() is static) with
 * calloc() routed through the test; GL buffer calls go to no-op mocks
 * through the real glsym table, and the rest of what shader_gl3.c
 * links against comes from stubs.c. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/drivers_shader/shader_gl3.h"
#include "../../../gfx/drivers_shader/slang_process.h"
#include "../../../gfx/drivers_shader/slang_blob.h"

static unsigned alloc_calls; /* calloc() calls so far */
static unsigned fail_at;     /* the one to fail, 1-based; 0 none */

static void *test_calloc(size_t n, size_t size)
{
   if (++alloc_calls == fail_at)
      return NULL;
   return calloc(n, size);
}

static void *test_malloc(size_t size)
{
   if (++alloc_calls == fail_at)
      return NULL;
   return malloc(size);
}

static void *test_realloc(void *p, size_t size)
{
   if (++alloc_calls == fail_at)
      return NULL;
   return realloc(p, size);
}

/* Reflect the stock shader's Source sampler, with no uniform buffers.
 * With replay_reflect each pass also reads PassFeedback0 and
 * OriginalHistory1, on units 1 and 2. */
static slang_texture_semantic_meta texture_meta[SLANG_NUM_TEXTURE_SEMANTICS];
static slang_texture_semantic_meta history_meta[2];
static bool replay_reflect;
static bool test_reflection_init(slang_reflection *r)
{
   unsigned i;
   memset(r, 0, sizeof(*r));
   memset(texture_meta, 0, sizeof(texture_meta));
   memset(history_meta, 0, sizeof(history_meta));
   /* No per-member locations, as slang_reflection_init() leaves them */
   for (i = 0; i < SLANG_NUM_BASE_SEMANTICS; i++)
      memset(&r->semantics[i].location, -1, sizeof(r->semantics[i].location));
   for (i = 0; i < SLANG_NUM_TEXTURE_SEMANTICS; i++)
   {
      r->semantic_textures[i].data = &texture_meta[i];
      r->semantic_textures[i].size = 1;
      memset(&texture_meta[i].location, -1, sizeof(texture_meta[i].location));
   }
   if (replay_reflect)
   {
      r->semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].data =
         history_meta;
      r->semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].size = 2;
      memset(&history_meta[0].location, -1, sizeof(history_meta[0].location));
      memset(&history_meta[1].location, -1, sizeof(history_meta[1].location));
   }
   return true;
}
static void test_reflection_free(slang_reflection *r)
{ memset(r, 0, sizeof(*r)); }
/* With sensor_reflect each pass reads Gyroscope; with ubo_reflect its
 * MVP from a uniform block */
static bool sensor_reflect;
static bool ubo_reflect;
static bool test_reflect(const struct slang_blob *v,
      const struct slang_blob *f, slang_reflection *r)
{
   r->semantic_textures[SLANG_TEXTURE_SEMANTIC_SOURCE].data[0].texture = true;
   r->semantics[SLANG_SEMANTIC_GYROSCOPE].uniform = sensor_reflect;
   if (ubo_reflect)
   {
      r->ubo_size                               = 64;
      r->ubo_stage_mask                         = SLANG_STAGE_VERTEX_MASK;
      r->semantics[SLANG_SEMANTIC_MVP].uniform    = true;
      r->semantics[SLANG_SEMANTIC_MVP].ubo_offset = 0;
   }
   if (replay_reflect)
   {
      r->semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK].data[0].texture = true;
      r->semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK].data[0].binding = 1;
      r->semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].data[1].texture = true;
      r->semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].data[1].binding = 2;
   }
   return v && v->nwords && f && f->nwords;
}
static unsigned test_miplevels(unsigned w, unsigned h)
{
   unsigned levels = 1;
   unsigned side   = w > h ? w : h;
   while (side > 1)
   {
      side >>= 1;
      levels++;
   }
   return levels;
}

static unsigned next_texture = 1;
static int live_textures, live_framebuffers, live_buffers, live_shaders, live_programs;
static unsigned mipmaps, trilinear, storage_levels, draws;
static GLuint bound_texture, mip_texture;
/* What each draw saw: the textures on units 0-2, each texture's draws
 * into it so far (its generation), and what draws write. */
#define TEX_NAMES 4096
static unsigned active_unit;
static GLuint unit_texture[3];
static unsigned tex_gen[TEX_NAMES];
static GLuint fb_texture[TEX_NAMES];
static GLuint bound_fb;
static GLuint seen_texture[3];
static unsigned seen_gen[3];
static uint64_t seen_count;
static const uint64_t *watched_count;
static void APIENTRY mock_gen_textures(GLsizei n, GLuint *names)
{
   GLsizei i;
   for (i = 0; i < n; i++) names[i] = next_texture++;
   live_textures += n;
}
static void APIENTRY mock_delete_textures(GLsizei n, const GLuint *names)
{ (void)names; live_textures -= n; }
static void APIENTRY mock_bind_texture(GLenum target, GLuint name)
{
   (void)target;
   bound_texture = name;
   if (active_unit < 3)
      unit_texture[active_unit] = name;
}
static void APIENTRY mock_tex_parameter(GLenum target, GLenum pname, GLint value)
{
   (void)target;
   if (pname == GL_TEXTURE_MIN_FILTER && value == GL_LINEAR_MIPMAP_LINEAR
         && bound_texture == mip_texture && mip_texture)
      trilinear++;
}
static void APIENTRY mock_draw(GLenum mode, GLint first, GLsizei count)
{
   unsigned u;
   GLuint target = bound_fb < TEX_NAMES ? fb_texture[bound_fb] : 0;
   (void)mode;
   (void)first;
   (void)count;
   draws++;
   for (u = 0; u < 3; u++)
   {
      seen_texture[u] = unit_texture[u];
      seen_gen[u]     = unit_texture[u] < TEX_NAMES
         ? tex_gen[unit_texture[u]] : 0;
   }
   if (watched_count)
      seen_count = *watched_count;
   if (target && target < TEX_NAMES)
      tex_gen[target]++;
}

#define slang_reflection_init test_reflection_init
#define slang_reflection_free test_reflection_free
#define slang_reflect_pass test_reflect
#define glslang_num_miplevels test_miplevels
static void APIENTRY mock_get_integerv(GLenum pname, GLint *v);
#define glGetIntegerv mock_get_integerv
#define glGenTextures mock_gen_textures
#define glDeleteTextures mock_delete_textures
#define glBindTexture mock_bind_texture
#define glTexParameteri mock_tex_parameter
#define glDrawArrays mock_draw
bool test_image_load(struct texture_image *img, const char *path);
void test_image_free(struct texture_image *img);
#define image_texture_load test_image_load
#define image_texture_free test_image_free
#define calloc(n, size) test_calloc(n, size)
#define malloc(size) test_malloc(size)
#define realloc(p, size) test_realloc(p, size)
#include "../../../gfx/drivers_shader/shader_gl3.c"
#undef glGetIntegerv
#undef image_texture_load
#undef image_texture_free
#undef calloc
#undef malloc
#undef realloc

static unsigned failures;

#define CHECK(cond, ...) do { if (!(cond)) { \
   printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

static GLuint next_buffer = 1;
static void APIENTRY mock_gen_buffers(GLsizei n, GLuint *b)
{ GLsizei i; for (i = 0; i < n; i++) b[i] = next_buffer++; live_buffers += n; }
static void APIENTRY mock_buffer_data(GLenum t, GLsizeiptr s,
      const void *d, GLenum u) { (void)t; (void)s; (void)d; (void)u; }
static void APIENTRY mock_gen_framebuffers(GLsizei n, GLuint *names)
{ GLsizei i; for (i = 0; i < n; i++) names[i] = next_buffer++; live_framebuffers += n; }
static void APIENTRY mock_delete_framebuffers(GLsizei n, const GLuint *names)
{ (void)names; live_framebuffers -= n; }
static void APIENTRY mock_bind_framebuffer(GLenum target, GLuint name)
{ (void)target; bound_fb = name; }
static GLenum APIENTRY mock_framebuffer_status(GLenum target)
{ (void)target; return GL_FRAMEBUFFER_COMPLETE; }
static void APIENTRY mock_framebuffer_texture(GLenum target, GLenum attach,
      GLenum textarget, GLuint texture, GLint level)
{
   (void)target;
   (void)attach;
   (void)textarget;
   (void)level;
   if (bound_fb < TEX_NAMES)
      fb_texture[bound_fb] = texture;
}
static void APIENTRY mock_storage(GLenum target, GLsizei levels, GLenum format,
      GLsizei width, GLsizei height)
{ (void)target; (void)format; (void)width; (void)height; storage_levels = levels; }
static void APIENTRY mock_mipmap(GLenum target)
{ (void)target; mipmaps++; mip_texture = bound_texture; }
static void APIENTRY mock_active_texture(GLenum target)
{ active_unit = target - GL_TEXTURE0; }
static void APIENTRY mock_attrib(GLuint index) { (void)index; }
static void APIENTRY mock_attrib_pointer(GLuint index, GLint size, GLenum type,
      GLboolean normalized, GLsizei stride, const void *p)
{ (void)index; (void)size; (void)type; (void)normalized; (void)stride; (void)p; }

/* Programs build: every compile and link succeeds */
static GLuint next_name = 1;
static GLuint APIENTRY mock_create(GLenum stage)
{ (void)stage; live_shaders++; return next_name++; }
static GLuint APIENTRY mock_create_program(void) { live_programs++; return next_name++; }
static void APIENTRY mock_delete_shader(GLuint o) { (void)o; live_shaders--; }
static void APIENTRY mock_delete_program(GLuint o) { (void)o; live_programs--; }
static void APIENTRY mock_shader_source(GLuint s, GLsizei c,
      const GLchar *const *str, const GLint *len)
{ (void)s; (void)c; (void)str; (void)len; }
static void APIENTRY mock_compile(GLuint s) { (void)s; }
static void APIENTRY mock_get_iv(GLuint o, GLenum pname, GLint *v)
{ (void)o; *v = (pname == GL_COMPILE_STATUS || pname == GL_LINK_STATUS) ? 1 : 0; }
static void APIENTRY mock_get_log(GLuint o, GLsizei n, GLsizei *len, GLchar *log)
{ (void)o; (void)n; if (len) *len = 0; if (log && n) log[0] = 0; }
static void APIENTRY mock_attach(GLuint p, GLuint s) { (void)p; (void)s; }
static void APIENTRY mock_bind_attrib(GLuint p, GLuint i, const GLchar *n)
{ (void)p; (void)i; (void)n; }
static void APIENTRY mock_use(GLuint p) { (void)p; }
static GLint APIENTRY mock_uniform_location(GLuint p, const GLchar *n)
{ (void)p; (void)n; return -1; }
static GLuint APIENTRY mock_uniform_block_index(GLuint p, const GLchar *n)
{
   (void)p;
   return ubo_reflect && !strcmp(n, "RARCH_UBO_VERTEX") ? 0 : GL_INVALID_INDEX;
}

/* The uniform ring: buffer storage where GL is 4.4, its slots, fences
 * and what each draw bound */
#define STORES 8
static GLint gl_major = 3, gl_minor = 3;
static GLuint bound_ubo;
static struct { GLuint name; uint8_t *mem; size_t size; } stores[STORES];
static unsigned storage_calls, subdata_calls, range_binds, base_binds;
static unsigned waits_nonzero;
static int live_fences;
static uintptr_t fence_seq;
static bool fences_signalled = true, fence_fail;
static GLintptr last_range_at;
static GLuint last_range_buffer;
static void APIENTRY mock_bind_ubo(GLenum t, GLuint b)
{ if (t == GL_UNIFORM_BUFFER) bound_ubo = b; }
static void APIENTRY mock_get_integerv(GLenum pname, GLint *v)
{
   *v = pname == GL_MAJOR_VERSION ? gl_major
      : pname == GL_MINOR_VERSION ? gl_minor
      : pname == GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT ? 256 : 0;
}
static void APIENTRY mock_buffer_storage(GLenum t, GLsizeiptr size,
      const void *data, GLbitfield flags)
{
   unsigned i;
   (void)t;
   storage_calls++;
   CHECK((flags & GL_MAP_PERSISTENT_BIT) && (flags & GL_MAP_COHERENT_BIT),
         "storage made without persistent coherent mapping");
   for (i = 0; i < STORES; i++)
      if (!stores[i].name)
      {
         stores[i].name = bound_ubo;
         stores[i].size = (size_t)size;
         stores[i].mem  = (uint8_t*)calloc(1, (size_t)size);
         if (stores[i].mem && data)
            memcpy(stores[i].mem, data, (size_t)size);
         return;
      }
}
static void *APIENTRY mock_map_range(GLenum t, GLintptr off, GLsizeiptr len,
      GLbitfield access)
{
   unsigned i;
   (void)t; (void)len; (void)access;
   for (i = 0; i < STORES; i++)
      if (stores[i].name && stores[i].name == bound_ubo)
         return stores[i].mem + off;
   return NULL;
}
static uint8_t *store_at(GLuint name, GLintptr at)
{
   unsigned i;
   for (i = 0; i < STORES; i++)
      if (stores[i].name == name)
         return stores[i].mem + at;
   return NULL;
}
static void APIENTRY mock_delete_ubo_buffers(GLsizei n, const GLuint *b)
{
   GLsizei k;
   unsigned i;
   for (k = 0; k < n; k++)
      for (i = 0; i < STORES; i++)
         if (b[k] && stores[i].name == b[k])
         {
            free(stores[i].mem);
            memset(&stores[i], 0, sizeof(stores[i]));
         }
   live_buffers -= n;
}
static GLsync APIENTRY mock_fence(GLenum c, GLbitfield f)
{
   (void)c; (void)f;
   if (fence_fail)
      return NULL;
   live_fences++;
   return (GLsync)++fence_seq;
}
static GLenum APIENTRY mock_client_wait(GLsync s, GLbitfield f, GLuint64 t)
{
   (void)s;
   if (f || t)
      waits_nonzero++;
   return fences_signalled ? GL_ALREADY_SIGNALED : GL_TIMEOUT_EXPIRED;
}
static void APIENTRY mock_delete_sync(GLsync s) { if (s) live_fences--; }
static void APIENTRY mock_bind_range(GLenum t, GLuint i, GLuint b,
      GLintptr off, GLsizeiptr len)
{
   (void)t; (void)i; (void)len;
   range_binds++;
   last_range_at     = off;
   last_range_buffer = b;
}
static void APIENTRY mock_bind_base(GLenum t, GLuint i, GLuint b)
{ (void)t; (void)i; (void)b; base_binds++; }
static void APIENTRY mock_sub_data(GLenum t, GLintptr off, GLsizeiptr len,
      const void *d)
{ (void)t; (void)off; (void)len; (void)d; subdata_calls++; }

#define PASSES 3

static void check_gl_objects(void)
{
   CHECK(!live_textures && !live_framebuffers && !live_buffers
         && !live_shaders && !live_programs,
         "live GL objects: textures %d, framebuffers %d, buffers %d, shaders %d, programs %d",
         live_textures, live_framebuffers, live_buffers, live_shaders, live_programs);
}

static void render_shrink_chain(struct gl3_filter_chain *chain)
{
   struct gl3_filter_chain_texture texture;
   struct gl3_viewport vp;
   float mvp[16];
   memset(&texture, 0, sizeof(texture));
   texture.image  = 0x100000;
   texture.dims   = VIDEO_SCALE_PACK(256, 128);
   texture.format = GL_RGBA8;
   vp.pos         = 0;
   vp.dims        = VIDEO_SCALE_PACK(32, 16);
   gl3_build_default_matrix(mvp);
   mipmaps = trilinear = storage_levels = draws = 0;
   mip_texture = 0;
   gl3_filter_chain_set_input_texture(chain, &texture);
   gl3_filter_chain_build_offscreen_passes(chain, &vp);
   gl3_filter_chain_build_viewport_pass(chain, &vp, mvp);
   CHECK(mipmaps == 1 && storage_levels == 9 && trilinear && draws == 2,
         "shrink draw: %u mipmaps, %u levels, %u trilinear samples, %u draws",
         mipmaps, storage_levels, trilinear, draws);
   CHECK(chain->passes[0]->framebuffer->size_dims == texture.dims,
         "copy pass changed the source size");
}

/* A blob of the stock stage's words, as the compile output hands one
 * over. */
static struct slang_blob *stock_blob(const uint32_t *words, size_t len)
{
   uint32_t *copy = (uint32_t*)malloc(len);
   if (!copy)
      return NULL;
   memcpy(copy, words, len);
   return slang_blob_adopt_words(copy, len / sizeof(uint32_t));
}

/* @passes passes binding @vs/@fs by reference, as a preset's passes do
 * once the blob table hands the same stages to each of them, with the
 * text rslc printed for them. */
static bool chain_replay;
static bool chain_frame_rect;
static bool chain_viewer_colour;
static struct gl3_filter_chain *chain_of(unsigned passes,
      struct slang_blob *vs, struct slang_blob *fs)
{
   struct gl3_filter_chain_pass_info pass_info;
   struct gl3_filter_chain *chain = gl3_chain_new(passes);
   unsigned i;
   if (!chain)
      return NULL;
   chain->replay            = chain_replay;
   chain->common.frame_rect = chain_frame_rect;
   chain->common.viewer_colour = chain_viewer_colour;
   if (chain_viewer_colour)
   {
      chain->common.shader_preset = (struct video_shader*)calloc(1,
            sizeof(struct video_shader));
      if (!chain->common.shader_preset) { gl3_chain_free(chain); return NULL; }
      chain->common.shader_preset->passes = passes;
   }
   pass_info.scale_type_x  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
   pass_info.scale_type_y  = GLSLANG_FILTER_CHAIN_SCALE_VIEWPORT;
   pass_info.scale_x       = 1.0f;
   pass_info.scale_y       = 1.0f;
   pass_info.rt_format     = 0;
   pass_info.source_filter = GLSLANG_FILTER_CHAIN_NEAREST;
   pass_info.mip_filter    = GLSLANG_FILTER_CHAIN_NEAREST;
   pass_info.address       = GLSLANG_FILTER_CHAIN_ADDRESS_CLAMP_TO_EDGE;
   pass_info.max_levels    = 0;
   for (i = 0; i < passes; i++)
   {
      gl3_chain_set_pass_info(chain, i, pass_info);
      gl3_chain_set_blob(chain, i, GL_VERTEX_SHADER, slang_blob_ref(vs));
      gl3_chain_set_blob(chain, i, GL_FRAGMENT_SHADER, slang_blob_ref(fs));
      gl3_pass_set_shader_text(chain->passes[i], GL_VERTEX_SHADER, strdup("void main() {}\n"));
      gl3_pass_set_shader_text(chain->passes[i], GL_FRAGMENT_SHADER, strdup("void main() {}\n"));
   }
   if (!gl3_chain_init(chain))
   {
      gl3_chain_free(chain);
      return NULL;
   }
   return chain;
}

/* Passes that bind the same two blobs share one linked program, within
 * a chain and across the chain being built and the one it replaces;
 * the program goes with the last pass that holds it. */
static void test_viewer_colour(void)
{
   extern unsigned test_colour_compiles;
   extern bool test_colour_refused;
   struct slang_blob *vs = stock_blob(spirv_opaque_vert, spirv_opaque_vert_size);
   struct slang_blob *fs = stock_blob(spirv_opaque_frag, spirv_opaque_frag_size);
   struct gl3_filter_chain *chain;
   unsigned before = test_colour_compiles;
   chain_viewer_colour = true;
   chain = chain_of(1, vs, fs);
   CHECK(chain && test_colour_compiles == before + 1,
         "viewer pass did not request fused sample conversion");
   if (chain)
   {
      CHECK(gl3_pass_build(chain->passes[0])
            && test_colour_compiles == before + 1,
            "rebuilding a pass compiled the colour rewrite again");
      gl3_pass_set_blob(chain->passes[0], GL_VERTEX_SHADER, slang_blob_ref(vs));
      CHECK(gl3_pass_build(chain->passes[0])
            && test_colour_compiles == before + 2,
            "replaced stages kept a stale colour rewrite");
      CHECK(gl3_filter_chain_converts_viewer(chain),
            "a viewer chain does not say it converts HDR pictures");
      gl3_chain_free(chain);
   }
   test_colour_refused = true;
   chain = chain_of(1, vs, fs);
   CHECK(chain && !chain->passes[0]->frame_copy
         && !gl3_filter_chain_converts_viewer(chain),
         "a pass that can't convert HDR pictures cost the others their chain");
   before = test_colour_compiles;
   test_colour_refused = false;
   if (chain)
   {
      CHECK(gl3_pass_build(chain->passes[0]) && test_colour_compiles == before,
            "rebuilding a pass asked for a refused colour rewrite again");
      gl3_pass_set_blob(chain->passes[0], GL_VERTEX_SHADER, slang_blob_ref(vs));
      CHECK(gl3_pass_build(chain->passes[0])
            && gl3_filter_chain_converts_viewer(chain),
            "replaced stages kept a refused colour rewrite");
   }
   gl3_chain_free(chain);
   chain_viewer_colour = false;
   before = test_colour_compiles;
   chain = chain_of(1, vs, fs);
   CHECK(chain && test_colour_compiles == before
         && !gl3_filter_chain_converts_viewer(chain),
         "ordinary core chain requested viewer colour conversion");
   gl3_chain_free(chain);
   slang_blob_unref(vs);
   slang_blob_unref(fs);
}

static void test_shared_programs(void)
{
   struct slang_blob *vs = stock_blob(spirv_opaque_vert, spirv_opaque_vert_size);
   struct slang_blob *fs = stock_blob(spirv_opaque_frag, spirv_opaque_frag_size);
   struct slang_blob *fs2 = stock_blob(spirv_opaque_frag, spirv_opaque_frag_size);
   struct gl3_filter_chain *live, *next;
   unsigned reused0 = gl3_programs.reused;
   /* every chain links a quad program of its own besides its passes' */
   int chains = 0;

   CHECK(vs && fs && fs2, "stock blobs");
   live = chain_of(3, vs, fs);
   chains++;
   CHECK(live && live_programs - chains == 1 && gl3_programs.n == 1,
         "three passes of one blob pair: %d pass programs, %u listed",
         live_programs - chains, (unsigned)gl3_programs.n);
   CHECK(gl3_programs.reused - reused0 == 2, "two of them took the first one's program");
   CHECK(live && live->passes[0]->pipeline == live->passes[2]->pipeline,
         "the passes draw with the same program");

   next = chain_of(2, vs, fs);
   chains++;
   CHECK(next && live_programs - chains == 1, "a chain built beside the live one links nothing");
   gl3_chain_free(live);
   chains--;
   CHECK(live_programs - chains == 1, "freeing the outgoing chain keeps the program the new one holds");
   live = next;

   next = chain_of(1, vs, fs2);
   chains++;
   CHECK(next && live_programs - chains == 2, "another fragment blob is another program");
   gl3_chain_free(live);
   chains--;
   CHECK(live_programs - chains == 1 && gl3_programs.n == 1, "the first program went with its last pass");
   gl3_chain_free(next);
   chains--;
   CHECK(live_programs == 0 && gl3_programs.n == 0 && !gl3_programs.v,
         "no pass, no program, no table");

   CHECK(retro_atomic_load_relaxed_int(&vs->refs) == 1 && retro_atomic_load_relaxed_int(&fs->refs) == 1 && retro_atomic_load_relaxed_int(&fs2->refs) == 1,
         "the programs' blob references went with them");
   slang_blob_unref(vs);
   slang_blob_unref(fs);
   slang_blob_unref(fs2);
   check_gl_objects();
}

/* Passes built away, off the list of programs: within the chain being
 * built and from the one built beside it, a pass with stages already
 * linked takes that program, which the finalize lists once. The text a
 * blob holds is read there, by every pass that holds the blob. */
static void test_programs_beside(void)
{
   struct slang_blob *vs  = stock_blob(spirv_opaque_vert, spirv_opaque_vert_size);
   struct slang_blob *fs  = stock_blob(spirv_opaque_frag, spirv_opaque_frag_size);
   struct slang_blob *fs2 = stock_blob(spirv_opaque_frag, spirv_opaque_frag_size);
   struct gl3_filter_chain *core  = gl3_chain_new(2);
   struct gl3_filter_chain *media = gl3_chain_new(2);
   struct gl3_filter_chain *c;
   int before = live_programs;   /* with each chain's quad program */
   unsigned i, j;
   CHECK(vs && fs && fs2 && core && media, "beside setup");
   vs->text     = strdup("vertex\n");
   fs->text     = strdup("fragment\n");
   fs2->text    = strdup("other\n");
   vs->text_id  = SLANG_TEXT_STAYS;
   fs->text_id  = SLANG_TEXT_STAYS;
   for (j = 0; j < 2; j++)
   {
      c = j ? media : core;
      for (i = 0; i < 2; i++)
      {
         gl3_chain_set_blob(c, i, GL_VERTEX_SHADER, slang_blob_ref(vs));
         gl3_chain_set_blob(c, i, GL_FRAGMENT_SHADER,
               slang_blob_ref(i ? fs : fs2));
         c->common.away_passes   = c->passes;
         c->common.away_count    = i;
         c->common.beside_passes = j ? core->passes : NULL;
         c->common.beside_count  = j ? core->num_passes : 0;
         /* a text that is another's to take is not read */
         CHECK((gl3_pass_text(c->passes[i], GL_FRAGMENT_SHADER) == fs->text)
               == (i == 1) && (i || !gl3_pass_text(c->passes[i], GL_FRAGMENT_SHADER)),
               "the pass reads the wrong text");
         CHECK(gl3_pass_text(c->passes[i], GL_VERTEX_SHADER) == vs->text,
               "the text was copied");
         if (!i)
            gl3_pass_set_shader_text(c->passes[i], GL_FRAGMENT_SHADER,
                  strdup("own\n"));
         CHECK(gl3_pass_link(c->passes[i]), "link");
         c->common.away_passes   = NULL;
         c->common.beside_passes = NULL;
      }
   }
   CHECK(live_programs - before == 2 && !gl3_programs.n,
         "two chains of two stage pairs linked %d programs, %u listed",
         live_programs - before, (unsigned)gl3_programs.n);
   CHECK(core->passes[0]->program == media->passes[0]->program
         && core->passes[1]->program == media->passes[1]->program
         && core->passes[0]->program != core->passes[1]->program,
         "the chain beside gave the wrong programs");
   gl3_chain_free(core);
   CHECK(live_programs - before == 2 - 1, "a program went with the first chain");
   gl3_chain_free(media);
   CHECK(live_programs == before - 2, "programs leaked");
   slang_blob_unref(vs);
   slang_blob_unref(fs);
   slang_blob_unref(fs2);
}

/* LUT images decoded, by path */
static unsigned used_loads, unused_loads;
bool test_image_load(struct texture_image *img, const char *path)
{
   if (!strcmp(path, "used.png"))
      used_loads++;
   else
      unused_loads++;
   img->width  = 4;
   img->height = 4;
   img->pixels = (uint32_t*)calloc(16, sizeof(uint32_t));
   return img->pixels != NULL;
}
void test_image_free(struct texture_image *img)
{
   free(img->pixels);
   img->pixels = NULL;
}

/* A LUT no pass reads is named for the semantic map and never loaded;
 * one a pass reads is loaded once, however often the chain is built. */
static void test_unread_luts(void)
{
   static slang_texture_semantic_meta reads[1];
   struct gl3_filter_chain *chain = gl3_chain_new(1);
   struct video_shader *preset    = (struct video_shader*)calloc(1, sizeof(*preset));
   slang_texture_semantic_array *user;

   CHECK(chain && preset, "a chain and a preset");
   if (!chain || !preset)
   {
      free(preset);
      gl3_chain_free(chain);
      return;
   }
   preset->luts = 2;
   strcpy(preset->lut[0].id, "Used");
   strcpy(preset->lut[0].path, "used.png");
   strcpy(preset->lut[1].id, "Unused");
   strcpy(preset->lut[1].path, "unused.png");
   used_loads = unused_loads = 0;
   CHECK(gl3_filter_chain_load_luts(chain, preset), "the LUTs are named");
   gl3_chain_set_shader_preset(chain, preset);
   CHECK(chain->common.num_luts == 2 && !strcmp(chain->common.luts[1].id, "Unused"),
         "both LUTs are named");
   CHECK(!used_loads && !unused_loads, "nothing is loaded before the passes are reflected");

   memset(reads, 0, sizeof(reads));
   reads[0].texture = true;
   user       = &chain->passes[0]->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_USER];
   user->data = reads;
   user->size = 1;
   CHECK(gl3_chain_load_luts(chain), "the read LUT loads");
   CHECK(gl3_chain_load_luts(chain), "a rebuild loads nothing new");
   CHECK(used_loads == 1, "the read LUT is decoded once: %u", used_loads);
   CHECK(!unused_loads, "the unread LUT is never decoded: %u", unused_loads);
   CHECK(chain->common.luts[0].image && !chain->common.luts[1].image,
         "only the read LUT has a texture");
   user->data = NULL;
   user->size = 0;

   /* a chain of the same preset beside it holds the same image, one
    * that samples it otherwise loads its own, and it goes with the last
    * chain that holds it */
   {
      struct gl3_filter_chain *c[2];
      int textures = live_textures;
      unsigned i;
      for (i = 0; i < 2; i++)
      {
         struct video_shader *again = (struct video_shader*)calloc(1, sizeof(*again));
         c[i] = gl3_chain_new(1);
         CHECK(c[i] && again, "a chain beside");
         if (!c[i] || !again)
            return;
         *again = *preset;
         if (i)
            again->lut[0].wrap = RARCH_WRAP_REPEAT;
         CHECK(gl3_filter_chain_load_luts(c[i], again), "its LUTs are named");
         gl3_chain_set_shader_preset(c[i], again);
         user       = &c[i]->passes[0]->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_USER];
         user->data = reads;
         user->size = 1;
         gl3_chain_set_beside(c[i], chain);
         CHECK(gl3_chain_load_luts(c[i]), "its LUTs load");
         gl3_chain_set_beside(c[i], NULL);
         user->data = NULL;
         user->size = 0;
      }
      CHECK(used_loads == 2 && live_textures == textures + 1,
            "decoded %u times, %d textures more", used_loads, live_textures - textures);
      CHECK(c[0]->common.luts[0].image == chain->common.luts[0].image
            && c[0]->common.luts[0].id != chain->common.luts[0].id
            && !strcmp(c[0]->common.luts[0].id, "Used")
            && c[1]->common.luts[0].image != chain->common.luts[0].image,
            "the wrong image is shared");
      gl3_chain_free(chain);
      CHECK(live_textures == textures + 1, "the image went with the first chain");
      gl3_chain_free(c[1]);
      CHECK(live_textures == textures, "a chain's own image stayed");
      gl3_chain_free(c[0]);
      CHECK(live_textures == textures - 1, "the shared image leaked");
   }
   check_gl_objects();
}

static void test_shrink_chain(void)
{
   struct gl3_filter_chain *chain;
   unsigned allocs, k;

   alloc_calls = 0;
   fail_at     = 0;
   chain       = gl3_filter_chain_create_shrink();
   allocs      = alloc_calls;
   CHECK(chain && chain->num_passes == 2, "shrink chain must have two passes");
   if (chain)
      render_shrink_chain(chain);
   gl3_chain_free(chain);
   check_gl_objects();
   for (k = 1; k <= allocs; k++)
   {
      alloc_calls = 0;
      fail_at     = k;
      chain       = gl3_filter_chain_create_shrink();
      fail_at     = 0;
      CHECK(!chain || (chain->num_passes == 2 && chain->passes[0]->framebuffer),
            "shrink allocation %u of %u left an incomplete chain", k, allocs);
      gl3_chain_free(chain);
      check_gl_objects();
   }
}

/* The history copy, drawn into its framebuffer's texture. */
extern void (*test_framebuffer_copied)(unsigned fb_id);
static void framebuffer_copied(unsigned fb_id)
{
   if (fb_id < TEX_NAMES && fb_texture[fb_id] < TEX_NAMES)
      tex_gen[fb_texture[fb_id]]++;
}

/* One frame through @chain: its input @in, count @count, every pass,
 * and the frame ended. */
static void replay_frame(struct gl3_filter_chain *chain, GLuint in,
      uint64_t count)
{
   struct gl3_filter_chain_texture texture;
   struct gl3_viewport vp;
   float mvp[16];
   memset(&texture, 0, sizeof(texture));
   texture.image  = in;
   texture.dims   = VIDEO_SCALE_PACK(64, 32);
   texture.format = GL_RGBA8;
   vp.pos         = 0;
   vp.dims        = VIDEO_SCALE_PACK(64, 32);
   gl3_build_default_matrix(mvp);
   gl3_filter_chain_set_frame_count(chain, count);
   gl3_filter_chain_set_input_texture(chain, &texture);
   gl3_filter_chain_build_offscreen_passes(chain, &vp);
   mock_bind_framebuffer(GL_FRAMEBUFFER, 0);
   gl3_filter_chain_build_viewport_pass(chain, &vp, mvp);
   gl3_filter_chain_end_frame(chain);
}

/* Each pass that reads sensors is one reader from its pipeline to its
 * free, whichever allocation fails, a swap building the new chain
 * before freeing the old; only those passes borrow the snapshot. */
extern int      test_sensor_readers;
extern unsigned test_sensor_borrows;
extern uint64_t test_sensor_frame;
extern unsigned test_sensor_frame_changes;
static void test_sensor_readers_counted(void)
{
   struct gl3_filter_chain *chain, *next;
   unsigned allocs, k;
   uint32_t words[] = { 0x07230203u, 0x00010000u };
   struct slang_blob *vs = stock_blob(words, sizeof(words));
   struct slang_blob *fs = stock_blob(words, sizeof(words));

   sensor_reflect = true;
   alloc_calls    = 0;
   fail_at        = 0;
   chain          = chain_of(2, vs, fs);
   allocs         = alloc_calls;
   CHECK(chain && test_sensor_readers == 2,
         "sensors: %d readers in a chain of two passes reading them",
         test_sensor_readers);
   next = chain_of(2, vs, fs);
   gl3_chain_free(chain);
   CHECK(next && test_sensor_readers == 2,
         "sensors: %d readers once the chain swapped out was freed",
         test_sensor_readers);
   test_sensor_borrows       = 0;
   test_sensor_frame_changes = 0;
   if (next)
      replay_frame(next, 0x2001, 7);
   CHECK(   test_sensor_borrows == 2 && test_sensor_frame == 7
         && !test_sensor_frame_changes,
         "sensors: %u borrows in a frame of two passes reading them, "
         "for frame %u, %u for another",
         test_sensor_borrows, (unsigned)test_sensor_frame,
         test_sensor_frame_changes);
   if (next)
      replay_frame(next, 0x2003, 8);
   CHECK(test_sensor_frame == 8, "sensors: the next frame borrowed for %u",
         (unsigned)test_sensor_frame);
   gl3_chain_free(next);
   CHECK(!test_sensor_readers, "sensors: %d readers with no chain",
         test_sensor_readers);

   for (k = 1; k <= allocs; k++)
   {
      alloc_calls = 0;
      fail_at     = k;
      chain       = chain_of(2, vs, fs);
      fail_at     = 0;
      gl3_chain_free(chain);
      CHECK(!test_sensor_readers,
            "sensors: allocation %u of %u failed and left %d readers",
            k, allocs, test_sensor_readers);
      test_sensor_readers = 0;
   }

   sensor_reflect = false;
   chain          = chain_of(2, vs, fs);
   test_sensor_borrows = 0;
   if (chain)
      replay_frame(chain, 0x2002, 1);
   CHECK(chain && !test_sensor_readers && !test_sensor_borrows,
         "sensors: passes reading none counted %d readers, borrowed %u",
         test_sensor_readers, test_sensor_borrows);
   gl3_chain_free(chain);
   slang_blob_unref(vs);
   slang_blob_unref(fs);
   check_gl_objects();
}

/* A pass reading its MVP from a uniform block writes it into a slot of
 * mapped storage, bound by its range, where GL is 4.4: a slot is lent
 * again once its last draw's fence has signalled, checked without
 * waiting; a draw finding it busy, or once a fence could not be made,
 * uploads into the ring as before. Below 4.4 nothing changes. */
static void test_ubo_storage(void)
{
   struct gl3_filter_chain *chain;
   unsigned f, sub, ranges;
   float mvp[16];
   uint8_t *slot;
   uint32_t words[] = { 0x07230203u, 0x00010000u };
   struct slang_blob *vs = stock_blob(words, sizeof(words));
   struct slang_blob *fs = stock_blob(words, sizeof(words));

   gl3_build_default_matrix(mvp);
   ubo_reflect   = true;
   gl_major      = 3;
   gl_minor      = 3;
   storage_calls = subdata_calls = range_binds = base_binds = 0;
   chain         = chain_of(2, vs, fs);
   CHECK(chain, "ubo: GL 3.3 chain not built");
   for (f = 0; chain && f < 4; f++)
      replay_frame(chain, 0x3000 + f, f + 1);
   CHECK(!storage_calls && subdata_calls == 8 && !range_binds
         && base_binds == 8,
         "ubo: below GL 4.4, %u storages, %u uploads, %u ranges, %u bases"
         " in 8 draws", storage_calls, subdata_calls, range_binds,
         base_binds);
   gl3_chain_free(chain);

   gl_major      = 4;
   gl_minor      = 6;
   waits_nonzero = 0;
   storage_calls = subdata_calls = range_binds = base_binds = 0;
   chain         = chain_of(2, vs, fs);
   CHECK(chain && storage_calls == 2, "ubo: %u storages for two passes",
         storage_calls);
   for (f = 0; chain && f < 20; f++)
      replay_frame(chain, 0x3100 + f, f + 1);
   CHECK(!subdata_calls && range_binds == 40 && !base_binds,
         "ubo: GL 4.6, %u uploads, %u ranges, %u bases in 40 draws",
         subdata_calls, range_binds, base_binds);
   slot = store_at(last_range_buffer, last_range_at);
   CHECK(slot && !(last_range_at % 256) && !memcmp(slot, mvp, sizeof(mvp)),
         "ubo: the bound slot does not hold the MVP the draw read");

   /* The slot due next is still in flight */
   fences_signalled = false;
   sub              = subdata_calls;
   ranges           = range_binds;
   if (chain)
      replay_frame(chain, 0x3200, 21);
   CHECK(subdata_calls == sub + 2 && range_binds == ranges,
         "ubo: busy slots, %u uploads, %u ranges",
         subdata_calls - sub, range_binds - ranges);
   fences_signalled = true;
   if (chain)
      replay_frame(chain, 0x3201, 22);
   CHECK(range_binds == ranges + 2, "ubo: free slots were not lent again");

   /* A fence that could not be made: no slot is lent after it */
   fence_fail = true;
   if (chain)
      replay_frame(chain, 0x3202, 23);
   fence_fail = false;
   sub        = subdata_calls;
   ranges     = range_binds;
   if (chain)
      replay_frame(chain, 0x3203, 24);
   CHECK(subdata_calls == sub + 2 && range_binds == ranges,
         "ubo: after a failed fence, %u uploads, %u ranges",
         subdata_calls - sub, range_binds - ranges);
   CHECK(!waits_nonzero, "ubo: %u fence checks waited", waits_nonzero);

   gl3_chain_free(chain);
   CHECK(!live_fences, "ubo: %d fences left", live_fences);
   ubo_reflect = false;
   gl_major    = 3;
   gl_minor    = 3;
   slang_blob_unref(vs);
   slang_blob_unref(fs);
   check_gl_objects();
}


/* A replay of the last frame's final pass, in a later frame and at
 * another size, reads what that pass read: the same textures - the
 * first pass's output, its feedback, the history - with nothing drawn
 * into them since, and that frame's count. Feedback does not swap. The
 * history keeps a spare slot, so the frame's end did not write over the
 * one the pass read. */
static void test_replay(void)
{
   GLuint   texture[3];
   unsigned gen[3], u;
   struct gl3_filter_chain *chain;
   struct gl3_framebuffer *fb, *feedback;
   struct gl3_viewport vp;
   float mvp[16];
   uint32_t words[] = { 0x07230203u, 0x00010000u };
   struct slang_blob *vs = stock_blob(words, sizeof(words));
   struct slang_blob *fs = stock_blob(words, sizeof(words));

   /* Created to replay: one history texture more than read. Any other
    * chain keeps only what its passes read. */
   replay_reflect = true;
   chain          = chain_of(2, vs, fs);
   CHECK(chain && chain->num_original_history == 1,
         "a chain made without replay keeps %u history framebuffers",
         chain ? (unsigned)chain->num_original_history : 0);
   gl3_chain_free(chain);
   chain_replay   = true;
   chain          = chain_of(2, vs, fs);
   chain_replay   = false;
   replay_reflect = false;
   slang_blob_unref(vs);
   slang_blob_unref(fs);
   CHECK(chain, "replay chain not built");
   if (!chain)
      return;
   watched_count           = &chain->passes[1]->frame_count;
   test_framebuffer_copied = framebuffer_copied;
   CHECK(chain->num_original_history == 2
         && chain->common.num_original_history == 1,
         "history: %u framebuffers for %u read",
         (unsigned)chain->num_original_history,
         (unsigned)chain->common.num_original_history);
   CHECK(!gl3_filter_chain_replay_ready(chain),
         "a chain with no frame drawn is ready to replay");
   replay_frame(chain, 0x1001, 1);
   replay_frame(chain, 0x1002, 2);
   for (u = 0; u < 3; u++)
   {
      texture[u] = seen_texture[u];
      gen[u]     = seen_gen[u];
   }
   CHECK(seen_count == 2, "frame 2 drew with count %u", (unsigned)seen_count);
   CHECK(gl3_filter_chain_replay_ready(chain), "no replay after a frame");

   fb       = chain->passes[0]->framebuffer;
   feedback = chain->passes[0]->framebuffer_feedback;
   gl3_filter_chain_set_frame_count(chain, 3);
   vp.pos  = 0;
   vp.dims = VIDEO_SCALE_PACK(80, 40);
   gl3_build_default_matrix(mvp);
   mock_bind_framebuffer(GL_FRAMEBUFFER, 0);
   draws = 0;
   gl3_filter_chain_build_viewport_pass_replay(chain, &vp, mvp);
   CHECK(draws == 1, "replay drew %u passes", draws);
   for (u = 0; u < 3; u++)
      CHECK(seen_texture[u] == texture[u] && seen_gen[u] == gen[u],
            "replay unit %u: texture %u gen %u, want %u gen %u", u,
            seen_texture[u], seen_gen[u], texture[u], gen[u]);
   CHECK(seen_count == 2, "replay drew with count %u, want 2",
         (unsigned)seen_count);
   CHECK(chain->passes[1]->frame_count == 3,
         "replay left the count at %u",
         (unsigned)chain->passes[1]->frame_count);
   CHECK(chain->passes[0]->framebuffer == fb
         && chain->passes[0]->framebuffer_feedback == feedback,
         "replay swapped the feedback buffers");
   watched_count           = NULL;
   test_framebuffer_copied = NULL;
   gl3_chain_free(chain);
}

/* A frame read where it lies in a larger texture, with history: the
 * passes read it there, and the frame's end copies the history straight
 * out of that rectangle, through the chain's own quad buffer; the frame
 * is not copied out first. */
extern struct test_partial_copy
{
   unsigned fb_id, vbo, w, h, image, calls;
   float ox, oy, rx, ry;
} test_partial_copy;
static unsigned whole_copies;
static void count_whole_copy(unsigned fb_id) { (void)fb_id; whole_copies++; }
static void test_history_in_place(void)
{
   struct gl3_filter_chain_texture texture;
   struct gl3_viewport vp;
   struct gl3_filter_chain *chain;
   struct gl3_framebuffer *newest;
   float mvp[16];
   uint32_t words[] = { 0x07230203u, 0x00010000u };
   struct slang_blob *vs = stock_blob(words, sizeof(words));
   struct slang_blob *fs = stock_blob(words, sizeof(words));

   replay_reflect   = true;
   chain_frame_rect = true;
   chain            = chain_of(2, vs, fs);
   chain_frame_rect = false;
   replay_reflect   = false;
   slang_blob_unref(vs);
   slang_blob_unref(fs);
   CHECK(chain && chain->num_original_history,
         "a chain reading history was not built");
   if (!chain)
      return;
   /* The stock stages are not slang's: as passes the rewrite took */
   chain->passes[0]->frame_copy = false;
   chain->passes[1]->frame_copy = false;
   gl3_chain_init_frame_in_place(chain);
   CHECK(gl3_filter_chain_reads_in_place(chain),
         "a chain with history reads frames where they lie");

   memset(&texture, 0, sizeof(texture));
   texture.image       = 0x2001;
   texture.dims        = VIDEO_SCALE_PACK(64, 32);
   texture.padded_dims = VIDEO_SCALE_PACK(256, 128);
   texture.origin      = VIDEO_SCALE_PACK(16, 8);
   texture.format      = GL_RGBA8;
   vp.pos              = 0;
   vp.dims             = VIDEO_SCALE_PACK(64, 32);
   gl3_build_default_matrix(mvp);
   memset(&test_partial_copy, 0, sizeof(test_partial_copy));
   whole_copies            = 0;
   test_framebuffer_copied = count_whole_copy;
   gl3_filter_chain_set_input_texture(chain, &texture);
   CHECK(!chain->copy_framebuffer && !test_partial_copy.calls,
         "the frame was copied out of its texture");
   gl3_filter_chain_build_offscreen_passes(chain, &vp);
   mock_bind_framebuffer(GL_FRAMEBUFFER, 0);
   gl3_filter_chain_build_viewport_pass(chain, &vp, mvp);
   gl3_filter_chain_end_frame(chain);
   test_framebuffer_copied = NULL;
   newest = chain->original_history[gfx_media_history_ring_get(&chain->history_ring, 0)];
   CHECK(test_partial_copy.calls == 1 && !whole_copies,
         "history: %u copies from the rectangle, %u of the whole texture",
         test_partial_copy.calls, whole_copies);
   CHECK(     test_partial_copy.fb_id == newest->framebuffer
         && test_partial_copy.image == 0x2001
         && test_partial_copy.w == 64 && test_partial_copy.h == 32,
         "history copied into %u from %u, %ux%u",
         test_partial_copy.fb_id, test_partial_copy.image,
         test_partial_copy.w, test_partial_copy.h);
   CHECK(     test_partial_copy.ox == 16.0f / 256.0f
         && test_partial_copy.oy == 8.0f / 128.0f
         && test_partial_copy.rx == 64.0f / 256.0f
         && test_partial_copy.ry == 32.0f / 128.0f,
         "history copied from (%g, %g) size (%g, %g)",
         test_partial_copy.ox, test_partial_copy.oy,
         test_partial_copy.rx, test_partial_copy.ry);
   CHECK(test_partial_copy.vbo && test_partial_copy.vbo == chain->common.partial_vbo
         && test_partial_copy.vbo != chain->common.quad_vbo,
         "the copy drew through buffer %u, not the chain's own",
         test_partial_copy.vbo);
   gl3_chain_free(chain);
   check_gl_objects();
}

/* Which framebuffer each offscreen pass draws into
 * (gl3_chain_share_targets()): a pass draws into an earlier pass's
 * texture once nothing reads that texture again this frame, matching
 * in size, format and level cap, and gives its own back; a pass read
 * through PassFeedback, a pass whose output is read by itself or an
 * earlier pass (last frame's), or a frame drawn in scanline bands
 * keeps its own. */
#define SHARE_PASSES 5
struct share_rig
{
   struct gl3_filter_chain    chain;
   struct gl3_pass           *passes[SHARE_PASSES];
   struct gl3_pass            pass[SHARE_PASSES];
   struct gl3_framebuffer     fb[SHARE_PASSES];
   struct gl3_framebuffer     feedback;
   slang_texture_semantic_meta outputs[SHARE_PASSES][SHARE_PASSES];
};

static void share_rig_init(struct share_rig *r)
{
   unsigned i;
   memset(r, 0, sizeof(*r));
   r->chain.passes             = r->passes;
   r->chain.num_passes         = SHARE_PASSES;
   r->chain.input_texture.dims = VIDEO_SCALE_PACK(320, 240);
   for (i = 0; i < SHARE_PASSES; i++)
   {
      struct gl3_pass *pass        = &r->pass[i];
      r->passes[i]                 = pass;
      pass->pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
      pass->pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
      pass->pass_info.scale_x      = 1.0f;
      pass->pass_info.scale_y      = 1.0f;
      pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT]
         .data = r->outputs[i];
      pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT]
         .size = SHARE_PASSES;
      if (i == SHARE_PASSES - 1)
      {
         pass->final_pass = true;
         continue;
      }
      r->fb[i].image       = 0x700 + i;
      r->fb[i].framebuffer = 0x800 + i;
      r->fb[i].format      = GL_RGBA8;
      r->fb[i].max_levels  = 1;
      r->fb[i].levels      = 1;
      r->fb[i].complete    = true;
      r->fb[i].size_dims   = VIDEO_SCALE_PACK(320, 240);
      pass->framebuffer    = &r->fb[i];
      pass->fb_target      = &r->fb[i];
   }
}

static void share_rig_check(struct share_rig *r, const char *what,
      const int *want)
{
   unsigned i;
   gl3_viewport vp;
   vp.pos  = 0;
   vp.dims = VIDEO_SCALE_PACK(640, 480);
   gl3_chain_share_targets(&r->chain, &vp);
   for (i = 0; i < SHARE_PASSES - 1; i++)
   {
      int got = (int)(r->pass[i].fb_target - r->fb);
      CHECK(got == want[i], "%s: pass %u draws into %d, want %d",
            what, i, got, want[i]);
      CHECK((want[i] == (int)i) == (r->fb[i].image != 0),
            "%s: pass %u %s its own texture", what, i,
            r->fb[i].image ? "kept" : "gave up");
   }
}

static void test_share_targets(void)
{
   struct share_rig *r = (struct share_rig*)calloc(1, sizeof(*r));
   static const int ping_pong[] = { 0, 1, 0, 1 };
   static const int read_late[] = { 0, 1, 2, 1 };
   static const int pinned[]    = { 0, 1, 2, 1 };
   static const int resized[]   = { 0, 1, 2, 3 };
   static const int formats[]   = { 0, 1, 2, 0 };
   static const int mipped[]    = { 0, 1, 0, 3 };
   static const int own[]       = { 0, 1, 2, 3 };
   int textures                 = live_textures;
   if (!r)
      return;

   share_rig_init(r);
   share_rig_check(r, "same sizes", ping_pong);
   CHECK(live_textures == textures - 2, "same sizes: %d textures freed",
         textures - live_textures);
   share_rig_check(r, "next frame", ping_pong);
   CHECK(live_textures == textures - 2, "next frame freed more");
   live_textures = textures;

   /* The last pass reading pass 0's output keeps it until then */
   share_rig_init(r);
   r->outputs[3][0].texture = true;
   share_rig_check(r, "PassOutput0 read by pass 3", read_late);

   /* Pass 1 reads pass 3's output of the last frame, pass 2 its own:
    * both keep their textures to the next frame */
   share_rig_init(r);
   r->outputs[1][3].texture = true;
   r->outputs[2][2].texture = true;
   share_rig_check(r, "last frame's outputs read", own);

   /* Read through PassFeedback next frame: pass 0 keeps its own */
   share_rig_init(r);
   r->pass[0].framebuffer_feedback = &r->feedback;
   share_rig_check(r, "PassFeedback0", pinned);

   share_rig_init(r);
   r->pass[2].pass_info.scale_x = 2.0f;
   share_rig_check(r, "a pass at another size", resized);

   share_rig_init(r);
   r->fb[2].format = GL_RGBA16F;
   share_rig_check(r, "another format", formats);

   share_rig_init(r);
   r->fb[3].max_levels = 4;
   share_rig_check(r, "another level cap", mipped);

   share_rig_init(r);
   r->pass[1].simulate_scanline = true;
   share_rig_check(r, "scanline bands", own);

   share_rig_init(r);
   r->chain.num_passes    = 3;
   r->pass[2].final_pass  = true;
   r->pass[2].framebuffer = NULL;
   {
      gl3_viewport vp;
      vp.pos  = 0;
      vp.dims = VIDEO_SCALE_PACK(640, 480);
      gl3_chain_share_targets(&r->chain, &vp);
      CHECK(r->pass[0].fb_target == &r->fb[0]
            && r->pass[1].fb_target == &r->fb[1],
            "two offscreen passes shared");
   }
   live_textures = textures;
   free(r);
}

int main(void)
{
   unsigned allocs, k;
   struct gl3_filter_chain *chain;

   __rglgen_glGenBuffers    = (RGLSYMGLGENBUFFERSPROC)mock_gen_buffers;
   __rglgen_glBindBuffer    = (RGLSYMGLBINDBUFFERPROC)mock_bind_ubo;
   __rglgen_glBufferData    = (RGLSYMGLBUFFERDATAPROC)mock_buffer_data;
   __rglgen_glDeleteBuffers = (RGLSYMGLDELETEBUFFERSPROC)mock_delete_ubo_buffers;
   __rglgen_glBufferStorage   = (RGLSYMGLBUFFERSTORAGEPROC)mock_buffer_storage;
   __rglgen_glMapBufferRange  = (RGLSYMGLMAPBUFFERRANGEPROC)mock_map_range;
   __rglgen_glFenceSync       = (RGLSYMGLFENCESYNCPROC)mock_fence;
   __rglgen_glClientWaitSync  = (RGLSYMGLCLIENTWAITSYNCPROC)mock_client_wait;
   __rglgen_glDeleteSync      = (RGLSYMGLDELETESYNCPROC)mock_delete_sync;
   __rglgen_glBindBufferRange = (RGLSYMGLBINDBUFFERRANGEPROC)mock_bind_range;
   __rglgen_glBindBufferBase  = (RGLSYMGLBINDBUFFERBASEPROC)mock_bind_base;
   __rglgen_glBufferSubData   = (RGLSYMGLBUFFERSUBDATAPROC)mock_sub_data;
   __rglgen_glCreateShader       = (RGLSYMGLCREATESHADERPROC)mock_create;
   __rglgen_glDeleteShader       = (RGLSYMGLDELETESHADERPROC)mock_delete_shader;
   __rglgen_glShaderSource       = (RGLSYMGLSHADERSOURCEPROC)mock_shader_source;
   __rglgen_glCompileShader      = (RGLSYMGLCOMPILESHADERPROC)mock_compile;
   __rglgen_glGetShaderiv        = (RGLSYMGLGETSHADERIVPROC)mock_get_iv;
   __rglgen_glGetShaderInfoLog   = (RGLSYMGLGETSHADERINFOLOGPROC)mock_get_log;
   __rglgen_glCreateProgram      = (RGLSYMGLCREATEPROGRAMPROC)mock_create_program;
   __rglgen_glDeleteProgram      = (RGLSYMGLDELETEPROGRAMPROC)mock_delete_program;
   __rglgen_glAttachShader       = (RGLSYMGLATTACHSHADERPROC)mock_attach;
   __rglgen_glBindAttribLocation = (RGLSYMGLBINDATTRIBLOCATIONPROC)mock_bind_attrib;
   __rglgen_glLinkProgram        = (RGLSYMGLLINKPROGRAMPROC)mock_compile;
   __rglgen_glGetProgramiv       = (RGLSYMGLGETPROGRAMIVPROC)mock_get_iv;
   __rglgen_glGetProgramInfoLog  = (RGLSYMGLGETPROGRAMINFOLOGPROC)mock_get_log;
   __rglgen_glUseProgram         = (RGLSYMGLUSEPROGRAMPROC)mock_use;
   __rglgen_glGetUniformLocation = (RGLSYMGLGETUNIFORMLOCATIONPROC)mock_uniform_location;
   __rglgen_glGetUniformBlockIndex = (RGLSYMGLGETUNIFORMBLOCKINDEXPROC)mock_uniform_block_index;
   __rglgen_glGenFramebuffers       = (RGLSYMGLGENFRAMEBUFFERSPROC)mock_gen_framebuffers;
   __rglgen_glDeleteFramebuffers    = (RGLSYMGLDELETEFRAMEBUFFERSPROC)mock_delete_framebuffers;
   __rglgen_glBindFramebuffer       = (RGLSYMGLBINDFRAMEBUFFERPROC)mock_bind_framebuffer;
   __rglgen_glCheckFramebufferStatus = (RGLSYMGLCHECKFRAMEBUFFERSTATUSPROC)mock_framebuffer_status;
   __rglgen_glFramebufferTexture2D  = (RGLSYMGLFRAMEBUFFERTEXTURE2DPROC)mock_framebuffer_texture;
   __rglgen_glTexStorage2D          = (RGLSYMGLTEXSTORAGE2DPROC)mock_storage;
   __rglgen_glGenerateMipmap        = (RGLSYMGLGENERATEMIPMAPPROC)mock_mipmap;
   __rglgen_glActiveTexture         = (RGLSYMGLACTIVETEXTUREPROC)mock_active_texture;
   __rglgen_glEnableVertexAttribArray = (RGLSYMGLENABLEVERTEXATTRIBARRAYPROC)mock_attrib;
   __rglgen_glDisableVertexAttribArray = (RGLSYMGLDISABLEVERTEXATTRIBARRAYPROC)mock_attrib;
   __rglgen_glVertexAttribPointer   = (RGLSYMGLVERTEXATTRIBPOINTERPROC)mock_attrib_pointer;

   alloc_calls = 0;
   fail_at     = 0;
   chain       = gl3_chain_new(PASSES);
   allocs      = alloc_calls;
   CHECK(chain && chain->num_passes == PASSES, "with memory: %u passes",
         PASSES);
   gl3_chain_free(chain);

   for (k = 1; k <= allocs; k++)
   {
      alloc_calls = 0;
      fail_at     = k;
      chain       = gl3_chain_new(PASSES);
      fail_at     = 0;
      CHECK(!chain || chain->num_passes == PASSES,
            "allocation %u of %u failed and gl3_chain_new gave a chain "
            "of %u passes", k, allocs,
            chain ? (unsigned)chain->num_passes : 0);
      gl3_chain_free(chain);
   }

   test_shrink_chain();
   test_shared_programs();
   test_programs_beside();
   test_viewer_colour();
   test_unread_luts();
   test_replay();
   test_history_in_place();
   test_share_targets();
   test_sensor_readers_counted();
   test_ubo_storage();

   if (failures)
   {
      printf("gl3_chain_alloc_test: %u failure(s)\n", failures);
      return 1;
   }
   printf("gl3_chain_alloc_test: OK (%u allocations)\n", allocs);
   return 0;
}
