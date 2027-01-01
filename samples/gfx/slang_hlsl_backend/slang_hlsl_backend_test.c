/* A slang pass translated for the Direct3D 10/11/12 drivers.
 *
 * The real slang_process() and glslang_util.c, with rslc compiling the
 * pass and printing its HLSL; only the pass source is read from here
 * rather than from a file. The pass must come back as HLSL source, a
 * preset's simulated SourceSize reaches the first pass only, and a
 * preset lent to a chain is only read.
 *
 * The stages:
 *
 *   #version 450
 *   layout(set = 0, binding = 0, std140) uniform UBO
 *   {
 *      mat4 MVP;
 *   } global;
 *   #pragma stage vertex
 *   layout(location = 0) in vec4 Position;
 *   layout(location = 1) in vec2 TexCoord;
 *   layout(location = 0) out vec2 vTexCoord;
 *   void main()
 *   {
 *      gl_Position = global.MVP * Position;
 *      vTexCoord   = TexCoord;
 *   }
 *   #pragma stage fragment
 *   layout(location = 0) in vec2 vTexCoord;
 *   layout(location = 0) out vec4 FragColor;
 *   layout(set = 0, binding = 2) uniform sampler2D Source;
 *   void main()
 *   {
 *      FragColor = texture(Source, vTexCoord);
 *   }
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#include <boolean.h>

#include "gfx/video_shader_parse.h"
#include "gfx/drivers_shader/slang_process.h"
#include "gfx/drivers_shader/slang_blob.h"
#include "input/input_sensor_snap.h"

#include "gfx/video_defines.h"


static unsigned failures = 0;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
         failures++; \
      } \
   } while (0)

/* A pass named by #pragma name, with a parameter and a history frame;
 * the next reads its output and feedback by that name. */
static const char named_slang[] =
      "#version 450\n"
      "layout(set = 0, binding = 0, std140) uniform UBO\n"
      "{\n"
      "   mat4 MVP;\n"
      "} global;\n"
      "layout(push_constant) uniform Push\n"
      "{\n"
      "   float STRENGTH;\n"
      "} params;\n"
      "#pragma parameter STRENGTH \"Strength\" 0.5 0.0 1.0 0.1\n"
      "#pragma name First\n"
      "#pragma stage vertex\n"
      "layout(location = 0) in vec4 Position;\n"
      "layout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 vTexCoord;\n"
      "void main()\n"
      "{\n"
      "   gl_Position = global.MVP * Position;\n"
      "   vTexCoord   = TexCoord;\n"
      "}\n"
      "#pragma stage fragment\n"
      "layout(location = 0) in vec2 vTexCoord;\n"
      "layout(location = 0) out vec4 FragColor;\n"
      "layout(set = 0, binding = 2) uniform sampler2D Source;\n"
      "layout(set = 0, binding = 3) uniform sampler2D OriginalHistory1;\n"
      "void main()\n"
      "{\n"
      "   FragColor = params.STRENGTH * texture(Source, vTexCoord)\n"
      "         + texture(OriginalHistory1, vTexCoord);\n"
      "}\n";

static const char reader_slang[] =
      "#version 450\n"
      "layout(set = 0, binding = 0, std140) uniform UBO\n"
      "{\n"
      "   mat4 MVP;\n"
      "} global;\n"
      "#pragma stage vertex\n"
      "layout(location = 0) in vec4 Position;\n"
      "layout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 vTexCoord;\n"
      "void main()\n"
      "{\n"
      "   gl_Position = global.MVP * Position;\n"
      "   vTexCoord   = TexCoord;\n"
      "}\n"
      "#pragma stage fragment\n"
      "layout(location = 0) in vec2 vTexCoord;\n"
      "layout(location = 0) out vec4 FragColor;\n"
      "layout(set = 0, binding = 2) uniform sampler2D First;\n"
      "layout(set = 0, binding = 3) uniform sampler2D FirstFeedback;\n"
      "void main()\n"
      "{\n"
      "   FragColor = texture(First, vTexCoord)\n"
      "         + texture(FirstFeedback, vTexCoord);\n"
      "}\n";

/* --- the SPIR-V cache: always a miss, nothing kept ------------------ */

/* A key that tells the lanes' sources apart, since the blob table
 * lists live stages under it. */
static unsigned long key_sum(const char *s, unsigned long h)
{
   while (*s)
      h = h * 33 + (unsigned char)*s++;
   return h;
}

bool spirv_cache_compute_hash(const char *vertex_source,
      const char *fragment_source, const char *compiler, char *hash_out)
{
   sprintf(hash_out, "%08lx%08lx%08lx%08lx",
         key_sum(vertex_source, 5381) & 0xfffffffful,
         key_sum(fragment_source, 5381) & 0xfffffffful,
         key_sum(compiler, 5381) & 0xfffffffful,
         (unsigned long)(strlen(vertex_source) + strlen(fragment_source))
            & 0xfffffffful);
   return true;
}

