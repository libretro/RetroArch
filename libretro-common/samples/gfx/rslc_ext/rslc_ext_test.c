/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rslc_ext_test.c).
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

/* rslc RSLC_EXTENDED test: the sampler types and builtins only an
 * emulator's own shaders use.  Each stage goes to every destination;
 * the SPIR-V is written under the directory given, for spirv-val. */

#include <stdio.h>
#include <string.h>

#include <gfx/shaders/rslc.h>

static int fails;

/* Whether an operand from @p (before @end) or those it is indexed by is
 * negated; @p moved past it */
static int dx_operand_negated(const uint32_t **p, const uint32_t *end)
{
   uint32_t tok, dims, d;
   int neg = 0;
   if (*p >= end)
      return 0;
   tok = *(*p)++;
   if (tok & 0x80000000u)
   {
      /* the extended operand token: a modifier (type 1), negate 1 or 3 */
      if (*p < end && (**p & 0x3fu) == 1u && (((**p >> 6) & 0xffu) & 1u))
         neg = 1;
      (*p)++;
   }
   if (((tok >> 12) & 0xffu) == 4u)    /* an immediate: one or four words */
   {
      *p += (tok & 3u) == 1u ? 1 : 4;
      return neg;
   }
   dims = (tok >> 20) & 3u;
   for (d = 0; d < dims; d++)
   {
      const uint32_t rep = (tok >> (22 + 3 * d)) & 7u;
      if (rep == 0u || rep == 3u)
         (*p)++;
      else if (rep == 1u || rep == 4u)
         *p += 2;
      if (rep >= 2u)
         neg |= dx_operand_negated(p, end);
   }
   return neg;
}

/* Whether an instruction's sources (its operands after the first) from
 * @p, past its opcode token, to @end are negated */
static int dx_negates(const uint32_t *p, const uint32_t *end)
{
   int neg = 0, first = 1;
   while (p < end)
   {
      const int n = dx_operand_negated(&p, end);
      if (!first)
         neg |= n;
      first = 0;
   }
   return neg;
}

#define CHECK(cond) do { \
   if (!(cond)) { \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      fails++; \
   } \
} while (0)

