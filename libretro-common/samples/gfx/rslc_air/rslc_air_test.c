/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rslc_air_test.c).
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

/* rslc's AIR backend (RSLC_DST_AIR), without a Mac: the container and the
 * bitcode's outline of each stage below, the reflection against the MSL's,
 * refusals, and a compile that runs out of memory at every allocation.
 *
 *   rslc_air_test                 the checks
 *   rslc_air_test <dir>           and writes each stage there, as a
 *                                 .metallib and as the MSL it stands for;
 *                                 air_native.m draws with both on a Mac
 *   rslc_air_test --time <dir>    the stages, and passes for air_native.m
 *                                 to be timed over
 *   rslc_air_test --air <vert|frag> <in.glsl> <out.metallib> */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx/shaders/rslc.h>
#include <lrc_hash.h>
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

#define HEAD "#version 450\n" \
   "layout(std140, set = 0, binding = 0) uniform UBO { mat4 MVP; vec4 SourceSize; vec4 tint[3];" \
   " float gain; int steps; uint count; mat3 turn; } global;\n" \
   "layout(push_constant) uniform Push { vec4 OutputSize; float bend; float cut; uint frame; } params;\n"
#define FRAG HEAD \
   "layout(location = 0) in vec2 uv;\nlayout(location = 0) out vec4 colour;\n" \
   "layout(set = 0, binding = 2) uniform sampler2D Source;\n"

struct stage
{
   const char *name;
   enum rslc_stage stage;
   const char *src;
};