bool spirv_cache_load(const char *hash, struct glslang_output *output)
{
   (void)hash;
   (void)output;
   return false;
}

bool spirv_cache_save(const char *hash, const struct glslang_output *output)
{
   (void)hash;
   (void)output;
   return true;
}

/* --- the frontend's logger ------------------------------------------ */

static char last_error[512];

void RARCH_LOG_V(const char *tag, const char *fmt, va_list ap)
{
   (void)tag;
   (void)fmt;
   (void)ap;
}

void RARCH_LOG_BUFFER(uint8_t *data, size_t len)
{
   (void)data;
   (void)len;
}

void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(last_error, sizeof(last_error), fmt, ap);
   va_end(ap);
}

/* --- the pass source, read from here ------------------------------- */

static const char stock_slang[] =
      "#version 450\n"
      "layout(set = 0, binding = 0, std140) uniform UBO\n"
      "{\n"
      "   mat4 MVP;\n"
      "} global;\n"
      "#pragma stage vertex\n"
      "layout(location = 0) in vec4 Position;\n"
      "layout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 vTexCoord;\n"
      "void main()\n"
      "{\n"
      "   gl_Position = global.MVP * Position;\n"
      "   vTexCoord   = TexCoord;\n"
      "}\n"
      "#pragma stage fragment\n"
      "layout(location = 0) in vec2 vTexCoord;\n"
      "layout(location = 0) out vec4 FragColor;\n"
      "layout(set = 0, binding = 2) uniform sampler2D Source;\n"
      "void main()\n"
      "{\n"
      "   FragColor = texture(Source, vTexCoord);\n"
      "}\n";

/* A pass that reads SourceSize. */
static const char sized_slang[] =
      "#version 450\n"
      "layout(set = 0, binding = 0, std140) uniform UBO\n"
      "{\n"
      "   mat4 MVP;\n"
      "} global;\n"
      "layout(push_constant) uniform Push\n"
      "{\n"
      "   vec4 SourceSize;\n"
      "} params;\n"
      "#pragma stage vertex\n"
      "layout(location = 0) in vec4 Position;\n"
      "layout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 vTexCoord;\n"
      "void main()\n"
      "{\n"
      "   gl_Position = global.MVP * Position;\n"
      "   vTexCoord   = TexCoord;\n"
      "}\n"
      "#pragma stage fragment\n"
      "layout(location = 0) in vec2 vTexCoord;\n"
      "layout(location = 0) out vec4 FragColor;\n"
      "layout(set = 0, binding = 2) uniform sampler2D Source;\n"
      "void main()\n"
      "{\n"
      "   FragColor = texture(Source,\n"
      "         vTexCoord * params.SourceSize.zw * params.SourceSize.xy);\n"
      "}\n";

/* A pass that declares a history frame and its own feedback and reads
 * neither. */
static const char unread_slang[] =
      "#version 450\n"
      "layout(set = 0, binding = 0, std140) uniform UBO\n"
      "{\n"
      "   mat4 MVP;\n"
      "} global;\n"
      "#pragma stage vertex\n"
      "layout(location = 0) in vec4 Position;\n"
      "layout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 vTexCoord;\n"
      "void main()\n"
      "{\n"
      "   gl_Position = global.MVP * Position;\n"
      "   vTexCoord   = TexCoord;\n"
      "}\n"
      "#pragma stage fragment\n"
      "layout(location = 0) in vec2 vTexCoord;\n"
      "layout(location = 0) out vec4 FragColor;\n"
      "layout(set = 0, binding = 2) uniform sampler2D Source;\n"
      "layout(set = 0, binding = 3) uniform sampler2D OriginalHistory3;\n"
      "layout(set = 0, binding = 4) uniform sampler2D PassFeedback0;\n"
      "vec4 never() { return texture(OriginalHistory3, vTexCoord); }\n"
      "void main()\n"
      "{\n"
      "   FragColor = texture(Source, vTexCoord);\n"
      "}\n";

/* A pass that reads every sensor: two in the UBO, one pushed. */
static const char sensor_slang[] =
      "#version 450\n"
      "layout(set = 0, binding = 0, std140) uniform UBO\n"
      "{\n"
      "   mat4 MVP;\n"
      "   vec3 Gyroscope;\n"
      "   vec3 Accelerometer;\n"
      "} global;\n"
      "layout(push_constant) uniform Push\n"
      "{\n"
      "   vec3 AccelerometerRest;\n"
      "} params;\n"
      "#pragma stage vertex\n"
      "layout(location = 0) in vec4 Position;\n"
      "layout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 vTexCoord;\n"
      "void main()\n"
      "{\n"
      "   gl_Position = global.MVP * Position;\n"
      "   vTexCoord   = TexCoord;\n"
      "}\n"
      "#pragma stage fragment\n"
      "layout(location = 0) in vec2 vTexCoord;\n"
      "layout(location = 0) out vec4 FragColor;\n"
      "layout(set = 0, binding = 2) uniform sampler2D Source;\n"
      "void main()\n"
      "{\n"
      "   FragColor = texture(Source, vTexCoord)\n"
      "      + vec4(global.Gyroscope + global.Accelerometer\n"
      "            - params.AccelerometerRest, 0.0);\n"
      "}\n";