static const char fs_samplers[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform sampler2DArray samp;\n"
   "layout(set = 0, binding = 1) uniform usamplerBuffer texels;\n"
   "layout(set = 0, binding = 2) uniform sampler2DMSArray ms;\n"
   "layout(set = 0, binding = 3) uniform isampler2DArray isamp;\n"
   "layout(location = 0) in vec3 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   ivec3 sz  = textureSize(samp, 0);\n"
   "   int   n   = textureSize(texels);\n"
   "   ivec3 msz = textureSize(ms);\n"
   "   uvec4 t   = texelFetch(texels, n - 1);\n"
   "   ivec4 i   = texelFetch(isamp, ivec3(0), 0);\n"
   "   vec4  a   = texture(samp, uv) + textureLod(samp, uv, 1.0) + texture(samp, uv, 0.5);\n"
   "   vec4  b   = texelFetch(samp, ivec3(sz.xy - 1, 0), 0)\n"
   "             + texelFetch(ms, ivec3(msz.xy - 1, 0), 3);\n"
   "   col = a + b + vec4(t) + vec4(i) + vec4(float(n));\n"
   "}\n";

static const char fs_sample_id[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform sampler2DMSArray ms;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = texelFetch(ms, ivec3(ivec2(gl_FragCoord.xy), 0), gl_SampleID);\n"
   "}\n";

/* Not a sample-rate stage: gl_SampleID is declared but never read. */
static const char fs_plain[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform sampler2DArray samp;\n"
   "layout(location = 0) in vec3 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = texture(samp, uv);\n"
   "}\n";

/* More than one uniform block, at their own sets and bindings. */
static const char fs_blocks[] =
   "#version 450\n"
   "layout(std140, set = 0, binding = 0) uniform PSBlock { vec4 color; ivec4 konst[4]; };\n"
   "layout(std140, set = 0, binding = 1) uniform VSBlock { vec4 light; mat4 proj; } vs;\n"
   "layout(std140, set = 0, binding = 2) uniform GSBlock { vec4 stereo; };\n"
   "layout(push_constant) uniform Push { vec4 scale; } push;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = color * vs.light + vec4(konst[1]) + stereo * push.scale + vs.proj[0];\n"
   "}\n";

/* A sampler array, indexed by constants and by a uniform. */
static const char fs_sampler_array[] =
   "#version 450\n"
   "layout(set = 1, binding = 0) uniform sampler2DArray samp[8];\n"
   "layout(std140, set = 0, binding = 0) uniform PSBlock { ivec4 sel; };\n"
   "layout(location = 0) in vec3 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "vec4 fetch(int i) { return texture(samp[i], uv); }\n"
   "void main()\n"
   "{\n"
   "   col = texture(samp[2], uv) + fetch(sel.x) + texelFetch(samp[sel.y], ivec3(0), 0);\n"
   "   col.x += float(textureSize(samp[1], 0).x);\n"
   "}\n";

/* A depth that is no more than the rasterizer's. */
static const char fs_depth_less[] =
   "#version 450\n"
   "layout(depth_less) out float gl_FragDepth;\n"
   "layout(location = 0) in vec2 v_uv;\n"
   "layout(location = 0) out vec4 o_col;\n"
   "void main()\n"
   "{\n"
   "   gl_FragDepth = gl_FragCoord.z * v_uv.x;\n"
   "   o_col = vec4(v_uv, 0.0, 1.0);\n"
   "}\n";

/* Dual-source blending and early depth. */
static const char fs_dual_source[] =
   "#version 450\n"
   "layout(early_fragment_tests) in;\n"
   "layout(location = 0) in vec4 c;\n"
   "layout(location = 0, index = 0) out vec4 ocol0;\n"
   "layout(location = 0, index = 1) out vec4 ocol1;\n"
   "void main()\n"
   "{\n"
   "   ocol0 = c;\n"
   "   ocol1 = c.aaaa;\n"
   "}\n";

/* Clip distances, sized by the elements written; a cull distance unused. */
static const char vs_clip[] =
   "#version 450\n"
   "layout(location = 0) in vec4 pos;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   gl_Position = pos;\n"
   "   gl_ClipDistance[0] = pos.z;\n"
   "   gl_ClipDistance[1] = -pos.z;\n"
   "   col = pos;\n"
   "}\n";

/* An element past the guaranteed eight. */
static const char vs_clip_bad[] =
   "#version 450\n"
   "void main()\n"
   "{\n"
   "   gl_Position = vec4(0.0);\n"
   "   gl_ClipDistance[8] = 1.0;\n"
   "}\n";

/* An in / out block from the vertex stage to the fragment stage. */
static const char vs_ioblock[] =
   "#version 450\n"
   "layout(location = 0) in vec4 pos;\n"
   "layout(location = 0) out VertexData {\n"
   "   centroid vec4 pos;\n"
   "   centroid vec4 colors_0;\n"
   "   vec3 tex0;\n"
   "   float clipDist0;\n"
   "} vs;\n"
   "void main()\n"
   "{\n"
   "   vs.pos = pos;\n"
   "   vs.colors_0 = pos.zyxw;\n"
   "   vs.tex0 = pos.xyz;\n"
   "   vs.clipDist0 = pos.w;\n"
   "   gl_Position = pos;\n"
   "}\n";

static const char fs_ioblock[] =
   "#version 450\n"
   "layout(location = 0) in VertexData {\n"
   "   centroid vec4 pos;\n"
   "   centroid vec4 colors_0;\n"
   "   vec3 tex0;\n"
   "   float clipDist0;\n"
   "} ps;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = ps.colors_0 + vec4(ps.tex0, ps.clipDist0);\n"
   "}\n";

/* The varyings of a pass drawn a sample at a time, in a block and out of
 * one, in each stage that has them. */
static const char vs_per_sample[] =
   "#version 450\n"
   "layout(location = 0) in vec4 pos;\n"
   "layout(location = 0) out VertexData {\n"
   "   sample vec4 colors_0;\n"
   "   vec3 tex0;\n"
   "} vs;\n"
   "layout(location = 2) sample out vec2 uv;\n"
   "void main()\n"
   "{\n"
   "   vs.colors_0 = pos.zyxw;\n"
   "   vs.tex0 = pos.xyz;\n"
   "   uv = pos.xy;\n"
   "   gl_Position = pos;\n"
   "}\n";

static const char gs_per_sample[] =
   "#version 450\n"
   "layout(triangles) in;\n"
   "layout(triangle_strip, max_vertices = 3) out;\n"
   "layout(location = 0) in VertexData {\n"
   "   sample vec4 colors_0;\n"
   "} vs[3];\n"
   "layout(location = 0) out VertexData {\n"
   "   sample vec4 colors_0;\n"
   "} ps;\n"
   "void main()\n"
   "{\n"
   "   for (int i = 0; i < 3; i++)\n"
   "   {\n"
   "      gl_Position = gl_in[i].gl_Position;\n"
   "      ps.colors_0 = vs[i].colors_0;\n"
   "      EmitVertex();\n"
   "   }\n"
   "   EndPrimitive();\n"
   "}\n";

static const char fs_per_sample_block[] =
   "#version 450\n"
   "layout(location = 0) in VertexData {\n"
   "   sample vec4 colors_0;\n"
   "   vec3 tex0;\n"
   "} ps;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = ps.colors_0 + vec4(ps.tex0, 1.0);\n"
   "}\n";

static const char fs_per_sample[] =
   "#version 450\n"
   "layout(location = 2) sample in vec2 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = vec4(uv, 0.0, 1.0);\n"
   "}\n";

/* A wide-line geometry stage, as parallel-gamecubewii generates one:
 * a line in, a quad out, through in / out blocks. */
static const char gs_wide_line[] =
   "#version 450\n"
   "layout(lines, invocations = 1) in;\n"
   "layout(triangle_strip, max_vertices = 4) out;\n"
   "layout(std140, set = 0, binding = 3) uniform GSBlock { vec4 lineptparams; vec4 texOffset; ivec4 texoffsetflags; uint vpw; };\n"
   "struct VS_OUTPUT { vec4 pos; vec4 colors_0; vec3 tex0; float clipDist0; float clipDist1; };\n"
   "layout(location = 0) in VertexData {\n"
   "   centroid vec4 pos;\n"
   "   centroid vec4 colors_0;\n"
   "   centroid vec3 tex0;\n"
   "   centroid float clipDist0;\n"
   "   centroid float clipDist1;\n"
   "} vs[2];\n"
   "layout(location = 0) out VertexData {\n"
   "   centroid vec4 pos;\n"
   "   centroid vec4 colors_0;\n"
   "   centroid vec3 tex0;\n"
   "   centroid float clipDist0;\n"
   "   centroid float clipDist1;\n"
   "} ps;\n"
   "void emit(VS_OUTPUT v)\n"
   "{\n"
   "   gl_Position = vec4(v.pos.x, -v.pos.y, v.pos.z, v.pos.w);\n"
   "   gl_ClipDistance[0] = v.clipDist0;\n"
   "   gl_ClipDistance[1] = v.clipDist1;\n"
   "   ps.pos = v.pos; ps.colors_0 = v.colors_0; ps.tex0 = v.tex0;\n"
   "   ps.clipDist0 = v.clipDist0; ps.clipDist1 = v.clipDist1;\n"
   "   gl_Layer = gl_InvocationID;\n"
   "   EmitVertex();\n"
   "}\n"
   "void main()\n"
   "{\n"
   "   VS_OUTPUT start, end;\n"
   "   int i;\n"
   "   start.pos = vs[0].pos; start.colors_0 = vs[0].colors_0; start.tex0 = vs[0].tex0;\n"
   "   start.clipDist0 = vs[0].clipDist0; start.clipDist1 = vs[0].clipDist1;\n"
   "   end.pos = vs[1].pos; end.colors_0 = vs[1].colors_0; end.tex0 = vs[1].tex0;\n"
   "   end.clipDist0 = vs[1].clipDist0; end.clipDist1 = vs[1].clipDist1;\n"
   "   vec2 offset = vec2(lineptparams.w / lineptparams.x, 0.0);\n"
   "   for (i = 0; i < 2; ++i)\n"
   "   {\n"
   "      VS_OUTPUT f = i == 0 ? start : end;\n"
   "      VS_OUTPUT l = f, r = f;\n"
   "      l.pos.xy -= offset * l.pos.w;\n"
   "      r.pos.xy += offset * r.pos.w;\n"
   "      if (texoffsetflags.z != 0)\n"
   "         r.tex0.x += 1.0 / float(texoffsetflags.z);\n"
   "      emit(l);\n"
   "      emit(r);\n"
   "   }\n"
   "   EndPrimitive();\n"
   "}\n";

/* The screen-quad vertex stage parallel-gamecubewii shares between its
 * utility passes: an unnamed out block, its member named on its own. */
static const char vs_unnamed[] =
   "#version 450\n"
   "layout(location = 0) out VertexData {\n"
   "   vec3 v_tex0;\n"
   "};\n"
   "void main()\n"
   "{\n"
   "   v_tex0 = vec3(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2), 0.0);\n"
   "   gl_Position = vec4(v_tex0.xy * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);\n"
   "}\n";

/* Its layered pass-through geometry stage: the input instance sized by
 * the input primitive, the position and clip distances read from gl_in. */
/* A geometry stage that reads its primitive's id (Cemu's streamout
 * places a primitive's vertices by it): Direct3D's vPrim */
static const char gs_primitive[] =
   "#version 450\n"
   "layout(triangles) in;\n"
   "layout(triangle_strip, max_vertices = 3) out;\n"
   "layout(location = 0) out vec4 v_out;\n"
   "void main()\n"
   "{\n"
   "   int v;\n"
   "   int base = gl_PrimitiveIDIn * 3;\n"
   "   for (v = 0; v < 3; v++)\n"
   "   {\n"
   "      gl_Position = gl_in[v].gl_Position;\n"
   "      v_out = vec4(float(base + v), float(gl_PrimitiveIDIn), 0.0, 1.0);\n"
   "      EmitVertex();\n"
   "   }\n"
   "   EndPrimitive();\n"
   "}\n";

static const char gs_passthrough[] =
   "#version 450\n"
   "layout(triangles) in;\n"
   "layout(triangle_strip, max_vertices = 6) out;\n"
   "layout(location = 0) in VertexData { vec3 v_tex0; } v_in[];\n"
   "layout(location = 0) out VertexData { vec3 v_tex0; } v_out;\n"
   "void main()\n"
   "{\n"
   "   int j, v;\n"
   "   for (j = 0; j < 2; j++)\n"
   "   {\n"
   "      for (v = 0; v < 3; v++)\n"
   "      {\n"
   "         gl_Layer = j;\n"
   "         gl_Position = gl_in[v].gl_Position;\n"
   "         gl_ClipDistance[0] = gl_in[v].gl_ClipDistance[0];\n"
   "         gl_ClipDistance[1] = gl_in[v].gl_ClipDistance[1];\n"
   "         v_out.v_tex0 = vec3(v_in[v].v_tex0.xy, float(j));\n"
   "         EmitVertex();\n"
   "      }\n"
   "      EndPrimitive();\n"
   "   }\n"
   "}\n";

/* A layered pass's pixel stage: the layer the geometry stage chose,
 * read through gl_Layer, picks the array slice. */
static const char fs_layer[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform sampler2DArray samp0;\n"
   "layout(location = 0) in vec3 v_tex0;\n"
   "layout(location = 0) out vec4 ocol0;\n"
   "void main()\n"
   "{\n"
   "   int layer = gl_Layer;\n"
   "   ocol0 = texture(samp0, vec3(v_tex0.xy, float(layer))) + vec4(gl_FragCoord.x * 0.0);\n"
   "}\n";

/* Calls with early returns, one from inside a loop, and an indexed
 * parameter: Direct3D bytecode expands each call where it is made. */
static const char fs_inline[] =
   "#version 450\n"
   "layout(location = 0) in vec4 c;\n"
   "layout(location = 0) out vec4 o;\n"
   "float find(vec4 v, float t)\n"
   "{\n"
   "   for (int i = 0; i < 4; i++)\n"
   "   {\n"
   "      if (v[i] > t)\n"
   "         return float(i);\n"
   "   }\n"
   "   return -1.0;\n"
   "}\n"
   "float pick(float x)\n"
   "{\n"
   "   if (x < 0.0)\n"
   "      return 0.0;\n"
   "   return x * 2.0;\n"
   "}\n"
   "void main()\n"
   "{\n"
   "   o = vec4(find(c, 0.5), pick(c.x), find(c, pick(c.y)), 1.0);\n"
   "}\n";

/* A vertex stage writing it, one instance a layer, and reading it back. */
static const char vs_layer[] =
   "#version 450\n"
   "layout(location = 0) in vec4 rawpos;\n"
   "layout(location = 0) flat out int layer;\n"
   "void main()\n"
   "{\n"
   "   gl_Layer = gl_InstanceIndex;\n"
   "   gl_Position = rawpos + vec4(float(gl_Layer), 0.0, 0.0, 0.0);\n"
   "   layer = gl_Layer;\n"
   "}\n";

/* What a pixel stage may not do with it. */
static const char fs_layer_write[] =
   "#version 450\n"
   "layout(location = 0) out vec4 ocol0;\n"
   "void main() { gl_Layer = 1; ocol0 = vec4(1.0); }\n";

/* A uniform block holding bools, as the ubershaders' does, and a depth
 * write: SPIR-V holds the bools as uint and declares DepthReplacing. */
static const char fs_bool_depth[] =
   "#version 450\n"
   "layout(std140, set = 0, binding = 0) uniform PSBlock { bool enabled; bvec2 flags; vec4 color; };\n"
   "layout(location = 0) in vec3 v_tex0;\n"
   "layout(location = 0) out vec4 ocol0;\n"
   "void main()\n"
   "{\n"
   "   ocol0 = enabled && flags.y ? color : vec4(v_tex0, 1.0);\n"
   "   gl_FragDepth = flags.x ? 0.5 : v_tex0.z;\n"
   "}\n";

/* The other sampler shapes and the shadow samplers, as a Wii U
 * emulator's shaders read them: every texture function on each */
static const char fs_shapes[] =
   "#version 450\n"
   "layout(set = 1, binding = 0) uniform sampler1D s1;\n"
   "layout(set = 1, binding = 1) uniform sampler3D s3;\n"
   "layout(set = 1, binding = 2) uniform samplerCube sc;\n"
   "layout(set = 1, binding = 3) uniform samplerCubeArray sca;\n"
   "layout(set = 1, binding = 4) uniform usampler1D u1;\n"
   "layout(set = 1, binding = 5) uniform sampler2DArray sa;\n"
   "layout(location = 0) in vec4 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   int  w  = textureSize(s1, 0) + textureQueryLevels(s1) + textureQueryLevels(sa);\n"
   "   ivec3 d = textureSize(s3, 1) + textureSize(sca, 0);\n"
   "   ivec2 c = textureSize(sc, 0);\n"
   "   vec4 a  = texture(s1, uv.x) + texture(s1, uv.x, 0.5) + textureLod(s1, uv.x, 1.0)\n"
   "           + textureOffset(s1, uv.x, 1) + textureLodOffset(s1, uv.x, 0.0, -1)\n"
   "           + textureGrad(s1, uv.x, 0.1, 0.2) + texelFetch(s1, w - 1, 0);\n"
   "   vec4 b  = texture(s3, uv.xyz) + textureLod(s3, uv.xyz, 2.0) + textureOffset(s3, uv.xyz, ivec3(1, 0, -1))\n"
   "           + textureGrad(s3, uv.xyz, vec3(0.1), vec3(0.2)) + texelFetch(s3, d - 1, 0);\n"
   "   vec4 e  = texture(sc, uv.xyz) + textureLod(sc, uv.xyz, 1.0) + textureGather(sc, uv.xyz, 2)\n"
   "           + texture(sca, uv) + textureLod(sca, uv, 0.5) + textureGather(sca, uv)\n"
   "           + textureGrad(sca, uv, vec3(0.1), vec3(0.2));\n"
   "   vec4 f  = textureOffset(sa, uv.xyz, ivec2(1, 1)) + textureLodOffset(sa, uv.xyz, 1.0, ivec2(-1, 0))\n"
   "           + textureGrad(sa, uv.xyz, vec2(0.1), vec2(0.2)) + textureGather(sa, uv.xyz, 1);\n"
   "   vec2 l  = textureQueryLod(s1, uv.x) + textureQueryLod(s3, uv.xyz) + textureQueryLod(sa, uv.xy);\n"
   "   uvec4 u = texture(u1, uv.x) + texelFetch(u1, 0, 0);\n"
   "   col = a + b + e + f + vec4(u) + vec4(l, float(c.x), float(w + d.z));\n"
   "}\n";

/* The same shapes as Direct3D has them: an integer texture is loaded,
 * not sampled. */
static const char fs_shapes_d3d[] =
   "#version 450\n"
   "layout(set = 1, binding = 0) uniform sampler1D s1;\n"
   "layout(set = 1, binding = 1) uniform sampler3D s3;\n"
   "layout(set = 1, binding = 2) uniform samplerCube sc;\n"
   "layout(set = 1, binding = 3) uniform samplerCubeArray sca;\n"
   "layout(set = 1, binding = 4) uniform usampler1D u1;\n"
   "layout(set = 1, binding = 5) uniform sampler2DArray sa;\n"
   "layout(location = 0) in vec4 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   int  w  = textureSize(s1, 0) + textureQueryLevels(s1) + textureQueryLevels(sa);\n"
   "   ivec3 d = textureSize(s3, 1) + textureSize(sca, 0);\n"
   "   ivec2 c = textureSize(sc, 0);\n"
   "   vec4 a  = texture(s1, uv.x) + texture(s1, uv.x, 0.5) + textureLod(s1, uv.x, 1.0)\n"
   "           + textureOffset(s1, uv.x, 1) + textureLodOffset(s1, uv.x, 0.0, -1)\n"
   "           + textureGrad(s1, uv.x, 0.1, 0.2) + texelFetch(s1, w - 1, 0);\n"
   "   vec4 b  = texture(s3, uv.xyz) + textureLod(s3, uv.xyz, 2.0) + textureOffset(s3, uv.xyz, ivec3(1, 0, -1))\n"
   "           + textureGrad(s3, uv.xyz, vec3(0.1), vec3(0.2)) + texelFetch(s3, d - 1, 0);\n"
   "   vec4 e  = texture(sc, uv.xyz) + textureLod(sc, uv.xyz, 1.0) + textureGather(sc, uv.xyz, 2)\n"
   "           + texture(sca, uv) + textureLod(sca, uv, 0.5) + textureGather(sca, uv)\n"
   "           + textureGrad(sca, uv, vec3(0.1), vec3(0.2));\n"
   "   vec4 f  = textureOffset(sa, uv.xyz, ivec2(1, 1)) + textureLodOffset(sa, uv.xyz, 1.0, ivec2(-1, 0))\n"
   "           + textureGrad(sa, uv.xyz, vec2(0.1), vec2(0.2)) + textureGather(sa, uv.xyz, 1);\n"
   "   vec2 l  = textureQueryLod(s1, uv.x) + textureQueryLod(s3, uv.xyz) + textureQueryLod(sa, uv.xy);\n"
   "   uvec4 u = texelFetch(u1, 1, 0) + texelFetch(u1, 0, 0);\n"
   "   col = a + b + e + f + vec4(u) + vec4(l, float(c.x), float(w + d.z));\n"
   "}\n";

static const char fs_shadow[] =
   "#version 450\n"
   "layout(set = 1, binding = 0) uniform sampler1DShadow h1;\n"
   "layout(set = 1, binding = 1) uniform sampler2DShadow h2;\n"
   "layout(set = 1, binding = 2) uniform sampler2DArrayShadow ha;\n"
   "layout(set = 1, binding = 3) uniform samplerCubeShadow hc;\n"
   "layout(set = 1, binding = 4) uniform samplerCubeArrayShadow hr;\n"
   "layout(location = 0) in vec4 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   float a = texture(h1, uv.xyz) + textureLod(h1, uv.xyz, 1.0) + textureOffset(h1, uv.xyz, 1)\n"
   "           + textureGrad(h1, uv.xyz, 0.1, 0.2);\n"
   "   float b = texture(h2, uv.xyz) + texture(h2, uv.xyz, 0.5) + textureLod(h2, uv.xyz, 0.0)\n"
   "           + textureOffset(h2, uv.xyz, ivec2(1, -1)) + textureLodOffset(h2, uv.xyz, 0.0, ivec2(1, 0))\n"
   "           + textureGrad(h2, uv.xyz, vec2(0.1), vec2(0.2));\n"
   "   float c = texture(ha, uv) + textureOffset(ha, uv, ivec2(0, 1)) + textureGrad(ha, uv, vec2(0.1), vec2(0.2));\n"
   "   float d = texture(hc, uv) + texture(hr, uv, 0.5);\n"
   "   vec4  g = textureGather(h2, uv.xy, uv.z) + textureGather(ha, uv.xyz, uv.w) + textureGather(hr, uv, 0.5);\n"
   "   ivec3 s = textureSize(hr, 0) + ivec3(textureSize(h2, 0), textureSize(h1, 0));\n"
   "   col = vec4(a, b, c, d) + g + vec4(s, 0.0);\n"
   "}\n";

/* The compared lookups Direct3D bytecode has a form of: the implicit
 * level, a constant level zero, a constant offset; one reference per
 * lookup, the coordinate's last component */
static const char fs_shadow_dx[] =
   "#version 450\n"
   "layout(set = 1, binding = 0) uniform sampler1DShadow h1;\n"
   "layout(set = 1, binding = 1) uniform sampler2DShadow h2;\n"
   "layout(set = 1, binding = 2) uniform sampler2DArrayShadow ha;\n"
   "layout(set = 1, binding = 3) uniform samplerCubeShadow hc;\n"
   "layout(location = 0) in vec4 uv;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   float a = texture(h1, uv.xyz) + textureOffset(h1, uv.xyz, 1);\n"
   "   float b = texture(h2, uv.xyz) + textureLod(h2, uv.xyz, 0.0)\n"
   "           + textureOffset(h2, uv.xyz, ivec2(1, -1)) + textureLodOffset(h2, uv.xyz, 0.0, ivec2(1, 0));\n"
   "   float c = texture(ha, uv) + textureOffset(ha, uv, ivec2(0, 1));\n"
   "   float d = texture(hc, uv);\n"
   "   ivec3 s = ivec3(textureSize(h2, 0), textureSize(h1, 0));\n"
   "   col = vec4(a, b, c, d) + vec4(s, 0.0);\n"
   "}\n";

/* texels of a texture of each number of dimensions, at a level that is not
 * zero: Direct3D reads the level from the address's last component whatever
 * comes before it */
static const char *const fs_fetch_level =
   "#version 450\n"
   "layout(set=1, binding=0) uniform sampler1D f1;\n"
   "layout(set=1, binding=1) uniform sampler2D f2;\n"
   "layout(set=1, binding=2) uniform sampler2DArray f2a;\n"
   "layout(set=1, binding=3) uniform sampler3D f3;\n"
   "layout(location=0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   ivec3 at = ivec3(gl_FragCoord.xyx);\n"
   "   col = texelFetch(f1, at.x, 1) + texelFetch(f2, at.xy, 2)\n"
   "       + texelFetch(f2a, at, 1) + texelFetch(f3, at, 2);\n"
   "}\n";

/* signed quotients and remainders of a negative dividend: Direct3D has
 * them of unsigned integers alone, so the sign is put back, by ineg (a
 * movc's negate is a float's, which flips the sign bit alone) */
static const char *const fs_sdiv =
   "#version 450\n"
   "layout(location=0) flat in ivec2 v;\n"
   "layout(location=0) out ivec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = ivec4(v.x / v.y, v.x % v.y, (v.x % 8 + 8) % 8, -v.x / 3);\n"
   "}\n";

/* What a renderer's generated stages ask of Direct3D bytecode beyond
 * the samplers: the signed packs, a multisampled texture's count, and an
 * input array indexed with a value */
static const char fs_dx_more[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform sampler2DMS tex;\n"
   "layout(push_constant) uniform push { uint which; };\n"
   "layout(location = 0) in vec4 in_regs[4];\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   vec4 r1 = in_regs[which] + in_regs[1];\n"
   "   vec4 a  = vec4(uintBitsToFloat(packSnorm4x8(r1))) + unpackSnorm4x8(floatBitsToUint(r1.x));\n"
   "   vec2 b  = unpackSnorm2x16(packSnorm2x16(r1.xy));\n"
   "   col = a + vec4(b, float(textureSamples(tex)), 1.0);\n"
   "}\n";

/* Six clip distances, in two registers, and a position made invariant
 * after its declaration */
static const char vs_dx_clip6[] =
   "#version 450\n"
   "layout(location = 0) in vec4 pos;\n"
   "layout(location = 1) in vec4 planes[6];\n"
   "invariant gl_Position;\n"
   "void main()\n"
   "{\n"
   "   gl_Position = pos * 2.0 + pos;\n"
   "   gl_ClipDistance[0] = dot(pos, planes[0]);\n"
   "   gl_ClipDistance[1] = dot(pos, planes[1]);\n"
   "   gl_ClipDistance[2] = dot(pos, planes[2]);\n"
   "   gl_ClipDistance[3] = dot(pos, planes[3]);\n"
   "   gl_ClipDistance[4] = dot(pos, planes[4]);\n"
   "   gl_ClipDistance[5] = dot(pos, planes[5]);\n"
   "}\n";

/* A vertex stage that redeclares its gl_PerVertex and asks, through
 * GL_EXT_spirv_intrinsics, for round-to-even arithmetic */
static const char vs_pervertex[] =
   "#version 450\n"
   "#extension GL_EXT_spirv_intrinsics: enable\n"
   "spirv_execution_mode(capabilities = [4467], extensions = [\"SPV_KHR_float_controls\"], 4462, 32);\n"
   "out gl_PerVertex\n"
   "{\n"
   "   vec4 gl_Position;\n"
   "   float gl_PointSize;\n"
   "};\n"
   "layout(location = 0) in vec4 pos;\n"
   "void main()\n"
   "{\n"
   "   gl_Position  = pos;\n"
   "   gl_PointSize = 2.0;\n"
   "}\n";

/* A float controls mode without its capability or extension: both are
 * added, as the module needs them */
static const char fs_rte_bare[] =
   "#version 450\n"
   "spirv_execution_mode(4462, 32);\n"
   "spirv_execution_mode(4461, 32);\n"
   "layout(location = 0) out vec4 col;\n"
   "void main() { col = vec4(1.0); }\n";

/* A pixel stage redeclaring gl_FragCoord, reading gl_PointCoord */
static const char fs_point[] =
   "#version 450\n"
   "in vec4 gl_FragCoord;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   col = vec4(gl_PointCoord, gl_FragCoord.xy);\n"
   "}\n";

/* A geometry stage's inputs as plain arrays, sized by the primitive,
 * and its gl_PrimitiveIDIn */
static const char gs_arrays[] =
   "#version 450\n"
   "layout(triangles) in;\n"
   "layout(triangle_strip) out;\n"
   "layout(max_vertices = 3) out;\n"
   "layout(location = 0) in vec4 vcol[];\n"
   "layout(location = 1) flat in ivec4 vid[];\n"
   "layout(location = 0) out vec4 gcol;\n"
   "void main()\n"
   "{\n"
   "   for (int i = 0; i < 3; i++)\n"
   "   {\n"
   "      gcol = vcol[i] + vec4(vid[i]) + vec4(float(gl_PrimitiveIDIn));\n"
   "      gl_Position = gl_in[i].gl_Position;\n"
   "      EmitVertex();\n"
   "   }\n"
   "   EndPrimitive();\n"
   "}\n";

static const char gs_array_early[] =
   "#version 450\n"
   "layout(location = 0) in vec4 vcol[];\n"
   "layout(triangles) in;\n"
   "layout(points, max_vertices = 1) out;\n"
   "void main() { gl_Position = vcol[0]; EmitVertex(); }\n";

static const char fs_redecl_bad[] =
   "#version 450\n"
   "in vec3 gl_FragCoord;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main() { col = vec4(1.0); }\n";

/* A texture decoder, as parallel-gamecubewii generates one: texels from
 * a buffer, a block shared across the workgroup, an image written. */
static const char cs_decode[] =
   "#version 450\n"
   "layout(std140, set = 0, binding = 0) uniform UBO { uvec2 u_dst_size; uint u_src_offset; };\n"
   "layout(set = 0, binding = 9) uniform usamplerBuffer s_input_buffer;\n"
   "layout(rgba8, set = 0, binding = 11) uniform writeonly image2DArray output_image;\n"
   "shared uvec2 shared_temp[4];\n"
   "layout(local_size_x = 64, local_size_y = 1) in;\n"
   "void main()\n"
   "{\n"
   "   uint group = gl_LocalInvocationID.x / 16u;\n"
   "   uvec2 coords = gl_GlobalInvocationID.xy;\n"
   "   if ((gl_LocalInvocationID.x % 16u) == 0u)\n"
   "      shared_temp[group] = texelFetch(s_input_buffer, int(gl_WorkGroupID.x + u_src_offset)).rg;\n"
   "   memoryBarrierShared();\n"
   "   barrier();\n"
   "   if (all(lessThan(coords, u_dst_size)))\n"
   "      imageStore(output_image, ivec3(ivec2(coords), 0),\n"
   "                 vec4(unpackUnorm4x8(shared_temp[group].x).rgb, 1.0));\n"
   "}\n";

/* Members of a block's struct read in every field, under && and ?:,
 * among loops and declarations: the bytecode's walks over an expression
 * take a member's field for no node. */
static const char fs_members[] =
   "#version 450\n"
   "struct S {\n"
   "   float f0;\n"
   "   float f1;\n"
   "   float f2;\n"
   "   float f3;\n"
   "   float f4;\n"
   "   float f5;\n"
   "   float f6;\n"
   "   float f7;\n"
   "   float f8;\n"
   "   float f9;\n"
   "   float f10;\n"
   "   float f11;\n"
   "   float f12;\n"
   "   float f13;\n"
   "   float f14;\n"
   "   float f15;\n"
   "   float f16;\n"
   "   float f17;\n"
   "   float f18;\n"
   "   float f19;\n"
   "   float f20;\n"
   "   float f21;\n"
   "   float f22;\n"
   "   float f23;\n"
   "};\n"
   "layout(std140, set = 0, binding = 1) uniform UB { S ub; };\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   float acc = 0.0;\n"
   "   for (int i0 = 0; i0 < 2; i0++) {\n"
   "      float d0 = ub.f0; if (d0 > 0.0 && ub.f0 < ub.f0) acc += ub.f0 > 0.5 ? ub.f0 : d0; }\n"
   "   for (int i1 = 0; i1 < 2; i1++) {\n"
   "      float d1 = ub.f1; if (d1 > 0.0 && ub.f7 < ub.f13) acc += ub.f5 > 0.5 ? ub.f11 : d1; }\n"
   "   for (int i2 = 0; i2 < 2; i2++) {\n"
   "      float d2 = ub.f2; if (d2 > 0.0 && ub.f14 < ub.f2) acc += ub.f10 > 0.5 ? ub.f22 : d2; }\n"
   "   for (int i3 = 0; i3 < 2; i3++) {\n"
   "      float d3 = ub.f3; if (d3 > 0.0 && ub.f21 < ub.f15) acc += ub.f15 > 0.5 ? ub.f9 : d3; }\n"
   "   for (int i4 = 0; i4 < 2; i4++) {\n"
   "      float d4 = ub.f4; if (d4 > 0.0 && ub.f4 < ub.f4) acc += ub.f20 > 0.5 ? ub.f20 : d4; }\n"
   "   for (int i5 = 0; i5 < 2; i5++) {\n"
   "      float d5 = ub.f5; if (d5 > 0.0 && ub.f11 < ub.f17) acc += ub.f1 > 0.5 ? ub.f7 : d5; }\n"
   "   for (int i6 = 0; i6 < 2; i6++) {\n"
   "      float d6 = ub.f6; if (d6 > 0.0 && ub.f18 < ub.f6) acc += ub.f6 > 0.5 ? ub.f18 : d6; }\n"
   "   for (int i7 = 0; i7 < 2; i7++) {\n"
   "      float d7 = ub.f7; if (d7 > 0.0 && ub.f1 < ub.f19) acc += ub.f11 > 0.5 ? ub.f5 : d7; }\n"
   "   for (int i8 = 0; i8 < 2; i8++) {\n"
   "      float d8 = ub.f8; if (d8 > 0.0 && ub.f8 < ub.f8) acc += ub.f16 > 0.5 ? ub.f16 : d8; }\n"
   "   for (int i9 = 0; i9 < 2; i9++) {\n"
   "      float d9 = ub.f9; if (d9 > 0.0 && ub.f15 < ub.f21) acc += ub.f21 > 0.5 ? ub.f3 : d9; }\n"
   "   for (int i10 = 0; i10 < 2; i10++) {\n"
   "      float d10 = ub.f10;\n"
   "      if (d10 > 0.0 && ub.f22 < ub.f10) acc += ub.f2 > 0.5 ? ub.f14 : d10; }\n"
   "   for (int i11 = 0; i11 < 2; i11++) {\n"
   "      float d11 = ub.f11;\n"
   "      if (d11 > 0.0 && ub.f5 < ub.f23) acc += ub.f7 > 0.5 ? ub.f1 : d11; }\n"
   "   for (int i12 = 0; i12 < 2; i12++) {\n"
   "      float d12 = ub.f12;\n"
   "      if (d12 > 0.0 && ub.f12 < ub.f12) acc += ub.f12 > 0.5 ? ub.f12 : d12; }\n"
   "   for (int i13 = 0; i13 < 2; i13++) {\n"
   "      float d13 = ub.f13;\n"
   "      if (d13 > 0.0 && ub.f19 < ub.f1) acc += ub.f17 > 0.5 ? ub.f23 : d13; }\n"
   "   for (int i14 = 0; i14 < 2; i14++) {\n"
   "      float d14 = ub.f14;\n"
   "      if (d14 > 0.0 && ub.f2 < ub.f14) acc += ub.f22 > 0.5 ? ub.f10 : d14; }\n"
   "   for (int i15 = 0; i15 < 2; i15++) {\n"
   "      float d15 = ub.f15;\n"
   "      if (d15 > 0.0 && ub.f9 < ub.f3) acc += ub.f3 > 0.5 ? ub.f21 : d15; }\n"
   "   for (int i16 = 0; i16 < 2; i16++) {\n"
   "      float d16 = ub.f16;\n"
   "      if (d16 > 0.0 && ub.f16 < ub.f16) acc += ub.f8 > 0.5 ? ub.f8 : d16; }\n"
   "   for (int i17 = 0; i17 < 2; i17++) {\n"
   "      float d17 = ub.f17;\n"
   "      if (d17 > 0.0 && ub.f23 < ub.f5) acc += ub.f13 > 0.5 ? ub.f19 : d17; }\n"
   "   for (int i18 = 0; i18 < 2; i18++) {\n"
   "      float d18 = ub.f18;\n"
   "      if (d18 > 0.0 && ub.f6 < ub.f18) acc += ub.f18 > 0.5 ? ub.f6 : d18; }\n"
   "   for (int i19 = 0; i19 < 2; i19++) {\n"
   "      float d19 = ub.f19;\n"
   "      if (d19 > 0.0 && ub.f13 < ub.f7) acc += ub.f23 > 0.5 ? ub.f17 : d19; }\n"
   "   for (int i20 = 0; i20 < 2; i20++) {\n"
   "      float d20 = ub.f20;\n"
   "      if (d20 > 0.0 && ub.f20 < ub.f20) acc += ub.f4 > 0.5 ? ub.f4 : d20; }\n"
   "   for (int i21 = 0; i21 < 2; i21++) {\n"
   "      float d21 = ub.f21;\n"
   "      if (d21 > 0.0 && ub.f3 < ub.f9) acc += ub.f9 > 0.5 ? ub.f15 : d21; }\n"
   "   for (int i22 = 0; i22 < 2; i22++) {\n"
   "      float d22 = ub.f22;\n"
   "      if (d22 > 0.0 && ub.f10 < ub.f22) acc += ub.f14 > 0.5 ? ub.f2 : d22; }\n"
   "   for (int i23 = 0; i23 < 2; i23++) {\n"
   "      float d23 = ub.f23;\n"
   "      if (d23 > 0.0 && ub.f17 < ub.f11) acc += ub.f19 > 0.5 ? ub.f13 : d23; }\n"
   "   col = vec4(acc);\n"
   "}\n";

/* The bounding box: a coherent storage buffer, kept by atomics. */
static const char fs_bbox[] =
   "#version 450\n"
   "layout(std430, set = 2, binding = 0) coherent buffer BBox {\n"
   "  int bbox_data[4];\n"
   "};\n"
   "#define bbox_left bbox_data[0]\n"
   "#define bbox_right bbox_data[1]\n"
   "#define bbox_top bbox_data[2]\n"
   "#define bbox_bottom bbox_data[3]\n"
   "layout(location = 0) out vec4 col;\n"
   "void UpdateBoundingBoxBuffer(ivec2 min_pos, ivec2 max_pos) {\n"
   "  if (bbox_left > min_pos.x)\n"
   "    atomicMin(bbox_left, min_pos.x);\n"
   "  if (bbox_right < max_pos.x)\n"
   "    atomicMax(bbox_right, max_pos.x);\n"
   "  if (bbox_top > min_pos.y)\n"
   "    atomicMin(bbox_top, min_pos.y);\n"
   "  if (bbox_bottom < max_pos.y)\n"
   "    atomicMax(bbox_bottom, max_pos.y);\n"
   "}\n"
   "void main()\n"
   "{\n"
   "   ivec2 p = ivec2(gl_FragCoord.xy);\n"
   "   UpdateBoundingBoxBuffer(p, p);\n"
   "   col = vec4(1.0);\n"
   "}\n";

/* The dynamic vertex loader: readonly storage buffers of unstated
 * length, one of structs. */
static const char vs_vertex_fetch[] =
   "#version 450\n"
   "uvec4 unpack_ubyte4(uint value) {\n"
   "  return uvec4(value & 0xffu, (value >> 8) & 0xffu, (value >> 16) & 0xffu, value >> 24);\n"
   "}\n"
   "struct InputData {\n"
   "  uint posmtx;\n"
   "  float pos0;\n"
   "  float pos1;\n"
   "  float pos2;\n"
   "  uint color0;\n"
   "};\n"
   "layout(std430, set = 2, binding = 1) readonly restrict buffer InputBuffer {\n"
   "  InputData input_buffer[];\n"
   "};\n"
   "layout(std430, set = 2, binding = 2) readonly restrict buffer Vertices {\n"
   "  uint vertex_buffer[];\n"
   "};\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   InputData i = input_buffer[gl_VertexIndex];\n"
   "   col = vec4(unpack_ubyte4(i.color0)) / 255.0 + vec4(float(vertex_buffer[gl_VertexIndex * 3 + 1]));\n"
   "   gl_Position = vec4(i.pos0, i.pos1, i.pos2, 1.0);\n"
   "}\n";

/* Framebuffer fetch: an input attachment, read in main and in a
 * function it calls. */
static const char fs_subpass[] =
   "#version 450\n"
   "layout(location = 0, index = 0) out vec4 real_ocol0;\n"
   "layout(location = 0, index = 1) out vec4 ocol1;\n"
   "layout(set = 0, binding = 0, input_attachment_index = 0) uniform subpassInput in_ocol0;\n"
   "layout(location = 0) in vec4 c;\n"
   "float dst_alpha() { return subpassLoad(in_ocol0).a; }\n"
   "void main()\n"
   "{\n"
   "   vec4 initial_ocol0 = subpassLoad(in_ocol0);\n"
   "   real_ocol0 = c * dst_alpha() + initial_ocol0;\n"
   "   ocol1 = initial_ocol0;\n"
   "}\n";

/* Framebuffer fetch with no colour output for the attachment's index */
static const char fs_subpass_no_out[] =
   "#version 450\n"
   "layout(set = 0, binding = 0, input_attachment_index = 1) uniform subpassInput in_ocol1;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main() { col = subpassLoad(in_ocol1); }\n";

static const char fs_subpass_bad[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform subpassInput in_ocol0;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main() { col = subpassLoad(in_ocol0); }\n";

/* The bounding box reduced over the subgroup: helper invocations
 * stay out, the first active one writes. */
static const char fs_subgroup[] =
   "#version 450\n"
   "#extension GL_KHR_shader_subgroup_basic : enable\n"
   "#extension GL_KHR_shader_subgroup_arithmetic : enable\n"
   "layout(std430, set = 2, binding = 0) coherent buffer BBox {\n"
   "  int bbox_data[4];\n"
   "};\n"
   "layout(location = 0) out vec4 col;\n"
   "void update(ivec2 tl, ivec2 br) {\n"
   "  atomicMin(bbox_data[0], tl.x);\n"
   "  atomicMax(bbox_data[1], br.x);\n"
   "}\n"
   "void main()\n"
   "{\n"
   "   ivec2 pos_tl = ivec2(gl_FragCoord.xy) & ~1;\n"
   "   ivec2 pos_br = ivec2(gl_FragCoord.xy) | 1;\n"
   "   if (!gl_HelperInvocation)\n"
   "   {\n"
   "      pos_tl = subgroupMin(pos_tl);\n"
   "      pos_br = subgroupMax(pos_br);\n"
   "      if (subgroupElect())\n"
   "         update(pos_tl, pos_br);\n"
   "   }\n"
   "   col = vec4(subgroupMax(gl_FragCoord.x));\n"
   "}\n";

/* What an emulator's generated stages say that the frontend's never do:
 * #version 430, gl_WorkGroupSize, a uniform block laid out std430 whose
 * one member is an array of unstated length (GL_EXT_scalar_block_layout,
 * GL_EXT_uniform_buffer_unsized_array), and macros that name themselves. */
static const char cs_work_group[] =
   "#version 430\n"
   "layout(local_size_x = 32, local_size_y = 4) in;\n"
   "layout(std430, set = 0, binding = 0) buffer ssbo { uint data[]; };\n"
   "void main()\n"
   "{\n"
   "   uint row = gl_NumWorkGroups.x * gl_WorkGroupSize.x;\n"
   "   uint at  = gl_GlobalInvocationID.y * row + gl_GlobalInvocationID.x;\n"
   "   data[at] = gl_WorkGroupSize.x + gl_WorkGroupSize.y * 100u + gl_WorkGroupSize.z * 10000u;\n"
   "}\n";

/* Specialization constants: set when the pipeline is made, so never
 * folded to their defaults - a work group size by local_size_x_id, and
 * a bool, an int, a uint and a float by constant_id. */
static const char cs_spec[] =
   "#version 450\n"
   "layout(local_size_x_id = 3, local_size_y = 4) in;\n"
   "layout(constant_id = 0) const uint KERNEL_SIZE = 8u;\n"
   "layout(constant_id = 1) const bool SWAP = true;\n"
   "layout(constant_id = 2) const float SCALE = 0.5;\n"
   "layout(constant_id = 4) const int BIAS = -3;\n"
   "layout(std430, set = 0, binding = 0) buffer ssbo { uint data[]; };\n"
   "void main()\n"
   "{\n"
   "   uint row = gl_NumWorkGroups.x * gl_WorkGroupSize.x;\n"
   "   uint at  = gl_GlobalInvocationID.y * row + gl_GlobalInvocationID.x;\n"
   "   uint v   = 0u;\n"
   "   for (uint i = 0u; i < KERNEL_SIZE; i++)\n"
   "      v += i;\n"
   "   if (SWAP)\n"
   "      v = ~v;\n"
   "   data[at] = v + uint(float(at) * SCALE) + uint(BIAS + 3);\n"
   "   if (at == 0u)\n"
   "      data[0] = KERNEL_SIZE * 2u + gl_WorkGroupSize.x;\n"
   "}\n";

/* constant_id only on a global const scalar */
static const char cs_spec_local[] =
   "#version 450\n"
   "layout(local_size_x = 1) in;\n"
   "layout(constant_id = 0) const vec2 TWO = vec2(1.0);\n"
   "void main() { }\n";

static const char vs_unsized_uniform[] =
   "#version 450\n"
   "#extension GL_EXT_scalar_block_layout : require\n"
   "#extension GL_EXT_uniform_buffer_unsized_array : require\n"
   "struct ctx_t { mat4 m; uint a; uint b; float c; float tail[3]; };\n"
   "layout(std430, set = 0, binding = 3) uniform Contexts { ctx_t ctxs[]; };\n"
   "layout(std430, set = 0, binding = 4) uniform Constants { vec4 vc[]; };\n"
   "layout(push_constant) uniform push { uint which; };\n"
   "layout(location = 0) in vec4 pos;\n"
   "void main()\n"
   "{\n"
   "   gl_Position = ctxs[which].m * pos * ctxs[which].tail[2] + vc[ctxs[which].a];\n"
   "}\n";

/* draw_offset names itself through params(): the name stays a member */
static const char vs_self_macro[] =
   "#version 450\n"
   "struct params_t { uint draw_offset; uint bits; };\n"
   "layout(std140, set = 0, binding = 0) uniform Params { params_t all_params[4]; };\n"
   "layout(push_constant) uniform push { uint which; };\n"
   "#define params() all_params[which]\n"
   "#define draw_offset params().draw_offset\n"
   "#define bits_of() params().bits\n"
   "#define get_bits(v, at, n) (((v) >> (at)) & ((1u << (n)) - 1u))\n"
   "#define enabled(i) (get_bits(bits_of() + draw_offset, (i) * 2, 2) != 0u)\n"
   "layout(location = 0) in vec4 pos;\n"
   "void main()\n"
   "{\n"
   "   gl_Position = enabled(1) ? pos : pos * float(draw_offset);\n"
   "}\n";

/* -- and ++ through several components of a vector at once; a fragment
 * stage's part of a push block that starts where the vertex stage's ends;
 * the stencil reference written by the stage. */
static const char cs_swizzle_step[] =
   "#version 450\n"
   "layout(local_size_x = 8) in;\n"
   "layout(std430, set = 0, binding = 0) buffer ssbo { uvec4 data[]; };\n"
   "struct inv_t { uvec3 size; uvec3 size_log2; };\n"
   "void main()\n"
   "{\n"
   "   inv_t inv;\n"
   "   uvec2 was;\n"
   "   inv.size      = uvec3(64u, 32u, 4u);\n"
   "   inv.size_log2 = uvec3(6u, 5u, 2u);\n"
   "   inv.size_log2.xy --;\n"
   "   was = inv.size.xy++;\n"
   "   ++inv.size.zx;\n"
   "   data[gl_GlobalInvocationID.x] = uvec4(inv.size_log2.xy + was, inv.size.xz);\n"
   "}\n";

static const char fs_member_offset[] =
   "#version 450\n"
   "layout(push_constant) uniform FragmentConfiguration\n"
   "{\n"
   "   layout(offset = 68)\n"
   "   uint  config;\n"
   "   float timestamp;\n"
   "   vec4  params;\n"
   "};\n"
   "layout(location = 0) out vec4 col;\n"
   "void main() { col = params * timestamp * float(config); }\n";

static const char fs_stencil_export[] =
   "#version 450\n"
   "#extension GL_ARB_shader_stencil_export : enable\n"
   "layout(location = 0) in vec2 uv;\n"
   "void main()\n"
   "{\n"
   "   gl_FragDepth = uv.x;\n"
   "   gl_FragStencilRefARB = int(uv.y * 255.0);\n"
   "}\n";

/* One multisampled image, read and written a sample at a time: as a
 * storage image by a compute stage that resolves it, and as a sampler by
 * a fragment stage that resolves depth and stencil. */
static const char cs_resolve_ms[] =
   "#version 450\n"
   "layout(local_size_x = 8, local_size_y = 8) in;\n"
   "layout(set = 0, binding = 0, rg16f) uniform readonly restrict image2DMS multisampled;\n"
   "layout(set = 0, binding = 1) uniform writeonly restrict image2D resolve;\n"
   "void main()\n"
   "{\n"
   "   ivec2 size = imageSize(multisampled);\n"
   "   ivec2 at   = ivec2(gl_GlobalInvocationID.xy);\n"
   "   vec4  sum  = vec4(0.0);\n"
   "   int   i;\n"
   "   if (any(greaterThanEqual(at, size)))\n"
   "      return;\n"
   "   for (i = 0; i < 4; i++)\n"
   "      sum += imageLoad(multisampled, at, i);\n"
   "   imageStore(resolve, at, sum * 0.25);\n"
   "}\n";

static const char cs_unresolve_ms[] =
   "#version 450\n"
   "layout(local_size_x = 8, local_size_y = 8) in;\n"
   "layout(set = 0, binding = 0) uniform writeonly restrict image2DMS multisampled;\n"
   "layout(set = 0, binding = 1, rgba8) uniform readonly restrict image2D resolve;\n"
   "void main()\n"
   "{\n"
   "   ivec2 at = ivec2(gl_GlobalInvocationID.xy);\n"
   "   imageStore(multisampled, at, int(gl_LocalInvocationID.x & 3u), imageLoad(resolve, at));\n"
   "}\n";

static const char fs_resolve_ms[] =
   "#version 450\n"
   "layout(set = 0, binding = 0) uniform sampler2DMS fs0;\n"
   "layout(set = 0, binding = 1) uniform usampler2DMS fs1;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   ivec2 at = ivec2(gl_FragCoord.xy) % textureSize(fs0);\n"
   "   col = vec4(texelFetch(fs0, at, 2).x, float(texelFetch(fs1, at, gl_SampleID).x), 0.0, 1.0);\n"
   "}\n";

static const char cs_read_no_format[] =
   "#version 450\n"
   "layout(local_size_x = 8) in;\n"
   "layout(set = 0, binding = 0) uniform readonly image2D src;\n"
   "layout(set = 0, binding = 1, rgba8) uniform writeonly image2D dst;\n"
   "void main() { imageStore(dst, ivec2(0), imageLoad(src, ivec2(0))); }\n";

static const char fs_old_version[] =
   "#version 410\n"
   "layout(location = 0) out vec4 col;\n"
   "void main() { col = vec4(1.0); }\n";

static enum rslc_stage cur_stage = RSLC_STAGE_FRAGMENT;

/* A little-endian word at any byte offset. */
static uint32_t le32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
      | ((uint32_t)p[3] << 24);
}

static bool compile(const char *src, enum rslc_dst dst, unsigned version,
      struct rslc_opts *opts, struct rslc_result *res, char *err, size_t err_cap)
{
   memset(opts, 0, sizeof(*opts));
   opts->dst     = dst;
   opts->version = version;
   opts->err     = err;
   opts->err_cap = err_cap;
   err[0]        = '\0';
   return rslc_compile(src, strlen(src), cur_stage, opts, res);
}

/* Whether the module declares the capability. */
/* GL_EXT_fragment_shader_barycentric: a varying as each vertex's value,
 * interpolated by the stage itself. */
static const char fs_barycentric[] =
   "#version 450\n"
   "#extension GL_EXT_fragment_shader_barycentric : require\n"
   "layout(location = 0) pervertexEXT in vec4 tc_raw[3];\n"
   "layout(location = 1) in vec4 plain;\n"
   "layout(location = 0) out vec4 col;\n"
   "vec4 interpolate(const in vec4[3] v)\n"
   "{\n"
   "   return v[0] + (v[1] - v[0]) * gl_BaryCoordEXT.y + (v[2] - v[0]) * gl_BaryCoordEXT.z;\n"
   "}\n"
   "void main() { col = interpolate(tc_raw) + plain * gl_BaryCoordNoPerspEXT.x; }\n";

/* A multisampled attachment read a sample at a time, and a multisampled
 * sampler asked how many it has. */
static const char fs_subpass_ms[] =
   "#version 450\n"
   "layout(input_attachment_index = 0, set = 0, binding = 0) uniform subpassInputMS att;\n"
   "layout(input_attachment_index = 1, set = 0, binding = 1) uniform subpassInput plain;\n"
   "layout(set = 0, binding = 2) uniform sampler2DMS tex;\n"
   "layout(location = 0) out vec4 col;\n"
   "void main()\n"
   "{\n"
   "   int n = textureSamples(tex);\n"
   "   col = subpassLoad(att, gl_SampleID) + subpassLoad(plain) + vec4(float(n));\n"
   "}\n";

/* What the SPIR-V for ordinary code should look like: one access chain
 * for a path into a block, a const in parameter handed over as a value,
 * each pointer type and each constant vector made once. */
static const char fs_lean[] =
   "#version 450\n"
   "struct item { vec4 a; vec4 b[2]; };\n"
   "layout(set = 0, binding = 0, std140) uniform Block { item items[4]; int which; };\n"
   "layout(location = 0) in vec4 v;\n"
   "layout(location = 0) out vec4 col;\n"
   "vec4 pick(const in vec4 x, const in vec4[3] arr, in vec4 y, const in int i)\n"
   "{\n"
   "   y += x + vec4(0.0, 0.0, 0.0, 1.0);\n"
   "   return arr[i] + y + arr[1];\n"
   "}\n"
   "void main()\n"
   "{\n"
   "   vec4 arr[3] = vec4[3](v, v * 2.0, vec4(0.0, 0.0, 0.0, 1.0));\n"
   "   item whole = items[which];\n"
   "   col = pick(items[which].b[1], arr, vec4(0.0, 0.0, 0.0, 1.0), which)\n"
   "      * items[which].b[1].z + whole.a + items[which].a;\n"
   "}\n";

static const char fs_const_in_written[] =
   "#version 450\n"
   "layout(location = 0) out vec4 col;\n"
   "float f(const in float x) { x = 1.0; return x; }\n"
   "void main() { col = vec4(f(2.0)); }\n";

/* length() of a buffer block's unsized last member: the buffer's to say,
 * named bare and through the block's instance. */
static const char cs_array_length[] =
   "#version 450\n"
   "layout(local_size_x = 32) in;\n"
   "layout(set = 0, binding = 0, std430) readonly buffer In { uint head; uint src[]; };\n"
   "layout(set = 0, binding = 1, std430) buffer Out { uint sum; uint seen[]; } o;\n"
   "void main()\n"
   "{\n"
   "   if (gl_GlobalInvocationID.x < src.length() && int(gl_GlobalInvocationID.x) < o.seen.length())\n"
   "      atomicAdd(o.sum, src[gl_GlobalInvocationID.x] + head);\n"
   "}\n";

/* What the parallel-ps3 vertex programs carry on a GPU with 64-bit floats
 * and a driver that wants invariance asked for: a position made invariant
 * after its declaration, and a depth worked out in doubles. */
static const char vs_double[] =
   "#version 450\n"
   "layout(location = 0) in vec4 in_pos;\n"
   "layout(location = 1) in vec2 planes;\n"
   "invariant gl_Position;\n"
   "vec4 apply_zclip_xform(const in vec4 pos, const in float near_plane, const in float far_plane)\n"
   "{\n"
   "   if (pos.w != 0.0)\n"
   "   {\n"
   "      const float real_n = min(far_plane, near_plane);\n"
   "      const float real_f = max(far_plane, near_plane);\n"
   "      const double depth_range = double(real_f - real_n);\n"
   "      const double inv_range = (depth_range > 0.000001) ? (1.0 / (depth_range * pos.w)) : 0.0;\n"
   "      const double actual_d = (double(pos.z) - double(real_n * pos.w)) * inv_range;\n"
   "      const double nearest_d = floor(actual_d + 0.5);\n"
   "      const double epsilon = (inv_range * pos.w) / 16777215.;\n"
   "      const double d = mix(actual_d, nearest_d, abs(actual_d - nearest_d) < epsilon);\n"
   "      return vec4(pos.xy, float(d * pos.w), pos.w);\n"
   "   }\n"
   "   else\n"
   "   {\n"
   "      return pos;\n"
   "   }\n"
   "}\n"
   "void main() { gl_Position = apply_zclip_xform(in_pos, planes.x, planes.y); }\n";

static bool has_capability(const uint32_t *w, size_t n, uint32_t cap)
{
   size_t i = 5;
   while (i < n)
   {
      uint32_t len = w[i] >> 16;
      if (!len)
         return false;
      if ((w[i] & 0xffffu) == 17 /* OpCapability */ && w[i + 1] == cap)
         return true;
      i += len;
   }
   return false;
}

/* How many of the instruction there are, and the first one's words
 * after its opcode in *at */
static unsigned count_op(const uint32_t *w, size_t n, uint32_t op, size_t *at)
{
   size_t   i = 5;
   unsigned k = 0;
   while (i < n)
   {
      uint32_t len = w[i] >> 16;
      if (!len)
         break;
      if ((w[i] & 0xffffu) == op)
      {
         if (!k && at)
            *at = i + 1;
         k++;
      }
      i += len;
   }
   return k;
}

/* --- the bitcode of a DXIL program, as rslc writes it: no abbreviations --- */

struct bits
{
   const uint8_t *p;
   size_t at, end;   /* in bits */
};

static uint32_t bits_fixed(struct bits *s, unsigned n)
{
   uint32_t v = 0;
   unsigned i;
   for (i = 0; i < n && s->at < s->end; i++, s->at++)
      v |= (uint32_t)((s->p[s->at >> 3] >> (s->at & 7)) & 1) << i;
   return v;
}

static uint32_t bits_vbr(struct bits *s, unsigned n)
{
   uint32_t v = 0, hi = 1u << (n - 1), w;
   unsigned at = 0;
   do
   {
      w = bits_fixed(s, n);
      if (at < 32)
         v |= (w & (hi - 1)) << at;
      at += n - 1;
   } while ((w & hi) && s->at < s->end);
   return v;
}

/* How many instructions are marked dx.precise, and how many of those are
 * not calls: an instruction is marked by its place in the function. */
static bool dxil_marks(const uint8_t *p, size_t len, unsigned *marks, unsigned *off)
{
   static uint8_t code[65536];
   struct bits s;
   uint32_t ninst = 0, block[8], width[8], depth = 0, kind = ~0u;
   s.p   = p;
   s.at  = 32;
   s.end = len * 8;
   width[0] = 2;
   block[0] = ~0u;
   while (s.at < s.end)
   {
      uint32_t id = bits_fixed(&s, width[depth]);
      if (id == 1)
      {
         if (depth == 7)
            return false;
         block[++depth] = bits_vbr(&s, 8);
         width[depth]   = bits_vbr(&s, 4);
         s.at = (s.at + 31) & ~(size_t)31;
         bits_fixed(&s, 32);
      }
      else if (id == 0)
      {
         s.at = (s.at + 31) & ~(size_t)31;
         if (!depth)
            return false;
         if (!--depth)
            return true;
      }
      else if (id == 3)
      {
         uint32_t c = bits_vbr(&s, 6), n = bits_vbr(&s, 6), i, op[3] = { 0, 0, 0 };
         for (i = 0; i < n && s.at < s.end; i++)
         {
            uint32_t v = bits_vbr(&s, 6);
            if (i < 3)
               op[i] = v;
         }
         if (block[depth] == 15 && c == 6)
            kind = op[0];
         else if (block[depth] == 12 && c != 1 && ninst < sizeof(code))
            code[ninst++] = (uint8_t)c;
         else if (block[depth] == 16 && c == 11)
         {
            (*marks)++;
            if (op[1] != kind || op[0] >= ninst || code[op[0]] != 34)
               (*off)++;
         }
      }
      else
         return false;
   }
   return false;
}

/* A DXIL container as Direct3D takes it: its own byte count. */
static void write_dxil(const char *dir, const char *name, const struct rslc_result *res)
{
   char  path[1024];
   FILE *f;
   if (!dir || strlen(dir) + strlen(name) + 7 > sizeof(path))
      return;
   sprintf(path, "%s/%s.dxil", dir, name);
   f = fopen(path, "wb");
   CHECK(f != NULL);
   if (!f)
      return;
   CHECK(fwrite(res->spirv, 1, res->spirv[6], f) == res->spirv[6]);
   fclose(f);
}

static void write_spirv(const char *dir, const char *name, const struct rslc_result *res)
{
   char  path[1024];
   FILE *f;
   if (!dir || strlen(dir) + strlen(name) + 6 > sizeof(path))
      return;
   sprintf(path, "%s/%s.spv", dir, name);
   f = fopen(path, "wb");
   CHECK(f != NULL);
   if (!f)
      return;
   CHECK(fwrite(res->spirv, 4, res->spirv_len, f) == res->spirv_len);
   fclose(f);
}

static void write_text(const char *dir, const char *name, const char *text)
{
   char  path[1024];
   FILE *f;
   if (!dir || strlen(dir) + strlen(name) + 2 > sizeof(path))
      return;
   sprintf(path, "%s/%s", dir, name);
   f = fopen(path, "wb");
   CHECK(f != NULL);
   if (!f)
      return;
   CHECK(fwrite(text, 1, strlen(text), f) == strlen(text));
   fclose(f);
}

/* SPIR-V, GLSL, HLSL and MSL; the MSL is written beside the SPIR-V
 * (msl_needle NULL: MSL refuses the stage). */
static void test_stage(const char *dir, const char *name, const char *src,
      const char *glsl_needle, const char *hlsl_needle, uint32_t want_cap, uint32_t no_cap,
      const char *msl_needle)
{
   char err[256];
   struct rslc_opts   o;
   struct rslc_result r;

   CHECK(compile(src, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
   if (err[0])
      fprintf(stderr, "%s: %s\n", name, err);
   if (r.blob)
   {
      if (want_cap)
         CHECK(has_capability(r.spirv, r.spirv_len, want_cap));
      if (no_cap)
         CHECK(!has_capability(r.spirv, r.spirv_len, no_cap));
      write_spirv(dir, name, &r);
      rslc_result_free(&r, &o);
   }

   memset(&r, 0, sizeof(r));
   CHECK(compile(src, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
   if (r.blob)
   {
      CHECK(strstr(r.text, glsl_needle) != NULL);
      rslc_result_free(&r, &o);
   }

   memset(&r, 0, sizeof(r));
   CHECK(compile(src, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
   if (r.blob)
   {
      CHECK(strstr(r.text, hlsl_needle) != NULL);
      rslc_result_free(&r, &o);
   }

   memset(&r, 0, sizeof(r));
   if (!msl_needle)
   {
      CHECK(!compile(src, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "msl") != NULL);
      return;
   }
   CHECK(compile(src, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
   if (err[0])
      fprintf(stderr, "%s msl: %s\n", name, err);
   if (r.blob)
   {
      char file[64];
      CHECK(strstr(r.text, msl_needle) != NULL);
      sprintf(file, "%s.msl", name);
      write_text(dir, file, r.text);
      rslc_result_free(&r, &o);
   }
}

int main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : NULL;

   /* SampledBuffer 46, ImageQuery 50, SampleRateShading 35 */
   test_stage(dir, "samplers", fs_samplers, "usamplerBuffer", "Texture2DMSArray<float4>", 46, 35,
         "texture2d_ms_array<float>");
   test_stage(dir, "sample_id", fs_sample_id, "gl_SampleID", "SV_SampleIndex", 35, 0, "[[sample_id]]");
   test_stage(dir, "plain", fs_plain, "sampler2DArray", "Texture2DArray<float4>", 0, 35,
         "texture2d_array<float>");
   test_stage(dir, "blocks", fs_blocks, "uniform GSBlock", "cbuffer GSBlock : register(b2)", 0, 0,
         NULL);   /* MSL: the push block's buffer 1 is VSBlock's binding */
   test_stage(dir, "sampler_array", fs_sampler_array, "sampler2DArray samp[8]",
         "samp[i].Sample(_samp_sampler[i]", 0, 0, "array<texture2d_array<float>, 8> samp [[texture(");
   test_stage(dir, "dual_source", fs_dual_source, "layout(early_fragment_tests) in;",
         "SV_Target1", 0, 0, "[[color(0), index(1)]]");
   test_stage(dir, "depth_less", fs_depth_less, "layout(depth_less) out float gl_FragDepth;",
         "SV_DepthLessEqual", 0, 0, "[[depth(less)]]");
   {
      /* SPIR-V's execution mode, the names in the bytecode's signature, which
       * shader model 4 does not have, and where it does not belong */
      static const char *const bad[] = {
         "#version 450\nlayout(depth_less) in float gl_FragDepth;\nvoid main() { }\n",
         "#version 450\nlayout(depth_less) out float other;\nvoid main() { }\n",
         "#version 450\nvoid main() { layout(depth_less) out float gl_FragDepth; }\n" };
      static const struct { enum rslc_dst dst; unsigned version; const char *name; } dx[] = {
         { RSLC_DST_DXBC, 50, "SV_DepthLessEqual" },
         { RSLC_DST_DXBC, 40, "SV_Depth" },
         { RSLC_DST_DXIL, 50, "SV_DepthLessEqual" } };
      struct rslc_opts   o;
      struct rslc_result r;
      char err[256];
      unsigned i;
      size_t at;
      bool found = false;

      cur_stage = RSLC_STAGE_FRAGMENT;
      CHECK(compile(fs_depth_less, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      for (at = 5; r.blob && at + 2 < r.spirv_len; at += (r.spirv[at] >> 16) ? r.spirv[at] >> 16 : 1)
         found = found || (r.spirv[at] == ((3u << 16) | 16u) && r.spirv[at + 2] == 15u);
      CHECK(found);
      if (r.blob)
         rslc_result_free(&r, &o);
      for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      {
         CHECK(!compile(bad[i], RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "gl_FragDepth") != NULL);
      }
      for (i = 0; i < sizeof(dx) / sizeof(dx[0]); i++)
      {
         size_t length = strlen(dx[i].name) + 1;

         memset(&r, 0, sizeof(r));
         CHECK(compile(fs_depth_less, dx[i].dst, dx[i].version, &o, &r, err, sizeof(err)));
         found = false;
         for (at = 0; r.blob && at + length <= r.blob_len; at++)
            found = found || !memcmp((const char *)r.blob + at, dx[i].name, length);
         CHECK(found);
         if (r.blob)
            rslc_result_free(&r, &o);
      }
   }

   /* ClipDistance 32, CullDistance 33; HLSL carries them in
    * SV_ClipDistance0, MSL in a [[clip_distance]] array */
   cur_stage = RSLC_STAGE_VERTEX;
   {
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_clip, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (r.blob)
      {
         CHECK(has_capability(r.spirv, r.spirv_len, 32));
         CHECK(!has_capability(r.spirv, r.spirv_len, 33));
         write_spirv(dir, "clip", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_clip, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      if (r.blob)
      {
         CHECK(strstr(r.text, "gl_ClipDistance[1]") != NULL);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_clip, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
      if (r.blob)
      {
         CHECK(strstr(r.text, "float2 gl_ClipDistance0 : SV_ClipDistance0;") != NULL);
         write_text(dir, "clip.vert.hlsl", r.text);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_clip, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
      if (r.blob)
      {
         CHECK(strstr(r.text, "[[clip_distance]] [2];") != NULL);
         write_text(dir, "clip.msl", r.text);
         rslc_result_free(&r, &o);
      }
      CHECK(!compile(vs_clip_bad, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "constant index below 8") != NULL);
   }

   /* in / out blocks, a geometry stage (Geometry 2), a compute stage and
    * storage buffers: SPIR-V and GLSL; HLSL save the geometry stage; MSL
    * save it and the in / out blocks; the texts written beside the SPIR-V
    * for a compiler to check */
   {
      static const struct { const char *name, *src; enum rslc_stage stage;
         const char *needle, *hlsl, *msl; }
      cases[] = {
         { "ioblock_vert", vs_ioblock, RSLC_STAGE_VERTEX, "out VertexData {",
            "VertexData_colors_0 : TEXCOORD1;", NULL },
         { "ioblock_frag", fs_ioblock, RSLC_STAGE_FRAGMENT, "in VertexData {",
            "VertexData_colors_0 : TEXCOORD1;", NULL },
         { "per_sample_vert", vs_per_sample, RSLC_STAGE_VERTEX, "sample vec4 colors_0;",
            "VertexData_colors_0 : TEXCOORD0;", NULL },
         { "per_sample_geom", gs_per_sample, RSLC_STAGE_GEOMETRY, "sample vec4 colors_0;",
            NULL, NULL },
         { "per_sample_block", fs_per_sample_block, RSLC_STAGE_FRAGMENT,
            "sample vec4 colors_0;", "sample float4 VertexData_colors_0 : TEXCOORD0;", NULL },
         { "per_sample_frag", fs_per_sample, RSLC_STAGE_FRAGMENT, "sample in vec2 uv;",
            "sample float2 uv : TEXCOORD2;", "[[user(locn2), sample_perspective]]" },
         { "wide_line", gs_wide_line, RSLC_STAGE_GEOMETRY,
            "layout(triangle_strip, max_vertices = 4) out;", NULL, NULL },
         { "bbox", fs_bbox, RSLC_STAGE_FRAGMENT, "coherent buffer BBox {",
            "RWByteAddressBuffer BBox : register(u", "atomic_fetch_min_explicit((volatile device atomic_int*)&" },
         { "vertex_fetch", vs_vertex_fetch, RSLC_STAGE_VERTEX, "InputData input_buffer[];",
            "ByteAddressBuffer InputBuffer : register(t", "const device InputBuffer& " },
         { "unnamed_vert", vs_unnamed, RSLC_STAGE_VERTEX, "out VertexData {",
            "VertexData_v_tex0 : TEXCOORD0;", NULL },
         { "passthrough", gs_passthrough, RSLC_STAGE_GEOMETRY, "gl_in[", NULL, NULL },
         { "layer_frag", fs_layer, RSLC_STAGE_FRAGMENT, "int layer = gl_Layer;",
            ": SV_RenderTargetArrayIndex;", "uint gl_Layer_in [[render_target_array_index]]" },
         { "layer_vert", vs_layer, RSLC_STAGE_VERTEX,
            "#extension GL_ARB_shader_viewport_layer_array : require", NULL,
            "uint gl_Layer [[render_target_array_index]]" },
         { "decode", cs_decode, RSLC_STAGE_COMPUTE,
            "layout(rgba8) uniform writeonly image2DArray output_image;",
            "[numthreads(64, 1, 1)]", "kernel void main0(" }
      };
      unsigned i;
      for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      {
         char err[256];
         struct rslc_opts   o;
         struct rslc_result r;
         cur_stage = cases[i].stage;
         memset(&r, 0, sizeof(r));
         CHECK(compile(cases[i].src, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
         if (err[0])
            fprintf(stderr, "%s: %s\n", cases[i].name, err);
         if (r.blob)
         {
            /* Geometry 2: a geometry stage, and a pixel stage reading
             * the layer */
            if (cases[i].stage == RSLC_STAGE_GEOMETRY || cases[i].src == fs_layer)
               CHECK(has_capability(r.spirv, r.spirv_len, 2));
            /* ShaderViewportIndexLayerEXT 5254: a vertex stage writing it */
            CHECK(has_capability(r.spirv, r.spirv_len, 5254) == (cases[i].src == vs_layer));
            /* SampleRateShading 35: with a sample varying, not a centroid one */
            CHECK(has_capability(r.spirv, r.spirv_len, 35)
                  == (strncmp(cases[i].name, "per_sample", 10) == 0));
            write_spirv(dir, cases[i].name, &r);
            rslc_result_free(&r, &o);
         }
         memset(&r, 0, sizeof(r));
         CHECK(compile(cases[i].src, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
         if (r.blob)
         {
            CHECK(strstr(r.text, cases[i].needle) != NULL);
            rslc_result_free(&r, &o);
         }
         memset(&r, 0, sizeof(r));
         if (!cases[i].msl)
            CHECK(!compile(cases[i].src, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
         else
         {
            CHECK(compile(cases[i].src, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
            if (err[0])
               fprintf(stderr, "%s msl: %s\n", cases[i].name, err);
            if (r.blob)
            {
               char file[64];
               CHECK(strstr(r.text, cases[i].msl) != NULL);
               sprintf(file, "%s.msl", cases[i].name);
               write_text(dir, file, r.text);
               rslc_result_free(&r, &o);
            }
         }
         memset(&r, 0, sizeof(r));
         if (!cases[i].hlsl)
         {
            CHECK(!compile(cases[i].src, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
            continue;
         }
         CHECK(compile(cases[i].src, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
         if (err[0])
            fprintf(stderr, "%s hlsl: %s\n", cases[i].name, err);
         if (r.blob)
         {
            char name[64];
            CHECK(strstr(r.text, cases[i].hlsl) != NULL);
            sprintf(name, "%s.%s.hlsl", cases[i].name, cases[i].stage == RSLC_STAGE_VERTEX ? "vert"
                  : cases[i].stage == RSLC_STAGE_FRAGMENT ? "frag" : "comp");
            write_text(dir, name, r.text);
            rslc_result_free(&r, &o);
         }
      }
   }

   /* an input attachment (InputAttachment 40): SPIR-V and MSL, which
    * takes it as the colour attachment's value; GLSL as the caller's
    * framebuffer fetch extension, refused without one; HLSL refuses */
   {
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_subpass, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "subpass: %s\n", err);
      if (r.blob)
      {
         CHECK(has_capability(r.spirv, r.spirv_len, 40));
         write_spirv(dir, "subpass", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_subpass, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "subpass msl: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "float4 in_ocol0 [[color(0)]]") != NULL);
         CHECK(strstr(r.text, "dst_alpha(float4 in_ocol0)") != NULL);
         write_text(dir, "subpass.msl", r.text);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_subpass, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "subpassInput") != NULL);
      {
         static const struct { enum rslc_dst dst; unsigned version, fetch; const char *ext, *decl,
               *read; } gl[] = {
            { RSLC_DST_GLSL_ES, 320, RSLC_FB_FETCH_EXT, "GL_EXT_shader_framebuffer_fetch",
               "inout vec4 real_ocol0;", "vec4 initial_ocol0 = real_ocol0;" },
            { RSLC_DST_GLSL, 450, RSLC_FB_FETCH_EXT, "GL_EXT_shader_framebuffer_fetch",
               "inout vec4 real_ocol0;", "return real_ocol0.w;" },
            { RSLC_DST_GLSL_ES, 320, RSLC_FB_FETCH_ARM, "GL_ARM_shader_framebuffer_fetch",
               "out vec4 real_ocol0;", "vec4 initial_ocol0 = gl_LastFragColorARM;" } };
         unsigned i;
         for (i = 0; i < sizeof(gl) / sizeof(gl[0]); i++)
         {
            memset(&o, 0, sizeof(o));
            o.dst     = gl[i].dst;
            o.version = gl[i].version;
            o.err     = err;
            o.err_cap = sizeof(err);
            o.fb_fetch = gl[i].fetch;
            err[0]    = '\0';
            memset(&r, 0, sizeof(r));
            CHECK(rslc_compile(fs_subpass, strlen(fs_subpass), RSLC_STAGE_FRAGMENT, &o, &r));
            if (err[0])
               fprintf(stderr, "subpass glsl: %s\n", err);
            if (r.blob)
            {
               CHECK(strstr(r.text, gl[i].ext) != NULL);
               CHECK(strstr(r.text, gl[i].decl) != NULL);
               CHECK(strstr(r.text, gl[i].read) != NULL);
               CHECK(strstr(r.text, "subpass") == NULL);
               if (gl[i].fetch == RSLC_FB_FETCH_ARM)
                  CHECK(strstr(r.text, "inout") == NULL);
               if (!i)
                  write_text(dir, "subpass.glsl", r.text);
               rslc_result_free(&r, &o);
            }
            /* GL_EXT_shader_framebuffer_fetch reads the output at the
             * attachment's index, which has to be there */
            o.err = err;
            err[0] = '\0';
            CHECK(rslc_compile(fs_subpass_no_out, strlen(fs_subpass_no_out), RSLC_STAGE_FRAGMENT,
                  &o, &r) == (gl[i].fetch == RSLC_FB_FETCH_ARM));
            if (r.blob && gl[i].fetch == RSLC_FB_FETCH_ARM)
               rslc_result_free(&r, &o);
            if (gl[i].fetch == RSLC_FB_FETCH_EXT)
               CHECK(strstr(err, "colour output") != NULL);
            memset(&r, 0, sizeof(r));
         }
      }
      CHECK(!compile(fs_subpass, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "subpassInput") != NULL);
      CHECK(!compile(fs_subpass_bad, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "input_attachment_index") != NULL);
   }

   /* early fragment tests as conservative depth's depth_unchanged, for
    * a GL context without image load / store: under the extension
    * below GLSL 4.20 and in GLSL ES */
   {
      static const struct { enum rslc_dst dst; unsigned version; const char *ext; } gl[] = {
         { RSLC_DST_GLSL, 410, "#extension GL_ARB_conservative_depth : require" },
         { RSLC_DST_GLSL, 450, NULL },
         { RSLC_DST_GLSL_ES, 320, "#extension GL_EXT_conservative_depth : require" } };
      unsigned i;
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      cur_stage = RSLC_STAGE_FRAGMENT;
      for (i = 0; i < sizeof(gl) / sizeof(gl[0]); i++)
      {
         memset(&o, 0, sizeof(o));
         o.dst     = gl[i].dst;
         o.version = gl[i].version;
         o.err     = err;
         o.err_cap = sizeof(err);
         o.early_z_depth_unchanged = true;
         err[0]    = '\0';
         memset(&r, 0, sizeof(r));
         CHECK(rslc_compile(fs_dual_source, strlen(fs_dual_source), RSLC_STAGE_FRAGMENT, &o, &r));
         if (err[0])
            fprintf(stderr, "depth_unchanged: %s\n", err);
         if (r.blob)
         {
            CHECK(strstr(r.text, "layout(depth_unchanged) out float gl_FragDepth;") != NULL);
            CHECK(strstr(r.text, "early_fragment_tests") == NULL);
            CHECK(gl[i].ext ? strstr(r.text, gl[i].ext) != NULL
                  : strstr(r.text, "conservative_depth") == NULL);
            if (gl[i].version == 450)
               write_text(dir, "depth_unchanged.glsl", r.text);
            rslc_result_free(&r, &o);
         }
      }
   }

   /* GLSL ES: a sampler type without a default precision is declared
    * highp, as the stage cannot compile without one; sampler2D keeps its
    * default */
   {
      static const char fs_sampler2d[] =
         "#version 450\n"
         "layout(set = 0, binding = 0) uniform sampler2D tex;\n"
         "layout(location = 0) in vec2 uv;\n"
         "layout(location = 0) out vec4 col;\n"
         "void main() { col = texture(tex, uv); }\n";
      static const char fs_sampler_param[] =
         "#version 450\n"
         "layout(set = 0, binding = 0) uniform sampler2DArray samp[2];\n"
         "layout(location = 0) in vec3 uv;\n"
         "layout(location = 0) out vec4 col;\n"
         "vec4 fetch(sampler2DArray s) { return texture(s, uv); }\n"
         "void main() { col = fetch(samp[0]) + fetch(samp[1]); }\n";
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_sampler_array, RSLC_DST_GLSL_ES, 310, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "es sampler array: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "uniform highp sampler2DArray samp[8];") != NULL);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_samplers, RSLC_DST_GLSL_ES, 320, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "es samplers: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "uniform highp sampler2DArray samp;") != NULL);
         CHECK(strstr(r.text, "uniform highp usamplerBuffer texels;") != NULL);
         CHECK(strstr(r.text, "uniform highp sampler2DMSArray ms;") != NULL);
         CHECK(strstr(r.text, "uniform highp isampler2DArray isamp;") != NULL);
         write_text(dir, "es_samplers.glsl", r.text);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_sampler2d, RSLC_DST_GLSL_ES, 310, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "es sampler2D: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "uniform highp sampler2D tex;") != NULL);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_sampler_param, RSLC_DST_GLSL_ES, 310, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "es sampler parameter: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "highp sampler2DArray s") != NULL);
         write_text(dir, "es_sampler_param.glsl", r.text);
         rslc_result_free(&r, &o);
      }
   }

   /* HLSL: the level count of an array, of each base */
   {
      static const char fs_levels[] =
         "#version 450\n"
         "layout(set = 0, binding = 0) uniform sampler2DArray af;\n"
         "layout(set = 0, binding = 1) uniform isampler2DArray ai;\n"
         "layout(location = 0) out vec4 col;\n"
         "void main() { col = vec4(textureQueryLevels(af) + textureQueryLevels(ai)); }\n";
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_levels, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "hlsl levels: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "int rslc_levels(Texture2DArray<float4> t)") != NULL);
         CHECK(strstr(r.text, "int rslc_levels(Texture2DArray<int4> t)") != NULL);
         CHECK(strstr(r.text, "rslc_levels(af)") != NULL);
         CHECK(strstr(r.text, "rslc_levels(ai)") != NULL);
         rslc_result_free(&r, &o);
      }
   }

   /* subgroup operations (GroupNonUniform 61, its Arithmetic 63) in a
    * SPIR-V 1.3 module; MSL's simdgroup functions; GLSL's under
    * GL_KHR_shader_subgroup, read back; HLSL refuses */
   {
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_subgroup, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "subgroup: %s\n", err);
      if (r.blob)
      {
         CHECK(r.spirv[1] == 0x00010300u);
         CHECK(has_capability(r.spirv, r.spirv_len, 61));
         CHECK(has_capability(r.spirv, r.spirv_len, 63));
         write_spirv(dir, "subgroup", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_subgroup, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "subgroup msl: %s\n", err);
      if (r.blob)
      {
         CHECK(strstr(r.text, "if (!simd_is_helper_thread())") != NULL);
         CHECK(strstr(r.text, "simd_min(pos_tl)") != NULL);
         CHECK(strstr(r.text, "if (simd_is_first())") != NULL);
         write_text(dir, "subgroup.msl", r.text);
         rslc_result_free(&r, &o);
      }
      {
         static const struct { enum rslc_dst dst; unsigned version; } gl[] = {
            { RSLC_DST_GLSL, 450 }, { RSLC_DST_GLSL_ES, 320 } };
         unsigned i;
         for (i = 0; i < sizeof(gl) / sizeof(gl[0]); i++)
         {
            memset(&r, 0, sizeof(r));
            CHECK(compile(fs_subgroup, gl[i].dst, gl[i].version, &o, &r, err, sizeof(err)));
            if (err[0])
               fprintf(stderr, "subgroup glsl: %s\n", err);
            if (r.blob)
            {
               struct rslc_opts   o2;
               struct rslc_result r2;
               char err2[256];
               CHECK(strstr(r.text, "#extension GL_KHR_shader_subgroup_basic : require") != NULL);
               CHECK(strstr(r.text, "#extension GL_KHR_shader_subgroup_arithmetic : require") != NULL);
               CHECK(strstr(r.text, "subgroupMin(") != NULL);
               CHECK(strstr(r.text, "subgroupElect()") != NULL);
               CHECK(strstr(r.text, "gl_HelperInvocation") != NULL);
               if (gl[i].dst == RSLC_DST_GLSL)
               {
                  /* what it printed reads back as the same stage */
                  memset(&r2, 0, sizeof(r2));
                  CHECK(compile(r.text, RSLC_DST_SPIRV, 0, &o2, &r2, err2, sizeof(err2)));
                  if (err2[0])
                     fprintf(stderr, "subgroup glsl read back: %s\n", err2);
                  if (r2.blob)
                  {
                     CHECK(has_capability(r2.spirv, r2.spirv_len, 63));
                     rslc_result_free(&r2, &o2);
                  }
                  write_text(dir, "subgroup.glsl", r.text);
               }
               rslc_result_free(&r, &o);
            }
         }
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_subgroup, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "subgroup") != NULL);
      /* a plain stage stays SPIR-V 1.0 */
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_plain, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (r.blob)
      {
         CHECK(r.spirv[1] == 0x00010000u);
         rslc_result_free(&r, &o);
      }
   }

   /* Direct3D bytecode: a container of the input and output signatures
    * and the shader model 5 program (a geometry stage's outputs with
    * their streams); written beside the SPIR-V for a disassembler to
    * check */
   {
      static const struct { const char *name, *src; enum rslc_stage stage; uint32_t prog; }
      dx[] = {
         { "samplers", fs_samplers, RSLC_STAGE_FRAGMENT, 0 },
         { "dual_source", fs_dual_source, RSLC_STAGE_FRAGMENT, 0 },
         { "clip", vs_clip, RSLC_STAGE_VERTEX, 1 },
         { "bbox", fs_bbox, RSLC_STAGE_FRAGMENT, 0 },
         { "vertex_fetch", vs_vertex_fetch, RSLC_STAGE_VERTEX, 1 },
         { "decode", cs_decode, RSLC_STAGE_COMPUTE, 5 },
         { "wide_line", gs_wide_line, RSLC_STAGE_GEOMETRY, 2 },
         { "passthrough", gs_passthrough, RSLC_STAGE_GEOMETRY, 2 },
         { "primitive", gs_primitive, RSLC_STAGE_GEOMETRY, 2 },
         { "layer_frag", fs_layer, RSLC_STAGE_FRAGMENT, 0 },
         { "inline", fs_inline, RSLC_STAGE_FRAGMENT, 0 },
         /* the other sampler shapes, the compared lookups, a
          * multisampled texture read a sample at a time, a block member
          * at its stated offset and the stencil reference */
         { "shapes", fs_shapes, RSLC_STAGE_FRAGMENT, 0 },
         { "shapes_d3d", fs_shapes_d3d, RSLC_STAGE_FRAGMENT, 0 },
         { "shadow_dx", fs_shadow_dx, RSLC_STAGE_FRAGMENT, 0 },
         { "fs_resolve_ms", fs_resolve_ms, RSLC_STAGE_FRAGMENT, 0 },
         { "member_offset", fs_member_offset, RSLC_STAGE_FRAGMENT, 0 },
         { "stencil_export", fs_stencil_export, RSLC_STAGE_FRAGMENT, 0 },
         /* a uniform block's last member of unstated length, the signed
          * packs, textureSamples, an input array indexed with a value,
          * six clip distances and an invariant position */
         { "unsized_uniform", vs_unsized_uniform, RSLC_STAGE_VERTEX, 1 },
         { "dx_more", fs_dx_more, RSLC_STAGE_FRAGMENT, 0 },
         { "dx_clip6", vs_dx_clip6, RSLC_STAGE_VERTEX, 1 },
         { "members", fs_members, RSLC_STAGE_FRAGMENT, 0 },
         { "fetch_level", fs_fetch_level, RSLC_STAGE_FRAGMENT, 0 },
         { "sdiv", fs_sdiv, RSLC_STAGE_FRAGMENT, 0 }
      };
      unsigned i;
      for (i = 0; i < sizeof(dx) / sizeof(dx[0]); i++)
      {
         char err[256];
         struct rslc_opts   o;
         struct rslc_result r;
         cur_stage = dx[i].stage;
         memset(&r, 0, sizeof(r));
         CHECK(compile(dx[i].src, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
         if (err[0])
            fprintf(stderr, "%s dxbc: %s\n", dx[i].name, err);
         if (r.blob)
         {
            const uint8_t *b = (const uint8_t*)r.spirv;
            uint32_t total = r.spirv[6], shex;
            CHECK(!memcmp(b, "DXBC", 4) && r.spirv[5] == 1 && total == r.spirv_len * 4);
            CHECK(r.spirv[7] == 3);
            CHECK(!memcmp(b + r.spirv[8], "ISGN", 4));
            CHECK(!memcmp(b + r.spirv[9], dx[i].prog == 2 ? "OSG5" : "OSGN", 4));
            shex = r.spirv[10];
            CHECK(!memcmp(b + shex, "SHEX", 4));
            /* the program's type and model, and its length in words */
            CHECK(r.spirv[shex / 4 + 2] == ((dx[i].prog << 16) | 0x50u));
            CHECK(r.spirv[shex / 4 + 3] * 4 == r.spirv[shex / 4 + 1]);
            /* no subroutines: call and label are not taken everywhere */
            {
               const uint32_t *t = r.spirv + shex / 4 + 2;
               uint32_t words = t[1], k = 2;
               unsigned big_cb = 0, flags_seen = 0, fetches = 0, prims = 0, prim_reads = 0, movcs = 0;
               uint32_t before = 0, q;
               while (k < words)
               {
                  uint32_t op = t[k] & 0x7ffu;
                  uint32_t len = op == 53 ? t[k + 1] : (t[k] >> 24) & 0x7fu;
                  CHECK(op != 4 && op != 44);
                  /* dcl_constantbuffer cb[4096]: a block ending in an
                   * array of unstated length */
                  if (op == 89 && t[k + 3] == 4096)
                     big_cb++;
                  /* dcl_globalFlags: refactoring allowed (bit 11) unless
                   * an output is invariant */
                  if (op == 106)
                  {
                     flags_seen++;
                     CHECK(!(t[k] & (1u << 11)) == (dx[i].src == vs_dx_clip6));
                  }
                  /* ld: what goes before it is the level's move, into the
                   * address's w and nothing else */
                  if (op == 45 && dx[i].src == fs_fetch_level)
                  {
                     fetches++;
                     CHECK(before && (t[before] & 0x7ffu) == 54 && ((t[before + 1] >> 4) & 15u) == 8u);
                  }
                  /* movc: no source negated (its negate is a float's) where
                   * the program has no float to negate */
                  if (op == 55 && dx[i].src == fs_sdiv)
                  {
                     movcs++;
                     CHECK(!dx_negates(t + k + 1, t + k + len));
                  }
                  /* dcl_input vPrim (its operand of no components), and
                   * vPrim read as one component */
                  if (op == 95 && len == 2 && t[k + 1] == 0x0000b000u)
                     prims++;
                  else
                     for (q = 1; q < len; q++)
                        prim_reads += t[k + q] == 0x0000b001u;
                  before = k;
                  if (!len)
                     break;
                  k += len;
               }
               CHECK(prims == (dx[i].src == gs_primitive ? 1u : 0u));
               CHECK((prim_reads != 0) == (dx[i].src == gs_primitive));
               CHECK(fetches == (dx[i].src == fs_fetch_level ? 4u : 0u));
               CHECK((movcs != 0) == (dx[i].src == fs_sdiv));
               CHECK(flags_seen == 1);
               CHECK(big_cb == (dx[i].src == vs_unsized_uniform ? 2u : 0u));
            }
            if (dx[i].src == vs_dx_clip6)
            {
               /* the output signature: SV_ClipDistance 0 with four
                * components and 1 with two */
               const uint32_t *sg = r.spirv + r.spirv[9] / 4 + 2;
               uint32_t ne = sg[0], q;
               unsigned clips = 0;
               for (q = 0; q < ne; q++)
               {
                  const uint32_t *el = sg + 2 + q * 6;
                  const char *nm = (const char*)sg + el[0];
                  if (!strcmp(nm, "SV_ClipDistance"))
                  {
                     CHECK((el[1] == 0 && (el[5] & 0xffu) == 0xfu) || (el[1] == 1 && (el[5] & 0xffu) == 0x3u));
                     clips++;
                  }
               }
               CHECK(clips == 2);
            }
            {
               char file[64];
               FILE *f;
               sprintf(file, "%s.dxbc", dx[i].name);
               if (dir && strlen(dir) + strlen(file) + 2 < 1024)
               {
                  char path[1024];
                  sprintf(path, "%s/%s", dir, file);
                  f = fopen(path, "wb");
                  CHECK(f != NULL);
                  if (f)
                  {
                     CHECK(fwrite(r.spirv, 4, r.spirv_len, f) == r.spirv_len);
                     fclose(f);
                  }
               }
            }
            rslc_result_free(&r, &o);
         }
         /* the same stage as DXIL: the container Direct3D 12 takes, of
          * every stage but an integer texture sampled through a sampler,
          * which Direct3D does not do; written out for the validator */
         {
            memset(&r, 0, sizeof(r));
            CHECK(compile(dx[i].src, RSLC_DST_DXIL, 60, &o, &r, err, sizeof(err))
                  || (dx[i].src == fs_shapes && strstr(err, "texture of integers")));
            if (err[0] && !strstr(err, "texture of integers"))
               fprintf(stderr, "%s dxil: %s\n", dx[i].name, err);
            if (r.blob)
               write_dxil(dir, dx[i].name, &r);
            if (r.blob)
            {
               static const char *const tags[5] = { "SFI0", "ISG1", "OSG1", "PSV0", "DXIL" };
               const uint8_t *b = (const uint8_t*)r.spirv;
               uint32_t total = r.spirv[6], k, at;
               CHECK(!memcmp(b, "DXBC", 4) && r.spirv[5] == 1 && (total + 3) / 4 == r.spirv_len);
               CHECK(r.spirv[7] == 5);
               for (k = 0; k < 5 && r.spirv[7] == 5; k++)
                  CHECK(r.spirv[8 + k] + 8 <= total && !memcmp(b + r.spirv[8 + k], tags[k], 4));
               if (r.spirv[7] == 5 && r.spirv[12] + 32 <= total)
               {
                  /* the program: its stage and model, its length, the
                   * bitcode where it says, of the length it says */
                  /* the parts are not padded: read at byte offsets */
                  at = r.spirv[12] + 8;
                  CHECK(le32(b + at) == ((dx[i].prog << 16) | 0x60u));
                  CHECK(le32(b + at + 4) * 4 == le32(b + at - 4));
                  CHECK(le32(b + at + 8) == 0x4C495844u && le32(b + at + 12) == 0x100);
                  CHECK(le32(b + at + 16) == 16 && le32(b + at + 20) + 24 == le32(b + at - 4));
                  CHECK(le32(b + at + 24) == 0xDEC04342u);
                  /* with a position made invariant, and only then, the
                   * arithmetic is marked to be done as written: marks
                   * that are on calls, all of them */
                  {
                     unsigned marks = 0, off = 0;
                     CHECK(dxil_marks(b + at + 24, le32(b + at + 20), &marks, &off));
                     CHECK((marks != 0) == (dx[i].src == vs_dx_clip6) && !off);
                  }
               }
               rslc_result_free(&r, &o);
            }
         }
      }
      /* what Direct3D bytecode has no form of */
      cur_stage = RSLC_STAGE_FRAGMENT;
      {
         char err[256];
         struct rslc_opts   o;
         struct rslc_result r;
         CHECK(!compile(fs_subpass, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
         CHECK(!compile(fs_subgroup, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
         /* a pixel stage reads the layer, never writes it */
         CHECK(!compile(fs_layer_write, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
         /* a vertex stage's is no Direct3D 11.0's, nor GLSL ES's */
         cur_stage = RSLC_STAGE_VERTEX;
         CHECK(!compile(vs_layer, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "geometry stage") != NULL);
         CHECK(!compile(vs_layer, RSLC_DST_DXIL, 60, &o, &r, err, sizeof(err)));
         CHECK(!compile(vs_layer, RSLC_DST_GLSL_ES, 320, &o, &r, err, sizeof(err)));
         cur_stage = RSLC_STAGE_FRAGMENT;
         /* a compared lookup at a level, with a bias or with gradients,
          * and a compared gather */
         CHECK(!compile(fs_shadow, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "compared") != NULL);
         /* the stencil reference is shader model 5's, an array of cube
          * maps 4.1's */
         CHECK(!compile(fs_stencil_export, RSLC_DST_DXBC, 41, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "shader model 5") != NULL);
         CHECK(!compile(fs_shapes, RSLC_DST_DXBC, 40, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "shader model 4.1") != NULL);
         CHECK(!compile(fs_dx_more, RSLC_DST_DXBC, 40, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "shader model 4.1") != NULL);

         /* Registers by location: a vertex stage writing three varyings
          * (declared 15, 0, 3), its position and five clip distances, and
          * a fragment stage that reads one of the varyings, its position
          * and its facing, meet register for register */
         {
            static const char vs_link[] =
               "#version 450\n"
               "layout(location = 0) in vec4 pos;\n"
               "layout(location = 15) out vec4 v15;\n"
               "layout(location = 0) out vec2 v0;\n"
               "layout(location = 3) flat out ivec3 v3;\n"
               "void main()\n"
               "{\n"
               "   gl_Position = pos;\n"
               "   v15 = pos; v0 = pos.xy; v3 = ivec3(pos.xyz);\n"
               "   gl_ClipDistance[0] = pos.x; gl_ClipDistance[1] = pos.y; gl_ClipDistance[2] = pos.z;\n"
               "   gl_ClipDistance[3] = pos.w; gl_ClipDistance[4] = pos.x;\n"
               "}\n";
            static const char fs_link[] =
               "#version 450\n"
               "layout(location = 3) flat in ivec3 v3;\n"
               "layout(location = 0) out vec4 col;\n"
               "void main()\n"
               "{\n"
               "   col = vec4(v3, 1.0) + gl_FragCoord + (gl_FrontFacing ? 1.0 : 0.0);\n"
               "}\n";
            unsigned pass;
            for (pass = 0; pass < 2; pass++)
            {
               unsigned found = 0;
               cur_stage = pass ? RSLC_STAGE_FRAGMENT : RSLC_STAGE_VERTEX;
               memset(&r, 0, sizeof(r));
               memset(&o, 0, sizeof(o));
               o.dst     = RSLC_DST_DXBC;
               o.version = 50;
               o.err     = err;
               o.err_cap = sizeof(err);
               o.dx_link_by_location = true;
               err[0]    = 0;
               CHECK(rslc_compile(pass ? fs_link : vs_link, strlen(pass ? fs_link : vs_link), cur_stage, &o, &r));
               if (err[0])
                  fprintf(stderr, "link %u: %s\n", pass, err);
               if (r.blob)
               {
                  const uint8_t *b  = (const uint8_t*)r.spirv;
                  /* the vertex stage's outputs, the fragment stage's inputs */
                  const uint32_t *sg = r.spirv + r.spirv[pass ? 8 : 9] / 4 + 2;
                  uint32_t ne = sg[0], q;
                  for (q = 0; q < ne; q++)
                  {
                     const uint32_t *el = sg + 2 + q * 6;
                     const char *nm = (const char*)sg + el[0];
                     uint32_t reg = el[4];
                     if (!strcmp(nm, "TEXCOORD"))
                     {
                        CHECK(reg == el[1]);
                        found++;
                     }
                     else if (!strcmp(nm, "SV_Position"))
                     {
                        CHECK(reg == 20);
                        found += 16;
                     }
                     else if (!strcmp(nm, "SV_ClipDistance"))
                     {
                        CHECK(reg == 21 + el[1]);
                        found += 64;
                     }
                     else if (!strcmp(nm, "SV_IsFrontFace"))
                     {
                        CHECK(reg >= 26);
                        found += 256;
                     }
                  }
                  CHECK(found == (pass ? 1u + 16u + 256u : 3u + 16u + 128u));
                  (void)b;
                  {
                     FILE *f = fopen(pass ? "obj/link_fs.dxbc" : "obj/link_vs.dxbc", "wb");
                     if (f)
                     {
                        fwrite(r.spirv, 4, r.spirv_len, f);
                        fclose(f);
                     }
                  }
               }
               rslc_result_free(&r, &o);
            }
            /* A uniform block that says std430 is laid out so: the float
             * after an array of three floats is at byte 12, the fourth
             * component of the block's first register, where std140
             * (sixteen bytes an element) has it at byte 48, the fourth
             * register */
            {
               static const char fs_std430[] =
                  "#version 450\n"
                  "layout(std430, set = 0, binding = 2) uniform U { float t[3]; float d; };\n"
                  "layout(std140, set = 0, binding = 3) uniform V { float t2[3]; float d2; };\n"
                  "layout(location = 0) out vec4 col;\n"
                  "void main() { col = vec4(d, d2, 0.0, 1.0); }\n";
               cur_stage = RSLC_STAGE_FRAGMENT;
               memset(&r, 0, sizeof(r));
               CHECK(compile(fs_std430, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
               if (r.blob)
               {
                  const uint32_t *t = r.spirv + r.spirv[10] / 4 + 2;
                  uint32_t words = t[1], k;
                  unsigned u_first = 0, u_other = 0, v_fourth = 0, v_other = 0;
                  /* a constant buffer operand: its token, the buffer, the register */
                  for (k = 2; k + 2 < words; k++)
                     if (((t[k] >> 12) & 0xffu) == 8 && ((t[k] >> 20) & 3u) == 2 && (t[k + 1] == 2 || t[k + 1] == 3))
                     {
                        /* past the declarations, which name the buffer's length */
                        if ((t[k - 1] & 0x7ffu) == 89)
                           continue;
                        if (t[k + 1] == 2)
                        {
                           if (t[k + 2] == 0) u_first++; else u_other++;
                        }
                        else
                        {
                           if (t[k + 2] == 3) v_fourth++; else v_other++;
                        }
                     }
                  CHECK(u_first == 1 && u_other == 0);
                  CHECK(v_fourth == 1 && v_other == 0);
               }
               rslc_result_free(&r, &o);
            }
            /* a varying past the registers kept for them is refused */
            {
               static const char vs_far[] =
                  "#version 450\n"
                  "layout(location = 20) out vec4 far;\n"
                  "void main() { gl_Position = vec4(0.0); far = vec4(1.0); }\n";
               cur_stage = RSLC_STAGE_VERTEX;
               memset(&r, 0, sizeof(r));
               memset(&o, 0, sizeof(o));
               o.dst     = RSLC_DST_DXBC;
               o.version = 50;
               o.err     = err;
               o.err_cap = sizeof(err);
               o.dx_link_by_location = true;
               err[0]    = 0;
               CHECK(!rslc_compile(vs_far, strlen(vs_far), cur_stage, &o, &r));
               CHECK(strstr(err, "past location 19") != NULL);
            }
         }
         cur_stage = RSLC_STAGE_COMPUTE;
         CHECK(!compile(cs_decode, RSLC_DST_DXBC, 40, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "shader model 5") != NULL);
      }
   }

   /* the other sampler shapes and the shadow samplers (Sampled1D 43,
    * SampledCubeArray 45, ImageQuery 50; the depth comparing ones'
    * OpImageSampleDref* 89 and 90, OpImageDrefGather 97), the builtins
    * redeclared, spirv_execution_mode, gl_PointCoord and a geometry
    * stage's plain input arrays: SPIR-V only, every printed destination
    * refusing (Direct3D bytecode takes the sampler shapes, above) */
   {
      static const struct { const char *name, *src; enum rslc_stage stage; } sp[] = {
         { "shapes", fs_shapes, RSLC_STAGE_FRAGMENT },
         { "shadow", fs_shadow, RSLC_STAGE_FRAGMENT },
         { "pervertex", vs_pervertex, RSLC_STAGE_VERTEX },
         { "rte_bare", fs_rte_bare, RSLC_STAGE_FRAGMENT },
         { "point", fs_point, RSLC_STAGE_FRAGMENT },
         { "gs_arrays", gs_arrays, RSLC_STAGE_GEOMETRY }
      };
      unsigned i;
      for (i = 0; i < sizeof(sp) / sizeof(sp[0]); i++)
      {
         char err[256];
         struct rslc_opts   o;
         struct rslc_result r;
         size_t at = 0;
         cur_stage = sp[i].stage;
         memset(&r, 0, sizeof(r));
         CHECK(compile(sp[i].src, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
         if (err[0])
            fprintf(stderr, "%s: %s\n", sp[i].name, err);
         if (!r.blob)
            continue;
         if (sp[i].src == fs_shapes)
         {
            CHECK(has_capability(r.spirv, r.spirv_len, 43));
            CHECK(has_capability(r.spirv, r.spirv_len, 45));
            CHECK(has_capability(r.spirv, r.spirv_len, 50));
            CHECK(!count_op(r.spirv, r.spirv_len, 89, NULL));
         }
         if (sp[i].src == fs_shadow)
         {
            /* the implicit ones: 1D's two, 2D's three, 2D array's two,
             * cube, cube array; the explicit ones: 1D's lod and grad,
             * 2D's lod, lod offset and grad, 2D array's grad */
            CHECK(count_op(r.spirv, r.spirv_len, 89, NULL) == 9);
            CHECK(count_op(r.spirv, r.spirv_len, 90, NULL) == 6);
            CHECK(count_op(r.spirv, r.spirv_len, 97, NULL) == 3);
         }
         if (sp[i].src == fs_rte_bare)
         {
            /* RoundingModeRTE 4467, SignedZeroInfNanPreserve 4466 */
            CHECK(has_capability(r.spirv, r.spirv_len, 4467));
            CHECK(has_capability(r.spirv, r.spirv_len, 4466));
            CHECK(count_op(r.spirv, r.spirv_len, 10, &at) == 1
                  && !memcmp(r.spirv + at, "SPV_KHR_float_controls", 22));
         }
         if (sp[i].src == vs_pervertex)
         {
            /* RoundingModeRTE 4467 with its extension, the mode on main */
            CHECK(has_capability(r.spirv, r.spirv_len, 4467));
            CHECK(count_op(r.spirv, r.spirv_len, 10, &at) == 1
                  && !memcmp(r.spirv + at, "SPV_KHR_float_controls", 22));
            CHECK(count_op(r.spirv, r.spirv_len, 16, &at) == 1
                  && r.spirv[at + 1] == 4462 && r.spirv[at + 2] == 32);
         }
         write_spirv(dir, sp[i].name, &r);
         rslc_result_free(&r, &o);
         memset(&r, 0, sizeof(r));
         if (sp[i].src != gs_arrays)
         {
            CHECK(!compile(sp[i].src, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
            CHECK(strstr(err, "only the SPIR-V") != NULL);
            CHECK(!compile(sp[i].src, RSLC_DST_HLSL, 50, &o, &r, err, sizeof(err)));
            CHECK(!compile(sp[i].src, RSLC_DST_MSL, 23, &o, &r, err, sizeof(err)));
            if (sp[i].src != fs_shapes)
               CHECK(!compile(sp[i].src, RSLC_DST_DXBC, 50, &o, &r, err, sizeof(err)));
         }
      }
      cur_stage = RSLC_STAGE_GEOMETRY;
      {
         char err[256];
         struct rslc_opts   o;
         struct rslc_result r;
         CHECK(!compile(gs_array_early, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "before the input primitive") != NULL);
         cur_stage = RSLC_STAGE_FRAGMENT;
         CHECK(!compile(fs_redecl_bad, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
         CHECK(strstr(err, "another type") != NULL);
      }
   }

   /* bools in a block and a depth write */
   {
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_bool_depth, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "bool_depth: %s\n", err);
      if (r.blob)
      {
         write_spirv(dir, "bool_depth", &r);
         rslc_result_free(&r, &o);
      }
   }

   /* An emulator's generated stages */
   {
      char err[256];
      struct rslc_opts   o;
      struct rslc_result r;
      size_t at = 0;

      /* #version 430 and gl_WorkGroupSize: a constant, (32, 4, 1) */
      cur_stage = RSLC_STAGE_COMPUTE;
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_work_group, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "work_group: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned c32 = 0, folded = 0;
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            /* OpConstant: the x size the row is multiplied by, and the
             * three sizes folded into one number */
            if ((r.spirv[i] & 0xffffu) == 43 && (r.spirv[i] >> 16) == 4)
            {
               c32    += r.spirv[i + 3] == 32;
               folded += r.spirv[i + 3] == 32 + 4 * 100 + 1 * 10000;
            }
            i += r.spirv[i] >> 16;
         }
         CHECK(c32 == 1 && folded == 1);
         write_spirv(dir, "work_group", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_work_group, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      if (r.blob)
         rslc_result_free(&r, &o);

      /* Specialization constants: OpSpecConstant (50) for the uint, the
       * float, the int and the x size (default 1, none said), OpSpecConstantTrue
       * (48) for the bool, each decorated SpecId (1) with its id; the
       * WorkgroupSize builtin (25) an OpSpecConstantComposite (51) of
       * them; and nothing folded - no 16 or 17 made of KERNEL_SIZE, no
       * 0 made of BIAS + 3 */
      cur_stage = RSLC_STAGE_COMPUTE;
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_spec, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "spec: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned spec_ids = 0, folded = 0, wgs_builtin = 0, defaults = 0;
         uint32_t composite = 0;
         CHECK(count_op(r.spirv, r.spirv_len, 50, NULL) == 4);
         CHECK(count_op(r.spirv, r.spirv_len, 48, NULL) == 1);
         CHECK(count_op(r.spirv, r.spirv_len, 51, &at) == 1);
         if (at)
            composite = r.spirv[at + 1];
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            const uint32_t op = r.spirv[i] & 0xffffu, len = r.spirv[i] >> 16;
            if (op == 71 && len == 4 && r.spirv[i + 2] == 1)
               spec_ids |= 1u << r.spirv[i + 3];
            if (op == 71 && len == 4 && r.spirv[i + 1] == composite
                  && r.spirv[i + 2] == 11 && r.spirv[i + 3] == 25)
               wgs_builtin++;
            if (op == 43 && len == 4 && (r.spirv[i + 3] == 16 || r.spirv[i + 3] == 17))
               folded++;
            if (op == 50 && len == 4)
               defaults += r.spirv[i + 3] == 8 || r.spirv[i + 3] == 0x3f000000u
                  || r.spirv[i + 3] == (uint32_t)-3 || r.spirv[i + 3] == 1;
            i += len;
         }
         CHECK(spec_ids == 0x1fu);
         CHECK(wgs_builtin == 1);
         CHECK(folded == 0);
         CHECK(defaults == 4);
         write_spirv(dir, "spec", &r);
         rslc_result_free(&r, &o);
      }
      /* SPIR-V only */
      memset(&r, 0, sizeof(r));
      CHECK(!compile(cs_spec, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "specialization constant") != NULL);
      memset(&r, 0, sizeof(r));
      CHECK(!compile(cs_spec_local, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "specialization constant") != NULL);
      at = 0;

      /* 410 is still not this dialect */
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_old_version, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "#version") != NULL);

      /* A uniform block that says std430 and ends unsized: two runtime
       * arrays (29), the struct's float[3] straight after its three
       * scalars at 76 - std140 would round it up to 80 - and SPIR-V only */
      cur_stage = RSLC_STAGE_VERTEX;
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_unsized_uniform, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "unsized_uniform: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned tail_at_76 = 0, tail_at_80 = 0;
         CHECK(count_op(r.spirv, r.spirv_len, 29, &at) == 2);
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            /* OpMemberDecorate type member Offset n, of member 4 */
            if ((r.spirv[i] & 0xffffu) == 72 && (r.spirv[i] >> 16) == 5
                  && r.spirv[i + 2] == 4 && r.spirv[i + 3] == 35)
            {
               tail_at_76 += r.spirv[i + 4] == 76;
               tail_at_80 += r.spirv[i + 4] == 80;
            }
            i += r.spirv[i] >> 16;
         }
         CHECK(tail_at_76 == 1 && tail_at_80 == 0);
         write_spirv(dir, "unsized_uniform", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(vs_unsized_uniform, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);

      /* A macro that names itself through another, as an argument that
       * is scanned twice: it compiles, the name a member the second time */
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_self_macro, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "self_macro: %s\n", err);
      if (r.blob)
      {
         write_spirv(dir, "self_macro", &r);
         rslc_result_free(&r, &o);
      }

      /* v.xy-- and ++v.zx: no one pointer to step through, so read,
       * stepped and written back; the module is spirv-val's to check */
      cur_stage = RSLC_STAGE_COMPUTE;
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_swizzle_step, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "swizzle_step: %s\n", err);
      if (r.blob)
      {
         write_spirv(dir, "swizzle_step", &r);
         rslc_result_free(&r, &o);
      }

      /* A member that says its offset is placed there (68), the next
       * ones after it (72, then the vec4 at 80); SPIR-V and Direct3D
       * bytecode only */
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_member_offset, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "member_offset: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned right = 0, members = 0;
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            if ((r.spirv[i] & 0xffffu) == 72 && (r.spirv[i] >> 16) == 5 && r.spirv[i + 3] == 35)
            {
               static const uint32_t want[3] = { 68, 72, 80 };
               members++;
               right += r.spirv[i + 2] < 3 && r.spirv[i + 4] == want[r.spirv[i + 2]];
            }
            i += r.spirv[i] >> 16;
         }
         CHECK(members == 3 && right == 3);
         CHECK(r.refl->push.size == 96);
         write_spirv(dir, "member_offset", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_member_offset, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);

      /* gl_FragStencilRefARB: StencilExportEXT (5013), its extension and
       * StencilRefReplacingEXT (5027) on the entry point; SPIR-V and
       * Direct3D bytecode only */
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_stencil_export, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "stencil_export: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned mode = 0;
         CHECK(has_capability(r.spirv, r.spirv_len, 5013));
         CHECK(count_op(r.spirv, r.spirv_len, 10 /* OpExtension */, &at) == 1);
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            mode += (r.spirv[i] & 0xffffu) == 16 && r.spirv[i + 2] == 5027;
            i += r.spirv[i] >> 16;
         }
         CHECK(mode == 1);
         write_spirv(dir, "stencil_export", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_stencil_export, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);

      /* A multisampled storage image: StorageImageMultisample (27), the
       * rg16f format with StorageImageExtendedFormats (49), a write-only
       * image without a format with StorageImageWriteWithoutFormat (56);
       * the sample an operand of the read. SPIR-V only. */
      cur_stage = RSLC_STAGE_COMPUTE;
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_resolve_ms, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "resolve_ms: %s\n", err);
      if (r.blob)
      {
         CHECK(has_capability(r.spirv, r.spirv_len, 27));
         CHECK(has_capability(r.spirv, r.spirv_len, 49));
         CHECK(has_capability(r.spirv, r.spirv_len, 56));
         /* OpImageRead with an operand mask: 7 words, the mask Sample (0x40) */
         CHECK(count_op(r.spirv, r.spirv_len, 98, &at) == 1);
         CHECK((r.spirv[at - 1] >> 16) == 7 && r.spirv[at + 4] == 0x40);
         write_spirv(dir, "resolve_ms", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(cs_resolve_ms, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);

      /* The other way: OpImageWrite (99) with the sample */
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_unresolve_ms, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "unresolve_ms: %s\n", err);
      if (r.blob)
      {
         CHECK(has_capability(r.spirv, r.spirv_len, 27));
         CHECK(!has_capability(r.spirv, r.spirv_len, 49));
         CHECK(count_op(r.spirv, r.spirv_len, 99, &at) == 1);
         CHECK((r.spirv[at - 1] >> 16) == 6 && r.spirv[at + 3] == 0x40);
         write_spirv(dir, "unresolve_ms", &r);
         rslc_result_free(&r, &o);
      }

      /* An image that is read still needs its format */
      memset(&r, 0, sizeof(r));
      CHECK(!compile(cs_read_no_format, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "format") != NULL);

      /* sampler2DMS and usampler2DMS: two fetches (95), each with its sample */
      cur_stage = RSLC_STAGE_FRAGMENT;
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_resolve_ms, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "fs_resolve_ms: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned ms_images = 0;
         CHECK(count_op(r.spirv, r.spirv_len, 95, &at) == 2);
         CHECK((r.spirv[at - 1] >> 16) == 7 && r.spirv[at + 4] == 0x40);
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            /* OpTypeImage: 2D (1), not arrayed, multisampled, sampled */
            ms_images += (r.spirv[i] & 0xffffu) == 25 && r.spirv[i + 3] == 1
               && r.spirv[i + 5] == 0 && r.spirv[i + 6] == 1 && r.spirv[i + 7] == 1;
            i += r.spirv[i] >> 16;
         }
         CHECK(ms_images == 2);
         write_spirv(dir, "fs_resolve_ms", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_resolve_ms, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      cur_stage = RSLC_STAGE_FRAGMENT;

      /* pervertexEXT and gl_BaryCoordEXT: FragmentBarycentricKHR (5284)
       * with its extension, PerVertexKHR (5285) on the one input that asks
       * for it, the two built-ins (5286, 5287); SPIR-V only */
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_barycentric, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "barycentric: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned pervertex = 0, bary = 0, nopersp = 0;
         CHECK(has_capability(r.spirv, r.spirv_len, 5284));
         CHECK(count_op(r.spirv, r.spirv_len, 10 /* OpExtension */, &at) == 1);
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            if ((r.spirv[i] & 0xffffu) == 71 /* OpDecorate */)
            {
               pervertex += r.spirv[i + 2] == 5285;
               bary      += r.spirv[i + 2] == 11 && r.spirv[i + 3] == 5286;
               nopersp   += r.spirv[i + 2] == 11 && r.spirv[i + 3] == 5287;
            }
            i += r.spirv[i] >> 16;
         }
         CHECK(pervertex == 1 && bary == 1 && nopersp == 1);
         write_spirv(dir, "barycentric", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_barycentric, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);

      /* subpassInputMS: its image type multisampled where the plain one's
       * is not, the read with a Sample operand; textureSamples is
       * OpImageQuerySamples (107). SPIR-V only. */
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_subpass_ms, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "subpass_ms: %s\n", err);
      if (r.blob)
      {
         size_t   i = 5;
         unsigned ms = 0, single = 0, sampled = 0, unsampled = 0;
         while (i < r.spirv_len && (r.spirv[i] >> 16))
         {
            unsigned op = r.spirv[i] & 0xffffu, len = r.spirv[i] >> 16;
            if (op == 25 /* OpTypeImage */ && r.spirv[i + 3] == 6 /* SubpassData */)
            {
               ms     += r.spirv[i + 6] == 1;
               single += r.spirv[i + 6] == 0;
            }
            if (op == 98 /* OpImageRead */)
            {
               sampled   += len == 7 && r.spirv[i + 5] == 0x40;
               unsampled += len == 5;
            }
            i += len;
         }
         CHECK(ms == 1 && single == 1);
         CHECK(sampled == 1 && unsampled == 1);
         CHECK(count_op(r.spirv, r.spirv_len, 107, &at) == 1);
         CHECK(has_capability(r.spirv, r.spirv_len, 50 /* ImageQuery */));
         write_spirv(dir, "subpass_ms", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_subpass_ms, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);

      /* Lean code. No access chain starts from another's result; no
       * pointer type and no constant vector is made twice; of pick's
       * four parameters only the plain in one is a pointer; a const in
       * parameter cannot be written. */
      memset(&r, 0, sizeof(r));
      CHECK(compile(fs_lean, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "lean: %s\n", err);
      if (r.blob)
      {
         size_t   i, j;
         unsigned chained = 0, longest = 0, twice = 0, params = 0, by_pointer = 0;
         for (i = 5; i < r.spirv_len && (r.spirv[i] >> 16); i += r.spirv[i] >> 16)
         {
            unsigned op = r.spirv[i] & 0xffffu, len = r.spirv[i] >> 16;
            if (op == 65 /* OpAccessChain */)
            {
               if (len - 4 > longest)
                  longest = len - 4;
               for (j = 5; j < r.spirv_len && (r.spirv[j] >> 16); j += r.spirv[j] >> 16)
                  chained += (r.spirv[j] & 0xffffu) == 65 && r.spirv[j + 2] == r.spirv[i + 3];
            }
            if (op == 32 /* OpTypePointer */ || op == 44 /* OpConstantComposite */)
               for (j = i + len; j < r.spirv_len && (r.spirv[j] >> 16); j += r.spirv[j] >> 16)
                  if (r.spirv[j] == r.spirv[i]
                        && (op == 32 ? r.spirv[j + 2] == r.spirv[i + 2] && r.spirv[j + 3] == r.spirv[i + 3]
                           : r.spirv[j + 1] == r.spirv[i + 1]
                              && !memcmp(r.spirv + j + 3, r.spirv + i + 3, (len - 3) * sizeof(uint32_t))))
                     twice++;
            if (op == 55 /* OpFunctionParameter */)
            {
               params++;
               for (j = 5; j < r.spirv_len && (r.spirv[j] >> 16); j += r.spirv[j] >> 16)
                  by_pointer += (r.spirv[j] & 0xffffu) == 32 && r.spirv[j + 1] == r.spirv[i + 1];
            }
         }
         CHECK(chained == 0);
         CHECK(longest == 4);   /* items, [which], b, [1] */
         CHECK(twice == 0);
         CHECK(params == 4 && by_pointer == 1);
         write_spirv(dir, "lean", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(fs_const_in_written, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));

      /* length() of an unsized array is OpArrayLength (68) of the block
       * and the member, not a constant: member 1 of each block here */
      cur_stage = RSLC_STAGE_COMPUTE;
      memset(&r, 0, sizeof(r));
      CHECK(compile(cs_array_length, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "array_length: %s\n", err);
      if (r.blob)
      {
         size_t   i;
         unsigned lengths = 0, of_member_1 = 0;
         for (i = 5; i < r.spirv_len && (r.spirv[i] >> 16); i += r.spirv[i] >> 16)
            if ((r.spirv[i] & 0xffffu) == 68)
            {
               lengths++;
               of_member_1 += r.spirv[i + 4] == 1;
            }
         CHECK(lengths == 2 && of_member_1 == 2);
         write_spirv(dir, "array_length", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(cs_array_length, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);
      cur_stage = RSLC_STAGE_FRAGMENT;

      /* invariant gl_Position; decorates the block's member (Invariant,
       * 18). double: Float64 (10), a 64-bit float type, conversions both
       * ways (OpFConvert, 115), and a literal that keeps its value as a
       * double - 0.000001 is 0x3EB0C6F7A0B5ED8D, not the float's
       * 9.99999997e-7 widened. SPIR-V only. */
      cur_stage = RSLC_STAGE_VERTEX;
      memset(&r, 0, sizeof(r));
      CHECK(compile(vs_double, RSLC_DST_SPIRV, 0, &o, &r, err, sizeof(err)));
      if (err[0])
         fprintf(stderr, "vs_double: %s\n", err);
      if (r.blob)
      {
         size_t   i;
         unsigned invariant = 0, wide = 0, exact = 0, converts = 0;
         uint32_t dbl = 0;
         for (i = 5; i < r.spirv_len && (r.spirv[i] >> 16); i += r.spirv[i] >> 16)
         {
            unsigned op = r.spirv[i] & 0xffffu, len = r.spirv[i] >> 16;
            if (op == 72 /* OpMemberDecorate */ && r.spirv[i + 2] == 0 && r.spirv[i + 3] == 18)
               invariant++;
            if (op == 22 /* OpTypeFloat */ && r.spirv[i + 2] == 64)
            {
               wide++;
               dbl = r.spirv[i + 1];
            }
            if (op == 43 /* OpConstant */ && len == 5 && r.spirv[i + 1] == dbl
                  && r.spirv[i + 3] == 0xA0B5ED8Du && r.spirv[i + 4] == 0x3EB0C6F7u)
               exact++;
            converts += op == 115;
         }
         CHECK(invariant == 1);
         CHECK(wide == 1 && exact == 1);
         CHECK(converts >= 4);
         CHECK(has_capability(r.spirv, r.spirv_len, 10));
         write_spirv(dir, "vs_double", &r);
         rslc_result_free(&r, &o);
      }
      memset(&r, 0, sizeof(r));
      CHECK(!compile(vs_double, RSLC_DST_GLSL, 450, &o, &r, err, sizeof(err)));
      CHECK(strstr(err, "SPIR-V") != NULL);
      cur_stage = RSLC_STAGE_FRAGMENT;
   }

   if (fails)
   {
      fprintf(stderr, "rslc_ext_test: %d failure(s)\n", fails);
      return 1;
   }
   printf("rslc_ext_test: ok\n");
   return 0;
}