static const struct stage stages[] =
{
   { "stock_vs", RSLC_STAGE_VERTEX, HEAD
      "layout(location = 0) in vec4 Position;\nlayout(location = 1) in vec2 TexCoord;\n"
      "layout(location = 0) out vec2 uv;\n"
      "void main() { gl_Position = global.MVP * Position; uv = TexCoord; }\n" },
   { "stock_fs", RSLC_STAGE_FRAGMENT, FRAG
      "void main() { colour = vec4(texture(Source, uv).rgb, 1.0); }\n" },
   { "colour_fs", RSLC_STAGE_FRAGMENT, FRAG
      "const mat3 YIQ = mat3(0.299, 0.596, 0.211, 0.587, -0.274, -0.523, 0.114, -0.322, 0.312);\n"
      "vec3 grade(vec3 c, float g) { return pow(max(c, vec3(0.0)), vec3(g)); }\n"
      "void main() {\n"
      "   vec3 c = texture(Source, uv).rgb;\n"
      "   vec3 y = YIQ * c;\n"
      "   y.yz *= 1.0 + 0.25 * sin(params.bend * 6.2831853);\n"
      "   c = inverse(YIQ) * y;\n"
      "   c = grade(c, 1.0 + global.gain * 0.5) * global.tint[1].rgb;\n"
      "   c = mix(c, c * global.turn, 0.25);\n"
      "   colour = vec4(clamp(c, 0.0, 1.0), smoothstep(0.1, 0.9, uv.x));\n}\n" },
   { "flow_fs", RSLC_STAGE_FRAGMENT, FRAG
      "const float KERNEL[5] = float[](0.0625, 0.25, 0.375, 0.25, 0.0625);\n"
      "struct Tap { vec3 sum; float weight; bool seen; };\n"
      "void add(inout Tap t, vec2 at, float w) {\n"
      "   if (at.x < 0.0 || at.x > 1.0) return;\n"
      "   t.sum += textureLod(Source, at, 0.0).rgb * w; t.weight += w; t.seen = true;\n}\n"
      "void split(vec3 c, out float lo, out float hi) {\n"
      "   lo = min(c.r, min(c.g, c.b)); hi = max(c.r, max(c.g, c.b)); }\n"
      "void main() {\n"
      "   Tap t = Tap(vec3(0.0), 0.0, false);\n"
      "   float lo, hi;\n"
      "   for (int i = 0; i < 5; i++) {\n"
      "      if (i == global.steps) continue;\n"
      "      add(t, uv + vec2(float(i - 2), 0.0) * global.SourceSize.zw, KERNEL[i]);\n   }\n"
      "   vec3 c = t.seen ? t.sum / t.weight : vec3(1.0, 0.0, 1.0);\n"
      "   split(c, lo, hi);\n"
      "   switch (int(params.frame % 4u)) {\n"
      "      case 0: c.r = lo; break;\n"
      "      case 1: c.g = hi;\n"
      "      case 2: c.b = hi - lo; break;\n"
      "      default: c = c.bgr; break;\n   }\n"
      "   int n = 0; float acc = 0.0;\n"
      "   while (true) { acc += c[n % 3]; n++; if (n > 6 && acc > 0.5 || n > 12) break; }\n"
      "   do { acc *= 0.5; } while (acc > 1.0);\n"
      "   colour = vec4(c, acc);\n}\n" },
   { "texel_fs", RSLC_STAGE_FRAGMENT, FRAG
      "void main() {\n"
      "   ivec2 size = textureSize(Source, 0);\n"
      "   ivec2 at = clamp(ivec2(floor(uv * vec2(size))), ivec2(0), size - 1);\n"
      "   vec4 c = texelFetch(Source, at, 0);\n"
      "   uint bits = uint(at.x) ^ (uint(at.y) << 2u);\n"
      "   bits = (bits >> 1u) + global.count;\n"
      "   bvec3 on = greaterThan(c.rgb, vec3(params.cut));\n"
      "   c.rgb = mix(c.rgb, 1.0 - c.rgb, vec3(on) * float(bits & 1u));\n"
      "   if (any(on) && !all(on)) c.a = 0.5;\n"
      "   colour = c + textureOffset(Source, uv, ivec2(1, -1)) * 0.125;\n}\n" },
   { "edge_fs", RSLC_STAGE_FRAGMENT, FRAG
      "vec2 warp(vec2 p) { p = p * 2.0 - 1.0; p *= vec2(1.0 + dot(p.yy, p.yy) * params.bend,"
      " 1.0 + dot(p.xx, p.xx) * params.bend); return p * 0.5 + 0.5; }\n"
      "void main() {\n"
      "   vec2 p = warp(uv);\n"
      "   vec2 w = fwidth(p);\n"
      "   if (p.x < 0.02) discard;\n"
      "   float e = length(vec2(dFdx(p.x), dFdy(p.y))) * params.OutputSize.x;\n"
      "   vec3 n = normalize(vec3(p, 1.0));\n"
      "   vec3 r = reflect(n, normalize(vec3(0.2, 0.4, 1.0)));\n"
      "   colour = vec4(abs(cross(n, r)), fract(e + distance(p, w) + gl_FragCoord.x * 0.01));\n}\n" },
   { "depth_fs", RSLC_STAGE_FRAGMENT, FRAG
      "void main() {\n"
      "   int  n = int(global.count);\n"
      "   uint b = floatBitsToUint(uv.x);\n"
      "   uvec2 t = bitfieldExtract(uvec2(b, ~b), 3, n);\n"
      "   int  s = bitfieldExtract(int(b), 20, 9) + bitfieldExtract(int(b), n, 0);\n"
      "   b = bitfieldInsert(t.x, t.y, n, 4) ^ uint(s);\n"
      "   gl_FragDepth = uv.y;\n"
      "   colour = vec4(vec3(uvec3(b, b >> 8u, b >> 16u) & 255u) / 255.0, 1.0);\n}\n" }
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

/* A tag of the function list or of the public part, by its name */
static const uint8_t *tag(const uint8_t *p, const uint8_t *end, const char *name, uint32_t *len)
{
   while (p + 6 <= end && memcmp(p, "ENDT", 4))
   {
      *len = le(p + 4, 2);
      if (!memcmp(p, name, 4))
         return p + 6;
      p += 6 + *len;
   }
   return NULL;
}

static void check_container(const uint8_t *d, uint32_t size, bool fragment, bool ios)
{
   uint32_t list = le(d + 24, 4), list_len = le(d + 32, 4), pub = le(d + 40, 4), pub_len = le(d + 48, 4);
   uint32_t priv = le(d + 56, 4), priv_len = le(d + 64, 4), code = le(d + 72, 4), code_len = le(d + 80, 4);
   uint32_t len = 0;
   struct sha256_state sha;
   uint8_t digest[32];
   const uint8_t *p, *end;

   CHECK(size > 256 && !memcmp(d, "MTLB", 4) && le(d + 16, 4) == size);
   CHECK(le(d + 4, 2) == (ios ? 0x0001u : 0x8001u));
   /* the parts follow one another, and the bitcode is at a multiple of 16 */
   CHECK(list == 88 && pub == list + 4 + list_len && priv == pub + pub_len
         && code == priv + priv_len && code + code_len == size && !(code & 15) && !(code_len & 15));
   if (failures)
      return;
   CHECK(le(d + list, 4) == 1 && le(d + list + 4, 4) == list_len);
   p   = d + list + 8;
   end = d + pub;
   {
      const uint8_t *v = tag(p, end, "NAME", &len);
      CHECK(v && len == 6 && !memcmp(v, "main0", 6));
      v = tag(p, end, "TYPE", &len);
      CHECK(v && len == 1 && v[0] == (fragment ? 1 : 0));
      v = tag(p, end, "MDSZ", &len);
      CHECK(v && len == 8 && le(v, 4) == code_len);
      v = tag(p, end, "VERS", &len);
      CHECK(v && len == 8 && le(v, 2) == 2 && le(v + 4, 2) == 2);
      sha256_stream_init(&sha, 0);
      sha256_stream_update(&sha, d + code, code_len);
      sha256_stream_final(&sha, digest);
      v = tag(p, end, "HASH", &len);
      CHECK(v && len == 32 && !memcmp(v, digest, 32));
   }
   /* a vertex stage's attributes: the position at 0 and the coordinate at
    * 1, float4 and float2 */
   {
      const uint8_t *names = tag(d + pub + 4, d + priv, "VATT", &len);
      const uint8_t *types;
      CHECK(le(d + pub, 4) == pub_len - 4);
      if (fragment)
         CHECK(!names);
      else
      {
         CHECK(names && le(names, 2) == 2 && !strcmp((const char*)names + 2, "Position")
               && le(names + 11, 2) == 0x8000 && !strcmp((const char*)names + 13, "TexCoord")
               && le(names + 22, 2) == 0x8001);
         types = tag(d + pub + 4, d + priv, "VATY", &len);
         CHECK(types && len == 4 && types[2] == 6 && types[3] == 4);
      }
   }
   /* the wrapper, the bitcode's magic, and its blocks, which end where it does */
   p = d + code;
   CHECK(le(p, 4) == 0x0B17C0DE && le(p + 8, 4) == 20 && le(p + 12, 4) <= code_len - 20);
   CHECK(le(p + 20, 4) == 0xDEC04342);
   {
      uint32_t at = 24, blocks = 0, last = 20 + le(p + 12, 4);
      while (at + 8 <= last)
      {
         /* ENTER_SUBBLOCK, the block, its width, aligned: then its words */
         CHECK((le(p + at, 4) & 3) == 1);
         at += 8 + 4 * le(p + at + 4, 4);
         blocks++;
      }
      CHECK(blocks == 2 && at == last);
   }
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

static void test_stages(const char *dir)
{
   size_t i;
   for (i = 0; i < STAGES; i++)
   {
      struct rslc_opts o;
      struct rslc_result r, m, view, ios;
      char err[256];
      const struct stage *s = &stages[i];
      bool fragment = s->stage == RSLC_STAGE_FRAGMENT;
      if (!compile(s->src, s->stage, RSLC_DST_AIR, RSLC_AIR_MACOS, &o, &r, err, sizeof(err)))
      {
         fprintf(stderr, "%s: %s\n", s->name, err);
         CHECK(0);
         continue;
      }
      CHECK(r.spirv && !((size_t)r.spirv & 3));
      check_container((const uint8_t*)r.spirv, (uint32_t)r.spirv_len * 4, fragment, false);
      CHECK(compile(s->src, s->stage, RSLC_DST_AIR, RSLC_AIR_IOS, &o, &ios, err, sizeof(err)));
      check_container((const uint8_t*)ios.spirv, (uint32_t)ios.spirv_len * 4, fragment, true);

      /* the tables are the ones the source comes with */
      CHECK(compile(s->src, s->stage, RSLC_DST_MSL, 20000, &o, &m, err, sizeof(err)));
      if (m.blob)
      {
         const struct rslc_blob_hdr *a = (const struct rslc_blob_hdr*)r.blob;
         const struct rslc_blob_hdr *b = (const struct rslc_blob_hdr*)m.blob;
         CHECK(a->refl_len == b->refl_len && !memcmp(r.refl, m.refl, a->refl_len));
         if (dir)
         {
            write_file(dir, s->name, ".metallib", r.spirv, r.spirv_len * 4);
            write_file(dir, s->name, ".metal", m.text, m.text_len);
         }
         rslc_result_free(&m, &o);
      }
      /* and a blob that was kept opens again */
      CHECK(rslc_blob_open(r.blob, r.blob_len, &view) && view.spirv == r.spirv
            && view.spirv_len == r.spirv_len && !view.text);
      rslc_result_free(&r, &o);
      if (ios.blob)
         rslc_result_free(&ios, &o);
      CHECK(live == 0);
   }
}

/* What it has no form of is said to be so, and named */
static void test_refusals(void)
{
   static const struct { const char *src, *word; } bad[] =
   {
      { FRAG "void main() { int e; colour = vec4(frexp(uv.x, e)); }\n", "frexp" },
      { FRAG "void main() { colour = textureProjLod(Source, vec3(uv, 1.0), 0.0); }\n",
         "textureProjLod" }
   };
   size_t i;
   for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      struct rslc_opts o;
      struct rslc_result r;
      char err[256];
      CHECK(!compile(bad[i].src, RSLC_STAGE_FRAGMENT, RSLC_DST_AIR, 0, &o, &r, err, sizeof(err)));
      if (!strstr(err, "air: ") || !strstr(err, bad[i].word))
      {
         fprintf(stderr, "refusal %u: \"%s\"\n", (unsigned)i, err);
         CHECK(0);
      }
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
      CHECK(compile(stages[i].src, stages[i].stage, RSLC_DST_AIR, 0, &o, &r, err, sizeof(err)));
      n = calls;
      if (r.blob)
         rslc_result_free(&r, &o);
      for (k = 0; k < n; k++)
      {
         calls  = 0;
         refuse = k;
         CHECK(!compile(stages[i].src, stages[i].stage, RSLC_DST_AIR, 0, &o, &r, err, sizeof(err)));
         CHECK(live == 0 && err[0]);
      }
      refuse = -1;
   }
}

static int one_file(const char *stage, const char *in, const char *out)
{
   struct rslc_opts o;
   struct rslc_result r;
   char   err[256];
   char  *src;
   long   n;
   FILE  *f = fopen(in, "rb");
   if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)
         || !(src = (char*)malloc((size_t)n + 1)) || fread(src, 1, (size_t)n, f) != (size_t)n)
   {
      fprintf(stderr, "cannot read %s\n", in);
      return 1;
   }
   fclose(f);
   src[n] = '\0';
   if (!compile(src, !strcmp(stage, "vert") ? RSLC_STAGE_VERTEX : RSLC_STAGE_FRAGMENT, RSLC_DST_AIR,
            RSLC_AIR_MACOS, &o, &r, err, sizeof(err)))
   {
      fprintf(stderr, "%s: %s\n", in, err);
      free(src);
      return 1;
   }
   f = fopen(out, "wb");
   if (!f || fwrite(r.spirv, 4, r.spirv_len, f) != r.spirv_len)
      failures++;
   if (f)
      fclose(f);
   rslc_result_free(&r, &o);
   free(src);
   return failures != 0;
}