static const char full_push_slang[] =
      "#version 450\n"
      "layout(push_constant) uniform Push { mat4 MVP; vec4 OutputSize;"
      "vec4 OriginalSize; vec4 SourceSize; uint FrameCount; } params;\n"
      "#pragma stage vertex\n"
      "layout(location=0) in vec4 Position;\n"
      "layout(binding=1) uniform sampler2D LUT;\n"
      "void main() { gl_Position=params.MVP*Position+textureLod(LUT,vec2(0.5),0.0); }\n"
      "#pragma stage fragment\n"
      "layout(binding=0) uniform sampler2D Source;\n"
      "layout(location=0) out vec4 colour;\n"
      "void main() { colour=texture(Source,vec2(0.5)); }\n";

static const char viewer_push_slang[] =
      "#version 450\n"
      "layout(push_constant) uniform Push { mat4 MVP; vec4 OutputSize;"
      "vec4 OriginalSize; vec4 SourceSize; uint FrameCount; } params;\n"
      "#pragma stage vertex\n"
      "layout(location=0) in vec4 Position;\n"
      "layout(location=1) in vec2 TexCoord;\n"
      "layout(location=0) out vec2 uv;\n"
      "void main() { gl_Position=params.MVP*Position; uv=TexCoord; }\n"
      "#pragma stage fragment\n"
      "layout(binding=0) uniform sampler2D Source;\n"
      "layout(location=0) in vec2 uv;\n"
      "layout(location=0) out vec4 colour;\n"
      "void main() { colour=texture(Source,uv); }\n";

/* What check_frame_reads() compiles, named "reads.slang" */
static const char *reads_body;
static char reads_slang[4096];

bool video_shader_source_read(const char *ident, char **buf, int64_t *len)
{
   const char *src;
   size_t n;
   if (!ident || !buf)
      return false;
   if (!strcmp(ident, "stock.slang"))
      src = stock_slang;
   else if (!strcmp(ident, "full-push.slang"))
      src = full_push_slang;
   else if (!strcmp(ident, "viewer-push.slang"))
      src = viewer_push_slang;
   else if (!strcmp(ident, "sized.slang"))
      src = sized_slang;
   else if (!strcmp(ident, "unread.slang"))
      src = unread_slang;
   else if (!strcmp(ident, "sensor.slang"))
      src = sensor_slang;
   else if (!strcmp(ident, "named.slang"))
      src = named_slang;
   else if (!strcmp(ident, "reader.slang"))
      src = reader_slang;
   else if (!strcmp(ident, "reads.slang"))
   {
      snprintf(reads_slang, sizeof(reads_slang),
            "#version 450\n"
            "layout(std140, set = 0, binding = 0) uniform UBO { mat4 MVP; } global;\n"
            "layout(push_constant) uniform Push { vec4 SourceSize; int Count; } params;\n"
            "#pragma stage vertex\n"
            "layout(location = 0) in vec4 Position;\n"
            "layout(location = 1) in vec2 TexCoord;\n"
            "layout(location = 0) out vec2 uv;\n"
            "void main() { gl_Position = global.MVP * Position; uv = TexCoord; }\n"
            "#pragma stage fragment\n"
            "layout(location = 0) in vec2 uv;\n"
            "layout(location = 0) out vec4 FragColor;\n"
            "layout(set = 0, binding = 2) uniform sampler2D Source;\n"
            "layout(set = 0, binding = 3) uniform sampler2D Original;\n"
            "layout(set = 0, binding = 4) uniform sampler2D Lut;\n%s\n", reads_body);
      src = reads_slang;
   }
   else
      return false;
   n = strlen(src);
   if (!(*buf = (char*)malloc(n + 1)))
      return false;
   memcpy(*buf, src, n + 1);
   if (len)
      *len = (int64_t)n;
   return true;
}

bool video_shader_source_resolve(const char *parent, const char *name,
      char *s, size_t len)
{
   (void)parent;
   if (!name || !*name || !s || !len || strlen(name) >= len)
      return false;
   strcpy(s, name);
   return true;
}

const char *video_shader_source_ident_name(const char *ident)
{
   return (ident && *ident) ? ident : NULL;
}

bool video_shader_source_ident_is_slang(const char *ident)
{
   size_t n = ident ? strlen(ident) : 0;
   return n > 6 && !strcmp(ident + n - 6, ".slang");
}

/* --- the rest of the frontend --------------------------------------- */

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}

/* --- the simulated SourceSize ------------------------------------- */

static const uniform_sem_t *find_uniform(const pass_semantics_t *sem,
      const char *id)
{
   unsigned i;
   int j;
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      for (j = 0; j < sem->cbuffers[i].uniform_count; j++)
         if (!strcmp(sem->cbuffers[i].uniforms[j].id, id))
            return &sem->cbuffers[i].uniforms[j];
   return NULL;
}

