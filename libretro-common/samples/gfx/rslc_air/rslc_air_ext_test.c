/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rslc_air_ext_test.c).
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

/* The same of an emulator's stages (RSLC_EXTENDED): each compiled for
 * Metal 2.3 and, where it reads nothing that is only that one's, 2.0, the
 * container's kind of stage, and what is refused.
 *
 *   rslc_air_ext_test             the checks
 *   rslc_air_ext_test <dir>       and writes each stage there, as a .metallib
 *                                 and as the MSL it stands for, where there is one;
 *                                 air_native.m makes pipelines of them */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx/shaders/rslc.h>
#include <streams/file_stream.h>
#include <features/features_cpu.h>

/* lrc_hash.c asks what the processor has, and can hash a file: neither
 * is wanted here, and this keeps the file layer out of the test */
uint64_t cpu_features_get(void) { return 0; }
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
   (void)path; (void)mode; (void)hints;
   return NULL;
}
int64_t filestream_read(RFILE *stream, void *data, int64_t len)
{
   (void)stream; (void)data; (void)len;
   return -1;
}
int64_t filestream_view(RFILE *stream, int64_t len, const uint8_t **ptr)
{
   (void)stream; (void)len; (void)ptr;
   return -1;
}
int filestream_close(RFILE *stream) { (void)stream; return 0; }

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; \
   fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)


#define GL "#version 450\n#extension GL_EXT_samplerless_texture_functions : enable\n"
#define BLOCK "layout(std140, binding = 0) uniform Block { ivec4 rect; vec4 scale; uint which; } u;\n"