/* A pass's fragment stage for the clock, both ways: @i makes each a
 * stage of its own, as Metal keeps what it has compiled. @steps is its
 * length; a filter's is a hundred lines or so. */
static void time_stage(const char *dir, unsigned i, unsigned steps)
{
   static const enum rslc_dst dst[2] = { RSLC_DST_MSL, RSLC_DST_AIR };
   static const char *const ext[2]   = { "metal", "metallib" };
   char  *src = (char*)malloc(4096 + steps * 200);
   char   path[1024], err[256];
   size_t n;
   unsigned k;
   if (!src)
   {
      failures++;
      return;
   }
   n = (size_t)sprintf(src, FRAG "void main() {\n   vec3 c = vec3(0.%u);\n   vec2 p;\n", 1000 + i);
   for (k = 0; k < steps; k++)
      n += (size_t)sprintf(src + n,
            "   p = uv + vec2(%u.5, %u.25) * global.SourceSize.zw * sin(c.%c + params.bend);\n"
            "   c = mix(c, pow(abs(texture(Source, p).%s), vec3(1.%u)), 0.%u);\n",
            k % 7, k % 5, "rgb"[k % 3], k & 1 ? "rgb" : "bgr", k + 1, k % 8 + 1);
   sprintf(src + n, "   colour = vec4(c, 1.0);\n}\n");
   for (k = 0; k < 2; k++)
   {
      struct rslc_opts   o;
      struct rslc_result r;
      FILE *f;
      if (!compile(src, RSLC_STAGE_FRAGMENT, dst[k], k ? RSLC_AIR_MACOS : 20000, &o, &r, err, sizeof(err)))
      {
         fprintf(stderr, "%u steps: %s\n", steps, err);
         failures++;
         continue;
      }
      sprintf(path, "%.900s/time_%u_%u.%s", dir, steps, i, ext[k]);
      f = fopen(path, "wb");
      if (!f || (k ? fwrite(r.spirv, 4, r.spirv_len, f) != r.spirv_len
                   : fwrite(r.text, 1, r.text_len, f) != r.text_len))
         failures++;
      if (f)
         fclose(f);
      rslc_result_free(&r, &o);
   }
   free(src);
}

int main(int argc, char **argv)
{
   if (argc == 3 && !strcmp(argv[1], "--time"))
   {
      unsigned i;
      test_stages(argv[2]);
      for (i = 0; i < 16; i++)
      {
         time_stage(argv[2], i, 2);
         time_stage(argv[2], i, 50);
      }
      return failures != 0;
   }
   if (argc == 5 && !strcmp(argv[1], "--air"))
      return one_file(argv[2], argv[3], argv[4]);
   test_stages(argc == 2 ? argv[1] : NULL);
   test_refusals();
   test_memory();
   if (failures)
   {
      fprintf(stderr, "rslc_air_test: %d failures\n", failures);
      return 1;
   }
   printf("rslc_air_test: %u stages, refusals and allocations: all passed\n", (unsigned)STAGES);
   return 0;
}