static void free_pass(struct video_shader *shader, unsigned n,
      pass_semantics_t *sem)
{
   unsigned i;
   free(shader->pass[n].source.string.vertex);
   free(shader->pass[n].source.string.fragment);
   shader->pass[n].source.string.vertex   = NULL;
   shader->pass[n].source.string.fragment = NULL;
   free(sem->textures);
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      free(sem->cbuffers[i].uniforms);
   memset(sem, 0, sizeof(*sem));
}

/* A pass reading sensors is marked so, its sensor uniforms sourced from
 * the frame's snapshot whatever the driver's map holds; written as the
 * D3D and Metal uploads write them, each lands where it is read. A pass
 * reading none is not marked. */
static void check_sensors(void)
{
   static struct video_shader shader;
   static const char *const names[3] = {
      "Gyroscope", "Accelerometer", "AccelerometerRest" };
   static const unsigned at[3] = {
      INPUT_SENSOR_SNAP_GYRO, INPUT_SENSOR_SNAP_ACCEL, INPUT_SENSOR_SNAP_REST };
   semantics_map_t map;
   pass_semantics_t sem;
   float mvp[16], decoy[3], snap[9];
   uint8_t buffers[SLANG_CBUFFER_MAX][256];
   void *source_view = NULL;
   float source_size[4];
   unsigned i, j;

   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image = &source_view;
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size  = source_size;
   map.uniforms[SLANG_SEMANTIC_MVP]                  = mvp;
   map.uniforms[SLANG_SEMANTIC_GYROSCOPE]            = decoy;
   shader.passes = 1;
   strcpy(shader.pass[0].source.path, "sensor.slang");

   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the sensor pass did not translate");
   CHECK(sem.reads_sensors, "a pass reading sensors is not marked so");
   for (i = 0; i < 3; i++)
   {
      const uniform_sem_t *u = find_uniform(&sem, names[i]);
      CHECK(u && u->sensor == 1 + at[i] && !u->data && !u->param
            && u->size == 3 * sizeof(float),
            "a sensor uniform is not sourced from the snapshot");
   }

   for (i = 0; i < 9; i++)
      snap[i] = 1.0f + (float)i;
   memset(buffers, 0, sizeof(buffers));
   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      const uniform_sem_t *u = sem.cbuffers[j].uniforms;
      for (; u && u->size; u++)
         if (u->sensor && u->offset + u->size <= sizeof(buffers[j]))
            memcpy(buffers[j] + u->offset, snap + u->sensor - 1, u->size);
   }
   for (i = 0; i < 3; i++)
   {
      const uniform_sem_t *u = find_uniform(&sem, names[i]);
      unsigned cb = u && u >= sem.cbuffers[SLANG_CBUFFER_PC].uniforms
         && sem.cbuffers[SLANG_CBUFFER_PC].uniforms
         && u < sem.cbuffers[SLANG_CBUFFER_PC].uniforms
            + sem.cbuffers[SLANG_CBUFFER_PC].uniform_count
         ? SLANG_CBUFFER_PC : SLANG_CBUFFER_UBO;
      CHECK(u && !memcmp(buffers[cb] + u->offset, snap + at[i],
               3 * sizeof(float)),
            "a sensor's snapshot values are not where it is read");
   }
   free_pass(&shader, 0, &sem);

   strcpy(shader.pass[0].source.path, "stock.slang");
   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem)
         && !sem.reads_sensors,
         "a pass reading no sensors is marked as reading them");
   free_pass(&shader, 0, &sem);
}

/* A preset's simulated size reaches the first pass's SourceSize, and
 * only the first pass's. The D3D drivers copy the semantics a pass was
 * reflected into and clear the original, and Metal copies its
 * uniforms, so what the uniform reads must outlive that copy. */