static const struct stage
{
   const char *name;
   enum rslc_stage stage;
   bool later;            /* Metal 2.3's alone */
   const char *src;
} stages[] =
{
   /* a vertex pulled from a buffer, clip distances, and an input no one reads */
   { "pull_vs", RSLC_STAGE_VERTEX, false, GL BLOCK
      "layout(std430, binding = 1) readonly buffer Verts { uint words[]; } v;\n"
      "layout(location = 0) in vec4 unread;\n"
      "layout(location = 0) out vec3 uv;\n"
      "out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; };\n"
      "void main() {\n"
      "   uint at = uint(gl_VertexIndex) * 2u;\n"
      "   vec2 p = vec2(uintBitsToFloat(v.words[at]), uintBitsToFloat(v.words[at + 1u]));\n"
      "   gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
      "   gl_ClipDistance[0] = p.x + u.scale.x;\n"
      "   gl_ClipDistance[1] = 2.0 - p.y;\n"
      "   uv = vec3(p, 1.0);\n}\n" },
   /* the layer drawn to, one for each instance */
   { "layer_vs", RSLC_STAGE_VERTEX, false, GL BLOCK
      "layout(location = 0) out vec3 uv;\n"
      "void main() {\n"
      "   vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));\n"
      "   gl_Layer = gl_InstanceIndex;\n"
      "   gl_Position = vec4(p * 2.0 - 1.0 + u.scale.xy * float(gl_InstanceIndex), 0.0, 1.0);\n"
      "   uv = vec3(p, float(gl_Layer));\n}\n" },
   /* arrays of layers, one of them chosen as the stage runs */
   { "array_fs", RSLC_STAGE_FRAGMENT, false, GL BLOCK
      "layout(binding = 0) uniform sampler2DArray samp[4];\n"
      "layout(location = 0) in vec3 uv;\nlayout(location = 0) out vec4 colour;\n"
      "vec4 one(in sampler2DArray tex, vec3 at) {\n"
      "   return texture(tex, at) + textureLod(tex, at, 1.0) * float(textureSize(tex, 0).z); }\n"
      "void main() {\n"
      "   colour = one(samp[u.which], uv) + one(samp[2], uv)\n"
      "      + textureGrad(samp[1], uv, dFdx(uv.xy), dFdy(uv.xy))\n"
      "      + textureGather(samp[3], uv, 1) + texelFetch(samp[0], ivec3(uv * 4.0), 0);\n}\n" },
   /* a box of what was drawn, by atomic functions */
   { "box_fs", RSLC_STAGE_FRAGMENT, false, GL BLOCK
      "layout(early_fragment_tests) in;\n"
      "layout(std430, binding = 2) buffer Box { int edge[4]; uint count; float last[2]; } b;\n"
      "layout(location = 0, index = 0) out vec4 colour;\nlayout(location = 0, index = 1) out vec4 second;\n"
      "void main() {\n"
      "   ivec2 p = ivec2(gl_FragCoord.xy);\n"
      "   atomicMin(b.edge[0], p.x); atomicMax(b.edge[1], p.x);\n"
      "   atomicMin(b.edge[2], p.y); atomicMax(b.edge[3], p.y);\n"
      "   uint n = atomicAdd(b.count, 1u);\n"
      "   if (n == 0u) b.last[p.x & 1] = gl_FragCoord.y;\n"
      "   colour = gl_FrontFacing ? u.scale : vec4(1.0);\n   second = vec4(float(n & 1u));\n}\n" },
   { "samples_fs", RSLC_STAGE_FRAGMENT, false, GL
      "layout(binding = 0) uniform sampler2DMSArray tex;\n"
      "layout(location = 0) out vec4 colour;\n"
      "void main() {\n"
      "   colour = texelFetch(tex, ivec3(ivec2(gl_FragCoord.xy), gl_Layer), gl_SampleID)\n"
      "      + vec4(textureSize(tex).z);\n}\n" },
   { "fetch_fs", RSLC_STAGE_FRAGMENT, true, GL
      "layout(input_attachment_index = 0, binding = 0) uniform subpassInput before;\n"
      "layout(location = 0) out vec4 colour;\n"
      "void main() { colour = 1.0 - subpassLoad(before); if (gl_HelperInvocation) colour = vec4(0.0); }\n" },
   { "decode_cs", RSLC_STAGE_COMPUTE, false, GL BLOCK
      "layout(local_size_x = 8, local_size_y = 4) in;\n"
      "layout(binding = 9) uniform usamplerBuffer words;\n"
      "layout(binding = 8, rgba8) writeonly uniform image2DArray dst;\n"
      "shared uvec2 kept[8];\n"
      "void main() {\n"
      "   uint i = gl_LocalInvocationIndex;\n"
      "   if (i < 8u) kept[i] = texelFetch(words, int(gl_WorkGroupID.x * 8u + i)).xy;\n"
      "   memoryBarrierShared(); barrier();\n"
      "   uvec2 w = kept[gl_LocalInvocationID.x];\n"
      "   vec4 c = vec4(bitfieldExtract(w.x, int(i & 3u) * 8, 8), w.yx & 255u, 255u) / 255.0;\n"
      "   if (all(lessThan(ivec2(gl_GlobalInvocationID.xy), imageSize(dst).xy)))\n"
      "      imageStore(dst, ivec3(gl_GlobalInvocationID.xy, 0), c);\n}\n" },
   { "sum_cs", RSLC_STAGE_COMPUTE, false, GL BLOCK
      "layout(local_size_x = 8) in;\n"
      "struct Item { vec3 at; uint kind; mat2 turn; };\n"
      "layout(std430, binding = 1) readonly buffer In { Item items[]; } a;\n"
      "layout(std430, binding = 2) buffer Out { uvec4 all; uint each[]; } b;\n"
      "void main() {\n"
      "   uint i = gl_GlobalInvocationID.x;\n"
      "   Item t = a.items[i];\n"
      "   vec2 r = t.turn * t.at.xy;\n"
      "   b.each[i] = uint(r.x * 16.0 + r.y) + t.kind * gl_NumWorkGroups.x;\n"
      "   atomicAdd(b.all.x, t.kind); atomicOr(b.all.y, 1u << (i & 31u));\n"
      "   atomicMax(b.all[2], i); atomicExchange(b.all.w, 7u);\n}\n" }
};
#define STAGES (sizeof(stages) / sizeof(stages[0]))

static long live, calls, refuse = -1;
static void *t_alloc(void *ud, size_t len)
{
   void *p;
   (void)ud;
   if (calls++ == refuse || !(p = malloc(len)))
      return NULL;
   live++;
   return p;
}
static void t_free(void *ud, void *p)
{
   (void)ud;
   if (p)
      live--;
   free(p);
}

static bool compile(const char *src, enum rslc_stage stage, enum rslc_dst dst, unsigned version,
      struct rslc_opts *o, struct rslc_result *r, char *err, size_t err_len)
{
   memset(o, 0, sizeof(*o));
   memset(r, 0, sizeof(*r));
   o->alloc   = t_alloc;
   o->free_fn = t_free;
   o->dst     = dst;
   o->version = version;
   o->err     = err;
   o->err_cap = err_len;
   err[0]     = '\0';
   return rslc_compile(src, strlen(src), stage, o, r);
}

static uint32_t le(const uint8_t *p, unsigned n)
{
   uint32_t v = 0;
   while (n--)
      v = (v << 8) | p[n];
   return v;
}

static void write_file(const char *dir, const char *name, const char *ext, const void *data, size_t len)
{
   char  path[1024];
   FILE *f;
   sprintf(path, "%.900s/%s%s", dir, name, ext);
   f = fopen(path, "wb");
   CHECK(f && fwrite(data, 1, len, f) == len);
   if (f)
      fclose(f);
}