static void check_simulated_source_size(void)
{
   static struct video_shader shader;
   semantics_map_t map;
   pass_semantics_t sem, kept;
   const uniform_sem_t *u;
   const float *v;
   float mvp[16];
   void *source_view = NULL;
   float source_size[4] = { 1024.0f, 768.0f, 1.0f / 1024.0f, 1.0f / 768.0f };

   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image = &source_view;
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size  = source_size;
   map.uniforms[SLANG_SEMANTIC_MVP]                  = mvp;

   shader.passes          = 2;
   shader.sim_source_dims = VIDEO_SCALE_PACK(320, 240);
   strcpy(shader.pass[0].source.path, "sized.slang");
   strcpy(shader.pass[1].source.path, "sized.slang");
   /* As the preset parser defaults: the first pass only. */
   shader.pass[0].use_simulated_res = true;
   shader.pass[1].use_simulated_res = false;

   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the SourceSize pass did not translate");
   u = find_uniform(&sem, "SourceSize");
   CHECK(u != NULL, "the first pass has no SourceSize uniform");
   if (u)
   {
      CHECK(u->data != (void*)source_size,
            "the first pass reads the real size with a simulated one set");
      /* As d3d10's deferred loader does: copy, then clear the original. */
      kept = sem;
      memset(&sem, 0xa5, sizeof(sem));
      u = find_uniform(&kept, "SourceSize");
      v = u ? (const float*)u->data : NULL;
      CHECK(v && v[0] == 320.0f && v[1] == 240.0f
            && v[2] == 1.0f / 320.0f && v[3] == 1.0f / 240.0f,
            "the simulated SourceSize did not survive the semantics' copy");
      free_pass(&shader, 0, &kept);
   }
   else
      free_pass(&shader, 0, &sem);

   CHECK(slang_process(&shader, 1, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the second SourceSize pass did not translate");
   u = find_uniform(&sem, "SourceSize");
   CHECK(u && u->data == (void*)source_size,
         "a later pass was told the simulated size");
   free_pass(&shader, 1, &sem);

   /* A later pass that opts in is told the simulated size, and a
    * first pass that opts out keeps the real one. */
   shader.pass[0].use_simulated_res = false;
   shader.pass[1].use_simulated_res = true;
   CHECK(slang_process(&shader, 1, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the opted-in second pass did not translate");
   u = find_uniform(&sem, "SourceSize");
   v = u ? (const float*)u->data : NULL;
   CHECK(v && v != source_size && v[0] == 320.0f && v[1] == 240.0f,
         "an opted-in later pass was not told the simulated size");
   free_pass(&shader, 1, &sem);

   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the opted-out first pass did not translate");
   u = find_uniform(&sem, "SourceSize");
   CHECK(u && u->data == (void*)source_size,
         "an opted-out first pass was told the simulated size");
   free_pass(&shader, 0, &sem);
   shader.pass[0].use_simulated_res = true;
   shader.pass[1].use_simulated_res = false;

   shader.sim_source_dims = 0;
   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the SourceSize pass did not translate without a simulated size");
   u = find_uniform(&sem, "SourceSize");
   CHECK(u && u->data == (void*)source_size,
         "the first pass lost its real size with none simulated");
   free_pass(&shader, 0, &sem);
}

/* Samplers the pass never reads are left out: no texture to bind, no
 * history frame kept, no feedback buffer. */
static void check_unread_samplers(void)
{
   static struct video_shader shader;
   semantics_map_t map;
   pass_semantics_t sem;
   float mvp[16];
   void *views[4] = { NULL, NULL, NULL, NULL };
   float sizes[4][4];
   unsigned i;

   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image           = &views[0];
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size            = sizes[0];
   map.textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].image = &views[1];
   map.textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].size  = sizes[1];
   map.textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK].image    = &views[2];
   map.textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK].size     = sizes[2];
   map.uniforms[SLANG_SEMANTIC_MVP]                            = mvp;

   shader.passes = 1;
   strcpy(shader.pass[0].source.path, "unread.slang");
   CHECK(slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the pass with unread samplers did not translate");
   CHECK(sem.texture_count == 1, "an unread sampler is bound");
   CHECK(shader.history_size == 0, "an unread history frame is kept");
   CHECK(!shader.pass[0].feedback, "an unread feedback buffer is kept");
   free(shader.pass[0].source.string.vertex);
   free(shader.pass[0].source.string.fragment);
   free(sem.textures);
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      free(sem.cbuffers[i].uniforms);
}

/* --- a preset lent to a chain ------------------------------------- */

static void free_lent_pass(slang_lent_t *state, unsigned n,
      pass_semantics_t *sem)
{
   unsigned i;
   free(state->vertex[n]);
   free(state->fragment[n]);
   state->vertex[n]   = NULL;
   state->fragment[n] = NULL;
   free(sem->textures);
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      free(sem->cbuffers[i].uniforms);
   memset(sem, 0, sizeof(*sem));
}

static bool binds(const pass_semantics_t *sem, const void *data)
{
   int i;
   for (i = 0; i < sem->texture_count; i++)
      if (sem->textures[i].texture_data == data)
         return true;
   return false;
}

/* A lent preset is only read: the text, the #pragma name, the history
 * and the feedback its passes make go to the caller's state, a later
 * pass finds an earlier one by that name, and a parameter the list
 * lacks fails the pass. */
static void check_lent_preset(void)
{
   static const enum slang_texture_semantic used[4] = {
      SLANG_TEXTURE_SEMANTIC_SOURCE,
      SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY,
      SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT,
      SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK
   };
   static struct video_shader lent, before;
   static slang_lent_t state;
   semantics_map_t map;
   pass_semantics_t sem;
   const uniform_sem_t *u;
   float mvp[16];
   float sizes[4][2][4];
   void *views[4][2];
   unsigned i;

   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   memset(views, 0, sizeof(views));
   map.uniforms[SLANG_SEMANTIC_MVP] = mvp;
   for (i = 0; i < 4; i++)
   {
      map.textures[used[i]].image        = views[i];
      map.textures[used[i]].image_stride = sizeof(views[i][0]);
      map.textures[used[i]].size         = sizes[i];
      map.textures[used[i]].size_stride  = sizeof(sizes[i][0]);
   }

   lent.passes = 2;
   strcpy(lent.pass[0].source.path, "named.slang");
   strcpy(lent.pass[1].source.path, "reader.slang");
   /* the list the main thread's parse resolves */
   for (i = 0; i < lent.passes; i++)
      slang_preprocess_parse_parameters(lent.pass[i].source.path, &lent, i);
   CHECK(lent.num_parameters == 1, "the parse did not list the parameter");
   memcpy(&before, &lent, sizeof(lent));

   CHECK(slang_process_lent(&lent, &state, 0, RARCH_SHADER_HLSL, 50,
            &map, &sem), "the lent first pass did not translate");
   CHECK(state.vertex[0] && strstr(state.vertex[0], "SV_Position")
         && state.fragment[0] && strstr(state.fragment[0], "SV_Target"),
         "the lent pass's HLSL is not in the caller's state");
   CHECK(!strcmp(state.alias[0], "First"),
         "the #pragma name is not in the caller's state");
   CHECK(state.history_size == 1,
         "the history frame is not in the caller's state");
   u = find_uniform(&sem, "STRENGTH");
   CHECK(u && u->param == &lent.parameters[0],
         "the parameter is not read from the lent list");
   free_lent_pass(&state, 0, &sem);

   CHECK(slang_process_lent(&lent, &state, 1, RARCH_SHADER_HLSL, 50,
            &map, &sem), "a later pass did not find First by its name");
   CHECK(binds(&sem, &views[2][0]) && binds(&sem, &views[3][0]),
         "First's output and feedback are not bound");
   CHECK(state.feedback[0] && !state.feedback[1],
         "the feedback read is not in the caller's state");
   free_lent_pass(&state, 1, &sem);
   CHECK(!memcmp(&lent, &before, sizeof(lent)), "a lent preset was written");

   /* the list lacks the pass's parameter */
   lent.num_parameters = 0;
   memcpy(&before, &lent, sizeof(lent));
   memset(&state, 0, sizeof(state));
   last_error[0] = '\0';
   CHECK(!slang_process_lent(&lent, &state, 0, RARCH_SHADER_HLSL, 50,
            &map, &sem), "a parameter not in the lent list was taken");
   CHECK(strstr(last_error, "not in the preset") != NULL,
         "a parameter not in the lent list failed for another reason");
   CHECK(!state.vertex[0] && !state.fragment[0], "a failed lent pass left text");
   CHECK(!memcmp(&lent, &before, sizeof(lent)),
         "a failed lent pass wrote its preset");
   free_lent_pass(&state, 0, &sem);

   /* A preset slang_process() owns takes them itself */
   CHECK(slang_process(&lent, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "an owned first pass did not translate");
   free_pass(&lent, 0, &sem);
   CHECK(slang_process(&lent, 1, RARCH_SHADER_HLSL, 50, &map, &sem),
         "an owned later pass did not translate");
   free_pass(&lent, 1, &sem);
   CHECK(lent.num_parameters == 1 && !strcmp(lent.pass[0].alias, "First")
         && lent.history_size == 1 && lent.pass[0].feedback,
         "an owned preset no longer takes what its passes make");
}

/* A lent build's simulated SourceSize is the caller's, in the pass's
 * state: the size a main chain's pass reads stays its own. */
static void check_lent_simulated_size(void)
{
   static struct video_shader owned, lent;
   static slang_lent_t state;
   semantics_map_t map;
   pass_semantics_t sem, lent_sem;
   const uniform_sem_t *u;
   const float *main_size = NULL;
   const float *v;
   float mvp[16];
   void *source_view = NULL;
   float source_size[4] = { 1024.0f, 768.0f, 1.0f / 1024.0f, 1.0f / 768.0f };

   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   memset(&lent_sem, 0, sizeof(lent_sem));
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image = &source_view;
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size  = source_size;
   map.uniforms[SLANG_SEMANTIC_MVP]                  = mvp;

   owned.passes                   = 1;
   owned.sim_source_dims          = VIDEO_SCALE_PACK(320, 240);
   owned.pass[0].use_simulated_res = true;
   strcpy(owned.pass[0].source.path, "sized.slang");
   lent                           = owned;
   lent.sim_source_dims           = VIDEO_SCALE_PACK(640, 480);

   CHECK(slang_process(&owned, 0, RARCH_SHADER_HLSL, 50, &map, &sem),
         "the main pass did not translate");
   u = find_uniform(&sem, "SourceSize");
   if (u)
      main_size = (const float*)u->data;
   CHECK(main_size && main_size[0] == 320.0f,
         "the main pass was not told its simulated size");

   CHECK(slang_process_lent(&lent, &state, 0, RARCH_SHADER_HLSL, 50,
            &map, &lent_sem), "the lent pass did not translate");
   u = find_uniform(&lent_sem, "SourceSize");
   v = u ? (const float*)u->data : NULL;
   CHECK(v && v == state.simulated_size[0] && v[0] == 640.0f
         && v[1] == 480.0f && v[3] == 1.0f / 480.0f,
         "the lent pass's simulated size is not in the caller's state");
   CHECK(main_size && main_size != v && main_size[0] == 320.0f
         && main_size[1] == 240.0f,
         "a lent build changed the main chain's simulated size");

   free_lent_pass(&state, 0, &lent_sem);
   free_pass(&owned, 0, &sem);
}

/* --- the lane ------------------------------------------------------- */

static void check_viewer_process(enum rarch_shader_type type, unsigned version)
{
   static struct video_shader shader;
   semantics_map_t map;
   pass_semantics_t sem;
   float rows[12], mvp[16], sizes[4];
   void *views[2] = { NULL, NULL };
   unsigned i, j, found = 0;
   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   memset(&shader, 0, sizeof(shader));
   shader.passes = 1;
   strcpy(shader.pass[0].source.path, "viewer-push.slang");
   map.viewer_colour = true;
   map.uniforms[SLANG_SEMANTIC_MVP] = mvp;
   for (i = 0; i < 3; i++)
      map.uniforms[SLANG_SEMANTIC_VIEWER_COLOUR0 + i] = rows + i * 4;
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image = &views[0];
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size = sizes;
   map.textures[SLANG_TEXTURE_SEMANTIC_USER].image = &views[1];
   map.textures[SLANG_TEXTURE_SEMANTIC_USER].size = sizes;
   CHECK(slang_process(&shader, 0, type, version, &map, &sem),
         "viewer source did not translate");
   if (!shader.pass[0].source.string.fragment) printf("viewer: %s\n", last_error);
   CHECK(sem.cbuffers[SLANG_CBUFFER_UBO].binding == 0
         && sem.cbuffers[SLANG_CBUFFER_PC].binding == 1,
         "reflected cbuffer slots differ from the source printer");
   CHECK(shader.pass[0].source.string.fragment
         && strstr(shader.pass[0].source.string.fragment, "rarch_sample_colour"),
         "viewer source did not normalize its samples");
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
   {
      for (j = 0; j < (unsigned)sem.cbuffers[i].uniform_count; j++)
         if (sem.cbuffers[i].uniforms[j].data == rows
               || sem.cbuffers[i].uniforms[j].data == rows + 4
               || sem.cbuffers[i].uniforms[j].data == rows + 8) found++;
      free(sem.cbuffers[i].uniforms);
   }
   CHECK(found == 3, "viewer colour rows are not bound to their owner");
   free(sem.textures);
   free(shader.pass[0].source.string.vertex);
   free(shader.pass[0].source.string.fragment);
}

static void check_viewer_colour(void)
{
   glslang_output output;
   struct slang_blob *vb = NULL, *fb = NULL;
   enum slang_rect_result result;
   glslang_output_init(&output);
   CHECK(glslang_compile_shader("stock.slang", &output), "compile viewer source");
   CHECK(slang_compile_colour("stock.slang", output.vertex, output.vertex_len,
            output.fragment, output.fragment_len, true, NULL, NULL,
            &result, &vb, &fb, NULL, NULL), "compile fused viewer stages");
   CHECK(result == SLANG_RECT_REWRITTEN && fb && fb->refl,
         "fused viewer reflection is missing");
   slang_blob_unref(vb);
   slang_blob_unref(fb);
   vb = fb = NULL;
   CHECK(slang_compile_colour("stock.slang", output.vertex, output.vertex_len,
            output.fragment, output.fragment_len, false, NULL, NULL,
            &result, &vb, &fb, NULL, NULL), "compile later viewer pass");
   CHECK(result == SLANG_RECT_UNCHANGED && !vb && !fb,
         "later pass Source must not be converted twice");
   slang_blob_unref(vb);
   slang_blob_unref(fb);
   glslang_output_free(&output);
   glslang_output_init(&output);
   CHECK(glslang_compile_shader("full-push.slang", &output), "compile full push block");
   vb = fb = NULL;
   CHECK(slang_compile_colour("full-push.slang", output.vertex, output.vertex_len,
            output.fragment, output.fragment_len, true, NULL, NULL,
            &result, &vb, &fb, NULL, NULL), "place colour uniforms outside full push block");
   CHECK(result == SLANG_RECT_REWRITTEN && !vb && fb && fb->refl
         && fb->refl->ubo.binding == 2 && fb->refl->ubo.size == 48,
         "new colour block collided with the source sampler");
   slang_blob_unref(vb);
   slang_blob_unref(fb);
   glslang_output_free(&output);
}

/* How often a pass reads the frame, which says whether a movie is read as
 * planes */
static void check_frame_reads(void)
{
   static const struct { const char *body; unsigned first, later; } at[] = {
      { "void main() { FragColor = texture(Source, uv); }", 1, 0 },
      { "void main() { FragColor = texture(Lut, uv); }", 0, 0 },
      { "void main() { FragColor = texture(Source, texture(Original, uv).xy)"
         " + texelFetch(Source, ivec2(uv), 0); }", 3, 1 },
      { "vec4 f(vec2 p) { return texture(Source, p) + texture(Original, p); }\n"
         "vec4 g(vec2 p) { return f(p) + f(p * 2.0) + f(p * 3.0); }\n"
         "void main() { FragColor = g(uv) + g(uv.yx); }", 12, 6 },
      { "vec4 f(sampler2D s, vec2 p) { return texture(s, p) + texture(s, p * 2.0); }\n"
         "void main() { FragColor = f(Source, uv); }", 2, 0 },
      { "void main() { vec4 c = texture(Source, uv);\n"
         "for (int i = 0; i < params.Count; i++) c += texture(Source, uv * float(i));\n"
         "FragColor = c + texture(Source, uv.yx); }",
         2 + SLANG_FRAME_READS_LOOP, 0 },
      { "void main() { vec4 c = vec4(0.0);\n"
         "for (int j = 0; j < params.Count; j++) { for (int i = 0; i < params.Count; i++)\n"
         "c += texture(Source, uv * float(i)); c += texture(Source, uv * float(j)); }\n"
         "FragColor = c; }",
         SLANG_FRAME_READS_LOOP * SLANG_FRAME_READS_LOOP + SLANG_FRAME_READS_LOOP, 0 }
   };
   unsigned i;
   for (i = 0; i < sizeof(at) / sizeof(at[0]); i++)
   {
      glslang_output output;
      unsigned first, later;
      glslang_output_init(&output);
      reads_body = at[i].body;
      CHECK(glslang_compile_shader("reads.slang", &output), "compile a reader");
      first = slang_stage_frame_reads(output.fragment, output.fragment_len, true);
      later = slang_stage_frame_reads(output.fragment, output.fragment_len, false);
      if (first != at[i].first || later != at[i].later)
         printf("   %s: %u and %u reads, not %u and %u\n", at[i].body, first,
               later, at[i].first, at[i].later);
      CHECK(first == at[i].first && later == at[i].later,
            "a stage's reads of the frame are miscounted");
      CHECK(!slang_stage_frame_reads(output.vertex, output.vertex_len, true),
            "a vertex stage that reads nothing has reads");
      if (output.fragment_len)
      {
         /* one cut short, at any word, is only told from its words */
         size_t n;
         for (n = 0; n < output.fragment_len; n++)
         {
            uint32_t *cut = (uint32_t*)malloc(n * sizeof(*cut) + 1);
            memcpy(cut, output.fragment, n * sizeof(*cut));
            CHECK(slang_stage_frame_reads(cut, n, true) <= SLANG_FRAME_READS_MAX,
                  "a cut module's reads");
            free(cut);
         }
      }
      glslang_output_free(&output);
   }
   CHECK(slang_stage_frame_reads(NULL, 0, true) == SLANG_FRAME_READS_MAX,
         "no module is not one without reads");
}

int main(void)
{
   static struct video_shader shader;
   semantics_map_t map;
   pass_semantics_t sem;
   float mvp[16];
   void *source_view = NULL;
   float source_size[4];
   bool ok;
   const char *vs;
   const char *ps;

   memset(&map, 0, sizeof(map));
   memset(&sem, 0, sizeof(sem));
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].image      = &source_view;
   map.textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size       = source_size;
   map.uniforms[SLANG_SEMANTIC_MVP]                       = mvp;

   shader.passes = 1;
   strcpy(shader.pass[0].source.path, "stock.slang");

   ok = slang_process(&shader, 0, RARCH_SHADER_HLSL, 50, &map, &sem);
   vs = shader.pass[0].source.string.vertex;
   ps = shader.pass[0].source.string.fragment;

   if (!ok)
      printf("   slang_process failed: %s", last_error);
   CHECK(ok, "a slang pass did not translate to HLSL");
   CHECK(vs && strstr(vs, "SV_Position"),
         "the vertex stage did not come back as HLSL");
   CHECK(ps && strstr(ps, "SV_Target"),
         "the fragment stage did not come back as HLSL");
   CHECK(ps && !strstr(ps, "#version"),
         "the fragment stage came back as GLSL");
   CHECK(sem.texture_count == 1, "the pass's Source texture was not found");

   free(shader.pass[0].source.string.vertex);
   free(shader.pass[0].source.string.fragment);
   free(sem.textures);
   {
      unsigned i;
      for (i = 0; i < SLANG_CBUFFER_MAX; i++)
         free(sem.cbuffers[i].uniforms);
   }

   check_simulated_source_size();
   check_sensors();
   check_unread_samplers();
   check_lent_preset();
   check_lent_simulated_size();
   check_viewer_colour();
   check_frame_reads();
   check_viewer_process(RARCH_SHADER_HLSL, 50);
   check_viewer_process(RARCH_SHADER_METAL, 20000);

   printf("%s slang_hlsl_backend\n", failures ? "[FAIL]" : "[pass]");
   return failures ? 1 : 0;
}