/* The kind of stage the container says there is */
static unsigned kind(const uint8_t *d)
{
   const uint8_t *p = d + le(d + 24, 4) + 8;
   while (memcmp(p, "TYPE", 4) && memcmp(p, "ENDT", 4))
      p += 6 + le(p + 4, 2);
   return p[0] == 'T' ? p[6] : 99;
}

static void test_stages(const char *dir)
{
   static const unsigned targets[4] = { RSLC_AIR_MACOS_11, RSLC_AIR_IOS_14, RSLC_AIR_MACOS, RSLC_AIR_IOS };
   size_t i, k;
   for (i = 0; i < STAGES; i++)
   {
      const struct stage *s = &stages[i];
      struct rslc_opts o;
      struct rslc_result r;
      char err[256];
      for (k = 0; k < 4; k++)
      {
         bool ok = compile(s->src, s->stage, RSLC_DST_AIR, targets[k], &o, &r, err, sizeof(err));
         if (k >= 2 && s->later)
         {
            CHECK(!ok && strstr(err, "Metal 2.3"));
            continue;
         }
         if (!ok)
         {
            fprintf(stderr, "%s: %s\n", s->name, err);
            CHECK(0);
            continue;
         }
         CHECK(!memcmp(r.spirv, "MTLB", 4) && kind((const uint8_t*)r.spirv)
               == (s->stage == RSLC_STAGE_VERTEX ? 0u : s->stage == RSLC_STAGE_FRAGMENT ? 1u : 2u));
         if (dir && !k)
            write_file(dir, s->name, ".metallib", r.spirv, r.spirv_len * 4);
         if (dir && k == 2)
         {
            char name[64];
            sprintf(name, "%s_20", s->name);
            write_file(dir, name, ".metallib", r.spirv, r.spirv_len * 4);
         }
         rslc_result_free(&r, &o);
      }
      /* the source it stands for, to be read beside it: the printer has no
       * form of some of these */
      if (dir && compile(s->src, s->stage, RSLC_DST_MSL, 20300, &o, &r, err, sizeof(err)))
      {
         write_file(dir, s->name, ".metal", r.text, r.text_len);
         rslc_result_free(&r, &o);
      }
      CHECK(live == 0);
   }
}

static void test_refusals(void)
{
   static const struct { enum rslc_stage stage; const char *src, *word; } bad[] =
   {
      { RSLC_STAGE_COMPUTE, GL "layout(local_size_x = 1) in;\n"
         "layout(std430, binding = 0) buffer B { uint x; } b;\n"
         "void main() { atomicCompSwap(b.x, 0u, 1u); }\n", "atomicCompSwap" },
      { RSLC_STAGE_FRAGMENT, GL "layout(binding = 0) uniform sampler2DArray t[2];\n"
         "layout(location = 0) out vec4 c;\nvoid main() { c = texture(t[2], vec3(0.0)); }\n", "" }
   };
   size_t i;
   for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      struct rslc_opts o;
      struct rslc_result r;
      char err[256];
      CHECK(!compile(bad[i].src, bad[i].stage, RSLC_DST_AIR, RSLC_AIR_MACOS_11, &o, &r, err, sizeof(err)));
      CHECK(err[0] && strstr(err, bad[i].word));
      CHECK(live == 0);
   }
}

static void test_memory(void)
{
   size_t i;
   for (i = 0; i < STAGES; i++)
   {
      struct rslc_opts o;
      struct rslc_result r;
      char err[256];
      long n, k;
      calls = 0;
      CHECK(compile(stages[i].src, stages[i].stage, RSLC_DST_AIR, RSLC_AIR_MACOS_11, &o, &r, err,
               sizeof(err)));
      n = calls;
      if (r.blob)
         rslc_result_free(&r, &o);
      for (k = 0; k < n; k++)
      {
         calls  = 0;
         refuse = k;
         CHECK(!compile(stages[i].src, stages[i].stage, RSLC_DST_AIR, RSLC_AIR_MACOS_11, &o, &r, err,
                  sizeof(err)));
         CHECK(live == 0 && err[0]);
      }
      refuse = -1;
   }
}

int main(int argc, char **argv)
{
   test_stages(argc == 2 ? argv[1] : NULL);
   test_refusals();
   test_memory();
   if (failures)
   {
      fprintf(stderr, "rslc_air_ext_test: %d failures\n", failures);
      return 1;
   }
   printf("rslc_air_ext_test: %u stages, refusals and allocations: all passed\n", (unsigned)STAGES);
   return 0;
}
