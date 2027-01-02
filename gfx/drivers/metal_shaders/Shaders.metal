/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018      - Stuart Carnie
 *  copyright (c) 2011-2021 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* File for Metal kernel and shader functions */

#include <metal_stdlib>
#include <simd/simd.h>

/* Including header shared between this Metal shader code and the C/ObjC code executing Metal API commands */
#import "../metal.h"

using namespace metal;

struct BloomVertex
{
   float4 position [[position]];
   float2 uv;
};

vertex BloomVertex bloom_vertex(uint id [[vertex_id]])
{
   BloomVertex out;
   out.uv = float2(id & 1, id >> 1);
   out.position = float4(out.uv * float2(2, -2) + float2(-1, 1), 0, 1);
   return out;
}

fragment float4 bloom_fragment(BloomVertex in [[stage_in]],
      texture2d<float> tex [[texture(0)]], constant float4 &p [[buffer(0)]])
{
   constexpr sampler linearSampler(coord::normalized, address::clamp_to_edge,
         filter::linear);
   float3 c = max(tex.sample(linearSampler, in.uv).rgb - p.z, 0.0);
   if (dot(p.xy, p.xy) > 0.0)
   {
      c *= 0.227027;
      c += (max(tex.sample(linearSampler, in.uv + p.xy * 1.384615).rgb - p.z, 0.0)
          + max(tex.sample(linearSampler, in.uv - p.xy * 1.384615).rgb - p.z, 0.0)) * 0.316216;
      c += (max(tex.sample(linearSampler, in.uv + p.xy * 3.230769).rgb - p.z, 0.0)
          + max(tex.sample(linearSampler, in.uv - p.xy * 3.230769).rgb - p.z, 0.0)) * 0.0702703;
   }
   return float4(c * p.w, 0);
}


#pragma mark - functions using projected coordinates

vertex ColorInOut basic_vertex_quad(uint vid [[vertex_id]],
                                   const device Uniforms &uniforms [[buffer(BufferIndexUniforms)]])
{
    ColorInOut out;
    out.texCoord = float2(vid & 1, 1 - (vid >> 1));
    out.position = uniforms.projectionMatrix * float4(out.texCoord, 0.0, 1.0);
    return out;
}

vertex ColorInOut basic_vertex_proj_tex(const Vertex in [[ stage_in ]],
                                        const device Uniforms &uniforms [[ buffer(BufferIndexUniforms) ]])
{
    ColorInOut out;
    out.position = uniforms.projectionMatrix * float4(in.position, 1.0);
    out.texCoord = in.texCoord;
    return out;
}

fragment float4 basic_fragment_proj_tex(ColorInOut in [[stage_in]],
                                        constant Uniforms & uniforms [[ buffer(BufferIndexUniforms) ]],
                                        texture2d<half> tex          [[ texture(TextureIndexColor) ]],
                                        sampler samp                 [[ sampler(SamplerIndexDraw) ]])
{
    half4 colorSample = tex.sample(samp, in.texCoord.xy);
    return float4(colorSample);
}

#pragma mark - functions for rendering sprites

vertex FontFragmentIn sprite_vertex(const SpriteVertex in [[ stage_in ]], const device Uniforms &uniforms [[ buffer(BufferIndexUniforms) ]])
{
    FontFragmentIn out;
    out.position = uniforms.projectionMatrix * float4(in.position, 0, 1);
    out.texCoord = in.texCoord;
    out.color    = in.color;
    return out;
}

fragment float4 sprite_fragment_a8(FontFragmentIn  in  [[ stage_in ]],
                              texture2d<half> tex [[ texture(TextureIndexColor) ]],
                              sampler samp        [[ sampler(SamplerIndexDraw) ]])
{
    half4 colorSample = tex.sample(samp, in.texCoord.xy);
    return float4(in.color.rgb, in.color.a * colorSample.r);
}

/* 16-bit coverage sibling: identical math, float sampler so the
 * R16Unorm atlas is not quantized to half precision (~11 bits). */
fragment float4 sprite_fragment_a16(FontFragmentIn  in  [[ stage_in ]],
                              texture2d<float> tex [[ texture(TextureIndexColor) ]],
                              sampler samp         [[ sampler(SamplerIndexDraw) ]])
{
    float4 colorSample = tex.sample(samp, in.texCoord.xy);
    return float4(in.color.rgb, in.color.a * colorSample.r);
}

#pragma mark - functions for rendering sprites

vertex FontFragmentIn stock_vertex(const SpriteVertex in [[ stage_in ]], const device Uniforms &uniforms [[ buffer(BufferIndexUniforms) ]])
{
    FontFragmentIn out;
    out.position = uniforms.projectionMatrix * float4(in.position, 0, 1);
    out.texCoord = in.texCoord;
    out.color    = in.color;
    return out;
}

fragment float4 stock_fragment(FontFragmentIn  in  [[ stage_in ]],
                              texture2d<float> tex [[ texture(TextureIndexColor) ]],
                              sampler samp         [[ sampler(SamplerIndexDraw) ]])
{
    float4 colorSample = tex.sample(samp, in.texCoord.xy);
    return colorSample * in.color;
}

#include "../xmb_plastic.h"
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define XMB_SAMPLE(p) tex.sample(samp, p)
fragment float4 xmb_plastic_fragment(FontFragmentIn in [[stage_in]],
      texture2d<float> tex [[texture(TextureIndexColor)]],
      sampler samp [[sampler(SamplerIndexDraw)]])
{
   float2 uv = in.texCoord.xy;
   float4 tint = in.color;
   XMB_PLASTIC_SAMPLE
   XMB_PLASTIC_LIGHT
   XMB_PLASTIC_COLOR
   return plastic;
}
#define dFdx dfdx
#define dFdy dfdy
#define XMB_COVERAGE(p) XMB_SAMPLE(p).r
fragment float4 xmb_font_fragment(FontFragmentIn in [[stage_in]],
      texture2d<float> tex [[texture(TextureIndexColor)]],
      sampler samp [[sampler(SamplerIndexDraw)]])
{
   float2 uv = in.texCoord.xy;
   float4 tint = in.color;
   XMB_FONT_SAMPLE
   XMB_FONT_LIGHT
   XMB_FONT_COLOR
   return plastic;
}
#undef XMB_COVERAGE
#undef dFdx
#undef dFdy
#undef XMB_SAMPLE
#undef vec2
#undef vec3
#undef vec4

#pragma mark - filter kernels

static inline half4 bgra4444_to_half4(ushort pix)
{
   return half4(half((pix >> 4) & 0xf), half((pix >> 8) & 0xf),
         half((pix >> 12) & 0xf), half(pix & 0xf)) / 15.0h;
}

static inline half4 rgb565_to_half4(ushort pix)
{
   return half4(half((pix >> 11) & 0x1f) / 31.0h, half((pix >> 5) & 0x3f) / 63.0h,
         half(pix & 0x1f) / 31.0h, 1.0h);
}

/* Pixels where they lie in a buffer. source: the first one, how many there
 * are from one row to the next, the width and the height. */
kernel void convert_bgra4444_buffer(device const ushort            *in     [[ buffer(0) ]],
                                    constant uint4                 &source [[ buffer(1) ]],
                                    texture2d<half, access::write>  out    [[ texture(0) ]],
                                    uint2                           gid    [[ thread_position_in_grid ]])
{
   if (gid.x < source.z && gid.y < source.w)
      out.write(bgra4444_to_half4(in[source.x + gid.y * source.y + gid.x]), gid);
}

kernel void convert_rgb565_buffer(device const ushort            *in     [[ buffer(0) ]],
                                  constant uint4                 &source [[ buffer(1) ]],
                                  texture2d<half, access::write>  out    [[ texture(0) ]],
                                  uint2                           gid    [[ thread_position_in_grid ]])
{
   if (gid.x < source.z && gid.y < source.w)
      out.write(rgb565_to_half4(in[source.x + gid.y * source.y + gid.x]), gid);
}

kernel void convert_bgra4444_to_bgra8888(texture2d<ushort, access::read> in  [[ texture(0) ]],
                                         texture2d<half, access::write>  out [[ texture(1) ]],
                                         uint2                           gid [[ thread_position_in_grid ]])
{
   ushort pix  = in.read(gid).r;
   uchar4 pix2 = uchar4(
                        extract_bits(pix,  4, 4),
                        extract_bits(pix,  8, 4),
                        extract_bits(pix, 12, 4),
                        extract_bits(pix,  0, 4)
                        );

   out.write(half4(pix2) / 15.0, gid);
}

kernel void convert_rgb565_to_bgra8888(texture2d<ushort, access::read> in  [[ texture(0) ]],
                                       texture2d<half, access::write>  out [[ texture(1) ]],
                                       uint2                           gid [[ thread_position_in_grid ]])
{
   ushort pix  = in.read(gid).r;
   uchar4 pix2 = uchar4(
                        extract_bits(pix, 11, 5),
                        extract_bits(pix,  5, 6),
                        extract_bits(pix,  0, 5),
                        0xf
                        );

   out.write(half4(pix2) / half4(0x1f, 0x3f, 0x1f, 0xf), gid);
}

#pragma mark - ribbon simple

namespace ribbon {

float iqhash(float n)
{
  return fract(sin(n) * 43758.5453);
}

float noise(float3 x)
{
  float3 p = floor(x);
  float3 f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  float n = p.x + p.y * 57.0 + 113.0 * p.z;
  return mix(mix(mix(iqhash(n), iqhash(n + 1.0), f.x),
                 mix(iqhash(n + 57.0), iqhash(n + 58.0), f.x), f.y),
             mix(mix(iqhash(n + 113.0), iqhash(n + 114.0), f.x),
                 mix(iqhash(n + 170.0), iqhash(n + 171.0), f.x), f.y), f.z);
}

}

#pragma mark - ribbon simple

vertex FontFragmentIn ribbon_simple_vertex(const SpriteVertex in [[ stage_in ]], const device Uniforms &constants [[ buffer(BufferIndexUniforms) ]])
{
   float4 t = (constants.projectionMatrix * float4(in.position, 0, 1));

   float3 v = float3(t.x, 0.0, 1.0-t.y);
   float3 v2 = v;

   v2.x = v2.x + constants.time / 2.0;
   v2.z = v.z * 3.0;
   v.y = cos((v.x + v.z / 3.0 + constants.time) * 2.0) / 10.0 + ribbon::noise(v2.xyz) / 4.0;
   v.y = -v.y;

   FontFragmentIn out;
   out.position = float4(v, 1.0);
   return out;
}

fragment float4 ribbon_simple_fragment()
{
   return float4(0.05, 0.05, 0.05, 1.0);
}

#pragma mark - ribbon

typedef struct
{
   vector_float4 position [[position]];
   vector_float4 vEC;
} RibbonOutIn;

#include "../menu_ribbon_shader.h"
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define RIBBON_PARAMS constant float4 *Ribbon,
#define RIBBON_OUT thread float4 &
RIBBON_VERTEX
RIBBON_FRAGMENT
#undef RIBBON_OUT
#undef RIBBON_PARAMS
#undef vec2
#undef vec3
#undef vec4

vertex RibbonOutIn ribbon_vertex(const SpriteVertex in [[ stage_in ]],
      constant float4 *ribbon [[ buffer(BufferIndexRibbon) ]])
{
   RibbonOutIn out;
   ribbon_vertex(float2(in.position.x, 1.0-in.position.y),
         ribbon, out.position, out.vEC);
   return out;
}

fragment float4 ribbon_fragment(RibbonOutIn in [[ stage_in ]])
{
   return ribbon_fragment(in.vEC);
}


#pragma mark - snow

/* scale: [1.0 .. 10.0], density: [0.01 .. 1.0], speed: [0.1 .. 1.0].
 * Arguments, which the compiler folds, and not function constants, which
 * would take macOS 10.12 and iOS 10. */

namespace snow
{

float rand(float2 co)
{
   return fract(sin(dot(co.xy, float2(12.9898, 78.233))) * 43758.5453);
}

float dist_func(float2 distv, float base_scale)
{
   float dist = sqrt((distv.x * distv.x) + (distv.y * distv.y)) * (40.0 / base_scale);
   dist = clamp(dist, 0.0, 1.0);
   return cos(dist * (3.14159265358 * 0.5)) * 0.5;
}

float random_dots(float2 co, float base_scale, float density)
{
   float part = 1.0 / 20.0;
   float2 cd = floor(co / part);
   cd -= 256.0 * floor(cd / 256.0);
   float p = rand(cd);

   if (p > 0.005 * (density * 40.0))
      return 0.0;

   float2 dpos = (float2(fract(p * 2.0) , p) + float2(2.0, 2.0)) * 0.25;

   float2 cellpos = fract(co / part);
   float2 distv = (cellpos - dpos);

   return dist_func(distv, base_scale);
}

float snow(float2 pos, float time, float scale, float base_scale, float density)
{
   // add wobble
   pos.x += cos(pos.y * 1.2 + time * 3.14159 * 2.0 + 1.0 / scale) / (8.0 / scale) * 4.0;
   // add gravity: the cells repeat every 256 (12.8 of
   // pos / scale), so the fall wraps there without a seam,
   // and the offset stays small however long it has run
   float2 fall = time * float2(-0.5, 1.0) * 4.0;
   pos += (fall - 12.8 * floor(fall / 12.8)) * scale;
   return random_dots(pos / scale, base_scale, density) * (scale * 0.5 + 0.5);
}

float4 layers(float2 position, const device Uniforms &constants,
      float base_scale, float density, float speed)
{
   float tim = constants.time * 0.4 * speed;
   float2 pos = position / constants.outputSize.xx;
   pos.y = 1.0 - pos.y; // Flip Y
   float a = 0.0;
   // Each of these is a layer of snow
   // Remove some for better performance
   // Changing the scale (3rd value) will mess with the looping
   a += snow(pos, tim, 1.0,   base_scale, density);
   a += snow(pos, tim, 0.7,   base_scale, density);
   a += snow(pos, tim, 0.6,   base_scale, density);
   a += snow(pos, tim, 0.5,   base_scale, density);
   a += snow(pos, tim, 0.4,   base_scale, density);
   a += snow(pos, tim, 0.3,   base_scale, density);
   a += snow(pos, tim, 0.25,  base_scale, density);
   a += snow(pos, tim, 0.125, base_scale, density);
   a = a * min(pos.y * 4.0, 1.0);
   return float4(1.0, 1.0, 1.0, a);
}

}

fragment float4 snow_simple_fragment(FontFragmentIn        in         [[ stage_in ]],
                                     const device Uniforms &constants [[ buffer(BufferIndexUniforms) ]])
{
   return snow::layers(in.position.xy, constants, 1.25, 0.50, 0.15);
}

fragment float4 snow_fragment(FontFragmentIn        in         [[ stage_in ]],
                              const device Uniforms &constants [[ buffer(BufferIndexUniforms) ]])
{
   return snow::layers(in.position.xy, constants, 3.50, 0.70, 0.25);
}

fragment float4 bokeh_fragment(FontFragmentIn        in         [[ stage_in ]],
                               const device Uniforms &constants [[ buffer(BufferIndexUniforms) ]])
{
    float speed = constants.time * 4.0;
    float2 uv = -1.0 + 2.0 * in.position.xy / constants.outputSize;
    uv.y = -uv.y; /* Flip Y to match Vulkan's yflip */
    uv.x *= constants.outputSize.x / constants.outputSize.y;
    float3 color = float3(0.0);

    for( int i=0; i < 8; i++ )
    {
        float  pha = sin(float(i) * 546.13 + 1.0) * 0.5 + 0.5;
        float  siz = pow(sin(float(i) * 651.74 + 5.0) * 0.5 + 0.5, 4.0);
        float  pox = sin(float(i) * 321.55 + 4.1) * constants.outputSize.x / constants.outputSize.y;
        float  rad = 0.1 + 0.5 * siz + sin(pha + siz) / 4.0;
        float2 pos = float2(pox + sin(speed / 15. + pha + siz), - 1.0 - rad + (2.0 + 2.0 * rad) * fract(pha + 0.3 * (speed / 7.) * (0.2 + 0.8 * siz)));
        float  dis = length(uv - pos);
        if (dis < rad)
        {
            float3 col = mix(float3(0.194 * sin(speed / 6.0) + 0.3, 0.2, 0.3 * pha), float3(1.1 * sin(speed / 9.0) + 0.3, 0.2 * pha, 0.4), 0.5 + 0.5 * sin(float(i)));
            color +=  col.zyx * (1.0 - smoothstep(rad * 0.15, rad, dis));
        }
    }
    color *= sqrt(1.5 - 0.5 * length(uv));
    return float4(color.r, color.g, color.b , 0.5);
}

namespace snowflake {

float rand_float(float x)
{
   return snow::rand(float2(x, 1.0));
}

float snow(float3 pos, float2 uv, float o, float atime)
{
   float2 d   = (pos.xy - uv);
   float a    = atan(d.y / d.x) + sin(atime*1.0 + o) * 10.0;

   float dist = d.x*d.x + d.y*d.y;

   if (dist < pos.z/400.0)
   {
      float col = 0.0;
      if (sin(a * 8.0) < 0.0)
         col = 1.0;
      if (dist < pos.z/800.0)
         col += 1.0;
      return col * pos.z;
   }

   return 0.0;
}

float col(float2 c, const device Uniforms &constants)
{
   float color = 0.0;
   float atime = (constants.time + 1.0) / 4.0;

   for (int i = 1; i < 15; i++)
   {
      float o = rand_float(float(i) / 3.0) * 15.0;
      float z = rand_float(float(i) + 13.0);
      float x = 1.8 - (3.6) * (rand_float(floor((constants.time*((z + 1.0) / 2.0) +o) / 2.0)) + sin(constants.time * o /1000.0) / 10.0);
      float y = 1.0 - fmod((constants.time * ((z + 1.0)/2.0)) + o, 2.0);

      color += snow(float3(x,y,z), c, o, atime);
   }

   return color;
}

}

fragment float4 snowflake_fragment(FontFragmentIn        in         [[ stage_in ]],
                                   const device Uniforms &constants [[ buffer(BufferIndexUniforms) ]])
{
   float2 uv = in.position.xy / constants.outputSize.xy;
   uv = uv * 2.0 - 1.0;
   float2 p = uv;
   p.x *= constants.outputSize.x / constants.outputSize.y;
   p.y = -p.y; /* Flip Y so snowflakes fall down */

   float c = snowflake::col(p, constants);
   return float4(c,c,c,c);
}

#pragma mark - HDR composite pass
/* Ported from gfx/drivers/vulkan_shaders/hdr_common.glsl + hdr.frag + hdr_tonemap.frag.
 * Keep the math identical to the Vulkan path so shader presets that were
 * authored and tuned against the Vulkan HDR pipeline look the same on Metal. */

namespace hdr
{
   /* Matches HDRUniforms in metal.h. MSL lays out constant buffers
    * with std140-compatible rules here (float4 / matrix aligned to 16 bytes),
    * so the fields line up with the CPU-side struct without manual padding
    * beyond what metal.h already declares. */

   constant float kMaxNitsFor2084  = 10000.0f;
   constant float kscRGBWhiteNits  = 80.0f;
   constant float kEpsilon         = 0.0001f;

   /* Expanded Rec.709 -> Rec.2020 colour rotations.
    * Note: MSL stores matrices column-major, but we are multiplying as
    * (mat * vec) using the GLSL-native (vec * mat) convention from the
    * reference shader.  To keep the result bit-identical to the Vulkan
    * path, we feed the transposed data into the MSL matrix — that way
    * `v * M` in GLSL maps to `M * v` here with the same result. */
   constant float3x3 k709to2020 = float3x3(
      float3(0.6274040f, 0.0690970f, 0.0163916f),
      float3(0.3292820f, 0.9195400f, 0.0880132f),
      float3(0.0433136f, 0.0113612f, 0.8955950f));

   constant float3x3 k2020to709 = float3x3(
      float3( 1.6604910f, -0.1245505f, -0.0181508f),
      float3(-0.5876411f,  1.1328999f, -0.1005789f),
      float3(-0.0728499f, -0.0083494f,  1.1187297f));

   constant float3x3 kP3to2020 = float3x3(
      float3( 0.753833f,  0.045744f, -0.001210f),
      float3( 0.198597f,  0.941777f,  0.017602f),
      float3( 0.047570f,  0.012479f,  0.983609f));

   constant float3x3 kExpanded709to2020 = float3x3(
      float3( 0.6274040f,  0.0457456f, -0.00121055f),
      float3( 0.3292820f,  0.9417770f,  0.01760410f),
      float3( 0.0433136f,  0.0124772f,  0.98360700f));

   constant float3x3 k2020toExpanded709 = float3x3(
      float3( 1.6353500f, -0.0794803f,  0.00343516f),
      float3(-0.5705700f,  1.0898000f, -0.02020700f),
      float3(-0.0647755f, -0.0103244f,  1.01677000f));

   inline float3 LinearToST2084(float3 v)
   {
      float3 a = pow(abs(v), float3(0.1593017578f));
      return pow((0.8359375f + 18.8515625f * a) / (1.0f + 18.6875f * a),
                 float3(78.84375f));
   }

   inline float3 ST2084ToLinear(float3 v)
   {
      float3 a = pow(abs(v), float3(1.0f / 78.84375f));
      return pow(abs(max(a - 0.8359375f, 0.0f)
                     / (18.8515625f - 18.6875f * a)),
                 float3(1.0f / 0.1593017578f));
   }

   /* Normalised linear -> display-nits scene value. */
   inline float3 CalcHDRSceneValue(float3 nits, float brightnessNits)
   {
      return nits * (kMaxNitsFor2084 / brightnessNits);
   }

   /* HDR10 PQ -> linear BT.709 SDR (used by the tonemap/readback path). */
   inline float3 HDR10ToLinear(float3 hdr10,
                               float brightnessNits,
                               uint expandGamut)
   {
      float3 normalisedLinear = ST2084ToLinear(hdr10);
      float3 rec2020          = CalcHDRSceneValue(normalisedLinear, brightnessNits);
      float3 hdr              = k2020to709 * rec2020;
      if (expandGamut == 1u)
         hdr = k2020toExpanded709 * rec2020;
      return hdr;
   }

   /* HDR10 PQ (BT.2020) -> scRGB (BT.709, 1.0 = 80 nits). */
   inline float3 HDR10ToscRGB(float3 hdr10)
   {
      float3 linear10k = ST2084ToLinear(hdr10);
      float3 linear709 = k2020to709 * linear10k;
      return linear709 * (kMaxNitsFor2084 / kscRGBWhiteNits);
   }

   /* Forward (SDR -> HDR) inverse tonemap, Reinhard-like.  Used when the
    * incoming picture is SDR-linear and we need to lift it into a higher
    * display range.  Matches hdr_common.glsl::InverseTonemap. */
   inline float3 InverseTonemap(float3 sdrLinear,
                                float maxNits,
                                float paperWhiteNits)
   {
      float inputVal = max(sdrLinear.r, max(sdrLinear.g, sdrLinear.b));
      if (inputVal < kEpsilon)
         return sdrLinear;
      float peakRatio    = maxNits / paperWhiteNits;
      float denom        = max(1.0f - inputVal * (1.0f - (1.0f / peakRatio)),
                               kEpsilon);
      float tonemapped   = inputVal / denom;
      return sdrLinear * (tonemapped / inputVal);
   }

   /* Forward HDR->SDR tonemap (used for the readback path). */
   inline float3 Tonemap(float3 hdrLinear,
                         float maxNits,
                         float paperWhiteNits)
   {
      float inputVal = max(hdrLinear.r, max(hdrLinear.g, hdrLinear.b));
      if (inputVal < kEpsilon)
         return hdrLinear;
      float peakRatio = maxNits / paperWhiteNits;
      float k         = 1.0f - (1.0f / peakRatio);
      return hdrLinear / (1.0f + inputVal * k);
   }

   /* sRGB EOTF / OETF. */
   inline float3 sRGBToLinear(float3 c)
   {
      return pow(max(c, float3(0.0f)), float3(2.4f));
   }

   inline float3 LinearToSRGB(float3 c)
   {
      float3 clamped = clamp(c, float3(0.0f), float3(1.0f));
      float3 lo      = clamped * 12.92f;
      float3 hi      = 1.055f * pow(clamped, float3(1.0f / 2.4f)) - 0.055f;
      return select(hi, lo, clamped <= float3(0.0031308f));
   }

   /* Gamut rotation for the forward HDR path.  Mirrors hdr.frag::To2020.
    *    0 accurate   -> true Rec.709 -> Rec.2020
    *    1 expanded   -> slightly wider than 709, gentle boost
    *    2 wide       -> DCI-P3 -> Rec.2020
    *    3 super      -> pass through (interpreted as 2020 later -> big boost) */
   inline float3 To2020(float3 sdrLinear, uint gamut)
   {
      float3 result;
      if (gamut == 0u)
         result = k709to2020          * sdrLinear;
      else if (gamut == 1u)
         result = kExpanded709to2020 * sdrLinear;
      else if (gamut == 2u)
         result = kP3to2020           * sdrLinear;
      else
         result = sdrLinear;
      return max(result, float3(0.0f));
   }

   inline float3 HDR10Encode(float3 hdrLinear, float brightnessNits)
   {
      float3 pq = hdrLinear * (brightnessNits / kMaxNitsFor2084);
      return LinearToST2084(max(pq, float3(0.0f)));
   }
} /* namespace hdr */

/* CRT scanline + subpixel mask generator.
 * Ported from hdr.frag::{ScanlineColour, GenerateScanline, Scanlines}.
 * Used when OutputSize.y is large enough and Scanlines uniform is set,
 * giving shader presets a CRT-mask path that lives in HDR space. */
namespace hdr_crt
{
   constant float  kBeamWidth            = 0.5f;
   constant uint   kFirstChannelShift    = 2u;

   constant uint   kRedId                = 0u;
   constant uint   kGreenId              = 1u;
   constant uint   kBlueId               = 2u;

   constant uint   kRed                  = (1u | (kRedId   << kFirstChannelShift));
   constant uint   kGreen                = (1u | (kGreenId << kFirstChannelShift));
   constant uint   kBlue                 = (1u | (kBlueId  << kFirstChannelShift));
   constant uint   kBlack                = 0u;

   constant uint   kRGBX                 = ((kRed  << 0u)
                                           | (kGreen << 4u)
                                           | (kBlue  << 8u)
                                           | (kBlack << 12u));
   constant uint   kRBGX                 = ((kRed  << 0u)
                                           | (kBlue  << 4u)
                                           | (kGreen << 8u)
                                           | (kBlack << 12u));
   constant uint   kBGRX                 = ((kBlue << 0u)
                                           | (kGreen << 4u)
                                           | (kRed   << 8u)
                                           | (kBlack << 12u));

   /* Fixed CRT-geometry constants — match hdr.frag. */
   constant float  k_crt_h_size                        = 1.0f;
   constant float  k_crt_v_size                        = 1.0f;
   constant float  k_crt_h_cent                        = 0.0f;
   constant float  k_crt_v_cent                        = 0.0f;
   constant float  k_crt_pin_phase                     = 0.0f;

   constant float  k_crt_red_vertical_convergence      = 0.0f;
   constant float  k_crt_red_horizontal_convergence    = 0.0f;
   constant float  k_crt_red_scanline_min              = 0.45f;
   constant float  k_crt_red_scanline_max              = 0.90f;
   constant float  k_crt_red_scanline_attack           = 0.60f;
   constant float  k_crt_red_beam_sharpness            = 1.30f;
   constant float  k_crt_red_beam_attack               = 1.00f;

   constant float4 kFallOffControlPoints  = float4(0.0f, 0.0f, 0.0f, 1.0f);
   constant float4 kAttackControlPoints   = float4(0.0f, 1.0f, 1.0f, 1.0f);

   constant float4x4 kCubicBezier = float4x4(
      float4( 1.0f,  0.0f,  0.0f,  0.0f),
      float4(-3.0f,  3.0f,  0.0f,  0.0f),
      float4( 3.0f, -6.0f,  3.0f,  0.0f),
      float4(-1.0f,  3.0f, -3.0f,  1.0f));

   constant float3 kColourMask[3] = {
      float3(1.0f, 0.0f, 0.0f),
      float3(0.0f, 1.0f, 0.0f),
      float3(0.0f, 0.0f, 1.0f)
   };

   inline float3 SampleLinear(texture2d<float> src, sampler samp, float2 uv)
   {
      float4 sdr = src.sample(samp, uv);
      return pow(abs(sdr.rgb), float3(2.4f));
   }

   inline float Bezier(float t0, float4 cp)
   {
      float4 t = float4(1.0f, t0, t0 * t0, t0 * t0 * t0);
      return dot(t, kCubicBezier * cp);
   }

   inline float4 BeamControlPoints(float beamAttack, bool falloff)
   {
      float innerAttack = clamp(beamAttack, 0.0f, 1.0f);
      float outerAttack = clamp(beamAttack - 1.0f, 0.0f, 1.0f);
      return falloff
         ? kFallOffControlPoints + float4(0.0f, outerAttack, innerAttack, 0.0f)
         : kAttackControlPoints   - float4(0.0f, innerAttack, outerAttack, 0.0f);
   }

   /* Linear-Rec.709 beam trace for a single scanline pair. */
   inline float3 ScanlineColour(
         texture2d<float> src, sampler samp,
         float2 texCoord, float2 sourceSize, float scanlineSize,
         float sourceTexCoordX, float narrowedSourcePixelOffset,
         float verticalConvergence, float beamAttack,
         float scanlineMin, float scanlineMax, float scanlineAttack,
         float verticalBias)
   {
      float currentY   = (texCoord.y * sourceSize.y) - verticalConvergence;
      float centerLine = floor(currentY) + 0.5f + verticalBias;
      float distToLine = currentY - centerLine;

      if (fabs(distToLine) > 1.5f)
         return float3(0.0f);

      float  sourceY = centerLine / sourceSize.y;
      float2 uv0     = float2(sourceTexCoordX,                         sourceY);
      float2 uv1     = float2(sourceTexCoordX + (1.0f / sourceSize.x), sourceY);

      float3 signal0 = SampleLinear(src, samp, uv0);
      float3 signal1 = SampleLinear(src, samp, uv1);

      float3 result  = float3(0.0f);

      float beamWidthAdj    = kBeamWidth / scanlineSize;
      float rawDist         = fabs(distToLine) - beamWidthAdj;
      float distAdjusted    = max(0.0f, rawDist);
      float effectiveDist   = distAdjusted * 2.0f;

      for (int ch = 0; ch < 3; ++ch)
      {
         float horizInterp     = Bezier(
            narrowedSourcePixelOffset,
            BeamControlPoints(beamAttack, signal0[ch] > signal1[ch]));

         float signalChannel   = mix(signal0[ch], signal1[ch], horizInterp);
         float signalStrength  = clamp(signalChannel, 0.0f, 1.0f);

         float beamWidth       = mix(scanlineMin, scanlineMax, signalStrength);
         float chanDist        = clamp(effectiveDist / beamWidth, 0.0f, 1.0f);

         float4 chanCP         = float4(1.0f, 1.0f,
                                        signalStrength * scanlineAttack, 0.0f);
         float  luminance      = Bezier(chanDist, chanCP);

         result[ch] = luminance * signalChannel;
      }

      return result;
   }

   inline float3 GenerateScanline(
         texture2d<float> src, sampler samp,
         float2 texCoord, float2 sourceSize, float scanlineSize,
         float horizontalConvergence, float verticalConvergence,
         float beamSharpness, float beamAttack,
         float scanlineMin, float scanlineMax, float scanlineAttack)
   {
      float currentX           = (texCoord.x * sourceSize.x) - horizontalConvergence;
      float currentCenterX     = floor(currentX) + 0.5f;
      float sourceTexCoordX    = currentCenterX / sourceSize.x;
      float sourcePixelOffset  = fract(currentX);
      float narrowedOffset     = clamp(((sourcePixelOffset - 0.5f) * beamSharpness) + 0.5f,
                                       0.0f, 1.0f);

      return ScanlineColour(src, samp,
                            texCoord, sourceSize, scanlineSize, sourceTexCoordX,
                            narrowedOffset, verticalConvergence, beamAttack,
                            scanlineMin, scanlineMax, scanlineAttack,
                            0.0f);
   }

   /* Returns linear-Rec.709 scanline colour with the subpixel mask already
    * applied in the output colour-space.  Caller takes care of the final
    * PQ / scRGB encode. */
   inline float3 Scanlines(texture2d<float> src, sampler samp,
                           float2 texcoord,
                           constant HDRUniforms &u)
   {
      float2 sourceSize   = u.SourceSize.xy;
      float2 outputSize   = u.OutputSize.xy;

      float2 scanlineCoord = texcoord - float2(0.5f);
      scanlineCoord        = scanlineCoord
         * float2(1.0f + (k_crt_pin_phase * scanlineCoord.y), 1.0f);
      scanlineCoord        = scanlineCoord * float2(k_crt_h_size, k_crt_v_size);
      scanlineCoord        = scanlineCoord + float2(0.5f);
      scanlineCoord        = scanlineCoord
         + float2(k_crt_h_cent, k_crt_v_cent) / outputSize;

      float2 currentPos   = texcoord * outputSize;
      uint   mask_idx     = uint(floor(fmod(currentPos.x, 4.0f)));
      uint   rgbMask      = (u.SubpixelLayout == 0u) ? kRGBX
                          : (u.SubpixelLayout == 1u) ? kRBGX
                          : kBGRX;
      uint   colour_mask  = (rgbMask >> (mask_idx * 4u)) & 0xFu;

      float  scanlineSize = outputSize.y / sourceSize.y;

      float3 scanlineColour = GenerateScanline(
         src, samp,
         scanlineCoord,
         sourceSize,
         scanlineSize,
         k_crt_red_horizontal_convergence,
         k_crt_red_vertical_convergence,
         k_crt_red_beam_sharpness,
         k_crt_red_beam_attack,
         k_crt_red_scanline_min,
         k_crt_red_scanline_max,
         k_crt_red_scanline_attack);

      float3 linear_709 = max(scanlineColour, float3(0.0f));

      uint   channelCount = colour_mask & 3u;
      float3 mask         = float3(0.0f);
      if (channelCount > 0u)
      {
         uint ch0 = (colour_mask >> kFirstChannelShift) & 3u;
         mask = kColourMask[ch0];
      }

      if (u.HDRMode == 2u)
      {
         /* scRGB output — mask in linear Rec.709. */
         float3 linear_2020 = hdr::To2020(linear_709, u.ExpandGamut);
         float3 linear_scrgb = hdr::k2020to709 * linear_2020;
         return linear_scrgb * mask;
      }
      /* HDR10 output — mask in Rec.2020 post-inverse-tonemap. */
      float3 linear_2020 = hdr::To2020(linear_709, u.ExpandGamut);
      float3 hdr_2020    = hdr::InverseTonemap(linear_2020,
                                               u.BrightnessNits,
                                               u.BrightnessNits);
      return hdr_2020 * mask;
   }
} /* namespace hdr_crt */

/* Full-screen quad vertex shader for the composite/tonemap passes.  Takes a
 * bare 4-vertex triangle strip in clip-space and emits UVs; no MVP needed. */
typedef struct
{
   float4 position [[position]];
   float2 texCoord;
} HDRVertexOut;

constant float4 kHDRQuadPositions[4] = {
   float4(-1.0f,  1.0f, 0.0f, 1.0f),
   float4( 1.0f,  1.0f, 0.0f, 1.0f),
   float4(-1.0f, -1.0f, 0.0f, 1.0f),
   float4( 1.0f, -1.0f, 0.0f, 1.0f)
};

constant float2 kHDRQuadUVs[4] = {
   float2(0.0f, 0.0f),
   float2(1.0f, 0.0f),
   float2(0.0f, 1.0f),
   float2(1.0f, 1.0f)
};

vertex HDRVertexOut hdr_composite_vertex(uint vid [[vertex_id]])
{
   HDRVertexOut out;
   out.position = kHDRQuadPositions[vid];
   out.texCoord = kHDRQuadUVs[vid];
   return out;
}

/* Sample helper: texture is assumed to carry SDR in sRGB-gamma space (2.4
 * approximation matches the Vulkan shader).  Only used when the shader
 * chain produced SDR output, i.e. not on the shader-emitted-HDR paths. */
inline float4 hdr_sample_sdr_linear(texture2d<float> src,
                                    sampler          samp,
                                    float2           uv)
{
   float4 sdr        = src.sample(samp, uv);
   float3 sdr_linear = pow(abs(sdr.rgb), float3(2.4f));
   return float4(sdr_linear, sdr.a);
}


/* An RGBA16Float texture is linear scRGB: 1.0 is 80 nits, the 709
 * primaries. Drawn into the HDR UI overlay, which the menu composite
 * pass shows as To2020(v^2.4) at PaperWhiteNits (the menu nits), scRGB
 * and HDR10 alike: this writes the exact inverse of that, so the
 * composite shows the texture at the luminance it was graded at; above
 * menu white v is above 1.0, which the RGBA16Float overlay keeps. The
 * composite's To2020 clamps at zero, so a colour outside the chosen
 * gamut is clamped to it. params.x is the menu nits, params.y the
 * composite's ExpandGamut. The inverse matrices are those of To2020,
 * stored as columns as hdr:: stores its own. */
fragment float4 stock_fragment_linear(FontFragmentIn  in     [[ stage_in ]],
                                      texture2d<float> tex   [[ texture(TextureIndexColor) ]],
                                      sampler samp           [[ sampler(SamplerIndexDraw) ]],
                                      constant float4 &params [[ buffer(0) ]])
{
   const float3x3 kExpanded2020to709 = float3x3(
      float3( 1.635346f,  -0.0794803f,  0.0034352f),
      float3(-0.5705700f,  1.0898049f, -0.0202070f),
      float3(-0.0647755f, -0.0103244f,  1.0167713f));
   const float3x3 k2020toP3 = float3x3(
      float3( 1.3435784f, -0.0652977f,  0.0028213f),
      float3(-0.2821792f,  1.0757882f, -0.0195987f),
      float3(-0.0613991f, -0.0104905f,  1.0167763f));
   float4 smp   = tex.sample(samp, in.texCoord.xy);
   float3 lin   = in.color.rgb * smp.rgb;
   float  a     = in.color.a * smp.a;
   float3 c2020 = hdr::k709to2020
      * (lin * (hdr::kscRGBWhiteNits / max(params.x, 1.0f)));
   uint   g     = (uint)params.y;
   float3 x     = (g == 0u) ? hdr::k2020to709 * c2020
                : (g == 1u) ? kExpanded2020to709 * c2020
                : (g == 2u) ? k2020toP3 * c2020
                : c2020;
   return float4(pow(max(x, float3(0.0f)), float3(1.0f / 2.4f)), a);
}

/* Forward HDR composite.
 *
 * Covers the FULL drawable with a quad.  Inside the core-video viewport
 * rect (CoreViewport uniform), the source is HDR-encoded and shown;
 * outside the viewport rect, the fragment emits fully-transparent black
 * so the drawable's clear colour (or previous contents, if blending is
 * enabled upstream) is preserved.
 *
 * This shader is used in two modes by the driver:
 *
 *   1. Core composite pass.  Source is the core video / shader chain
 *      output.  Blending disabled on the pipeline: the drawable just
 *      got cleared, and we want the fragment to *replace* drawable
 *      contents inside the core rect.  Outside the core rect the
 *      fragment emits alpha=0 and since blending is off we write
 *      (0,0,0,0) which matches the clear colour — safe.
 *
 *      Actually, cleaner: blending is OFF, so we'd clobber the clear
 *      colour outside the rect.  To avoid that, the driver uses the
 *      viewport-scissor hint via the Scissor Metal API instead — or
 *      we set alpha=0 and rely on the clear being (0,0,0,0) too.  The
 *      driver sets a scissor rect equal to CoreViewport for the core
 *      pass so this fragment only runs inside the rect.
 *
 *   2. Menu composite pass.  Source is the BGRA8 SDR overlay offscreen.
 *      Blending ENABLED on the pipeline (SRC_ALPHA / ONE_MINUS_SRC_ALPHA).
 *      The SDR shader path (HDRMode == 1 with InverseTonemap+HDR10, or
 *      HDRMode == 2 without them, driven by the menu-specific uniforms
 *      set by the driver) encodes the SDR overlay to the drawable's
 *      HDR colour space with the overlay's alpha preserved, and Metal's
 *      blending unit alpha-blends it over the already-written core.
 *
 * HDRMode values match the Vulkan reference:
 *   3 — source is shader-emitted PQ HDR10, swapchain is scRGB (convert)
 *   2 — swapchain is scRGB; source is SDR (inverse_tonemap+hdr10 off) or HDR16
 *   1 — swapchain is HDR10 PQ; source is SDR (inverse_tonemap+hdr10 on) or PQ
 */
/* Movie sources are linear scRGB independently of core/shader HDR flags.
 * Existing HDRUniforms layout and core composite semantics remain unchanged. */
fragment float4 hdr_movie_fragment(
      HDRVertexOut in [[ stage_in ]],
      constant HDRUniforms &u [[ buffer(0) ]],
      texture2d<float> src [[ texture(0) ]],
      sampler samp [[ sampler(0) ]])
{
   float2 frag_px    = in.position.xy;
   float2 vp_origin  = u.CoreViewport.xy;
   float2 vp_size    = u.CoreViewport.zw;
   float2 core_uv    = (frag_px - vp_origin) / vp_size;
   bool   in_rect    =    all(core_uv >= float2(0.0f))
                       && all(core_uv <= float2(1.0f));

   if (!in_rect)
      return float4(0.0f, 0.0f, 0.0f, 0.0f);

   /* Rotate sampling coordinates for rotated content (TATE / vertical
    * games).  Nonzero only on the core pass; the menu pass is never
    * rotated.  The rect test above stays in screen space (the viewport
    * already has the rotated aspect); only the sampling rotates.
    * Mapping is corner-exact with what the SDR blit's rotated MVP
    * (matrix_rotate_z * matrix_proj_ortho, y-negating ortho) displays:
    *   rot 1: uv' = (1-v, u)   rot 2: uv' = (1-u, 1-v)
    *   rot 3: uv' = (v, 1-u) */
   switch (u.Rotation)
   {
      default:
         break;
      case 1u:
         core_uv = float2(1.0f - core_uv.y, core_uv.x);
         break;
      case 2u:
         core_uv = float2(1.0f - core_uv.x, 1.0f - core_uv.y);
         break;
      case 3u:
         core_uv = float2(core_uv.y, 1.0f - core_uv.x);
         break;
   }

   float4 value = src.sample(samp, core_uv);
   if (u.HDRMode == 2u)
      return value;
   float3 linear2020 = hdr::k709to2020 * value.rgb * (80.0f / 10000.0f);
   return float4(hdr::LinearToST2084(clamp(linear2020, float3(0.0f), float3(1.0f))), value.a);
}

fragment float4 hdr_composite_fragment(
      HDRVertexOut            in       [[ stage_in ]],
      constant HDRUniforms    &u       [[ buffer(0) ]],
      texture2d<float>        src      [[ texture(0) ]],
      sampler                 samp     [[ sampler(0) ]])
{
   /* Remap fragment pos in drawable pixel-space to source UV in [0..1]
    * across CoreViewport.  Fragments outside the rect will sample
    * out-of-range — we also emit alpha=0 for those so the blend-enabled
    * menu pass doesn't contaminate outside the rect. */
   float2 frag_px    = in.position.xy;
   float2 vp_origin  = u.CoreViewport.xy;
   float2 vp_size    = u.CoreViewport.zw;
   float2 core_uv    = (frag_px - vp_origin) / vp_size;
   bool   in_rect    =    all(core_uv >= float2(0.0f))
                       && all(core_uv <= float2(1.0f));

   if (!in_rect)
      return float4(0.0f, 0.0f, 0.0f, 0.0f);

   /* Rotate sampling coordinates for rotated content (TATE / vertical
    * games).  Nonzero only on the core pass; the menu pass is never
    * rotated.  The rect test above stays in screen space (the viewport
    * already has the rotated aspect); only the sampling rotates.
    * Mapping is corner-exact with what the SDR blit's rotated MVP
    * (matrix_rotate_z * matrix_proj_ortho, y-negating ortho) displays:
    *   rot 1: uv' = (1-v, u)   rot 2: uv' = (1-u, 1-v)
    *   rot 3: uv' = (v, 1-u) */
   switch (u.Rotation)
   {
      default:
         break;
      case 1u:
         core_uv = float2(1.0f - core_uv.y, core_uv.x);
         break;
      case 2u:
         core_uv = float2(1.0f - core_uv.x, 1.0f - core_uv.y);
         break;
      case 3u:
         core_uv = float2(core_uv.y, 1.0f - core_uv.x);
         break;
   }

   if (u.HDRMode == 3u)
   {
      /* Shader chain emitted PQ HDR10, swapchain is scRGB -> convert. */
      float4 pq = src.sample(samp, core_uv);
      return float4(hdr::HDR10ToscRGB(pq.rgb), pq.a);
   }

   if (u.HDRMode == 2u)
   {
      /* scRGB swapchain.  Shader-emitted HDR16 is already linear
       * BT.709 1.0=80 nits, pass through.  For SDR, gamut-rotate and
       * scale to paper-white nits in scRGB units. */
      if (u.InverseTonemap <= 0.0f && u.HDR10 <= 0.0f)
         return src.sample(samp, core_uv);

      if (u.Scanlines > 0.0f && u.OutputSize.y > (240.0f * 4.0f))
      {
         float3 linear = hdr_crt::Scanlines(src, samp, core_uv, u);
         return float4(linear * (u.BrightnessNits / hdr::kscRGBWhiteNits),
                       1.0f);
      }

      float4 sdr_in  = hdr_sample_sdr_linear(src, samp, core_uv);
      float3 rec2020 = hdr::To2020(sdr_in.rgb, u.ExpandGamut);
      float3 rec709  = hdr::k2020to709 * rec2020;
      float3 scrgb   = rec709 * (u.BrightnessNits / hdr::kscRGBWhiteNits);
      return float4(scrgb, sdr_in.a);
   }

   /* HDRMode == 1: HDR10 output. */

   /* Shader-emitted PQ or FP16: pass through. */
   if (u.InverseTonemap <= 0.0f && u.HDR10 <= 0.0f)
      return src.sample(samp, core_uv);

   if (u.InverseTonemap > 0.0f && u.HDR10 > 0.0f)
   {
      if (u.Scanlines > 0.0f && u.OutputSize.y > (240.0f * 4.0f))
      {
         /* Scanlines() returns linear Rec.2020 with inverse-tonemap + mask
          * baked in, so we only need the PQ encode. */
         float3 hdr_2020 = hdr_crt::Scanlines(src, samp, core_uv, u);
         float3 pq       = hdr::HDR10Encode(hdr_2020, u.BrightnessNits);
         return float4(pq, 1.0f);
      }

      float4 sdr_in    = hdr_sample_sdr_linear(src, samp, core_uv);
      float3 rec2020   = hdr::To2020(sdr_in.rgb, u.ExpandGamut);
      float3 hdr_2020  = hdr::InverseTonemap(rec2020,
                                             u.BrightnessNits,
                                             u.BrightnessNits);
      float3 pq        = hdr::HDR10Encode(hdr_2020, u.BrightnessNits);
      return float4(pq, sdr_in.a);
   }

   /* InverseTonemap alone (no PQ encode) — linear HDR output. */
   if (u.InverseTonemap > 0.0f)
   {
      float4 sdr_in   = hdr_sample_sdr_linear(src, samp, core_uv);
      float3 rec2020  = hdr::To2020(sdr_in.rgb, u.ExpandGamut);
      float3 hdr_2020 = hdr::InverseTonemap(rec2020,
                                            u.BrightnessNits,
                                            u.BrightnessNits);
      return float4(hdr_2020, sdr_in.a);
   }

   /* HDR10 (PQ encode only, no inverse tonemap). */
   float4 sdr_in  = hdr_sample_sdr_linear(src, samp, core_uv);
   float3 rec2020 = hdr::To2020(sdr_in.rgb, u.ExpandGamut);
   float3 pq      = hdr::HDR10Encode(rec2020, u.BrightnessNits);
   return float4(pq, sdr_in.a);
}

/* HDR -> SDR screenshot/recording path.
 *
 * Called from Context::readBackBuffer when the active swapchain is HDR.
 * The backbuffer is sampled and mapped back to BGRA8 linear+sRGB-encoded
 * output suitable for PNG encoding.
 *
 * HDRMode semantics here match the Vulkan hdr_tonemap.frag:
 *   1 = source is HDR10 PQ  (10-bit BT.2020 ST.2084)
 *   2 = source is scRGB     (FP16 BT.709, 1.0 = 80 nits)
 *   other = passthrough (SDR, shouldn't normally hit this path). */
fragment float4 hdr_tonemap_fragment(
      HDRVertexOut            in       [[ stage_in ]],
      constant HDRUniforms    &u       [[ buffer(0) ]],
      texture2d<float>        src      [[ texture(0) ]],
      sampler                 samp     [[ sampler(0) ]])
{
   float4 source     = src.sample(samp, in.texCoord);
   float3 sdr_linear;

   if (u.HDRMode == 1u)
   {
      float3 hdr_linear = hdr::HDR10ToLinear(source.rgb,
                                             u.BrightnessNits,
                                             u.ExpandGamut);
      sdr_linear        = hdr::Tonemap(hdr_linear,
                                       u.BrightnessNits,
                                       u.BrightnessNits);
   }
   else if (u.HDRMode == 2u)
   {
      /* scRGB 1.0 == 80 nits, SDR paper white sits at BrightnessNits —
       * undo the scale so SDR paper white maps back to 1.0. */
      sdr_linear = source.rgb * (hdr::kscRGBWhiteNits / u.BrightnessNits);
   }
   else
   {
      sdr_linear = source.rgb;
   }

   return float4(hdr::LinearToSRGB(sdr_linear), 1.0f);
}

/* The rest is drawn or run by few: a movie, screens in several views, a
 * mesh, the music visualizer. Each one's pipelines are made when it is
 * first needed, but for the movie's, which a frame must not wait for. */

#pragma mark - movie frames

/* FRAME_SDR_BEGIN */
/* NV12 or P010 of BT.709 or BT.2020 into RGB: @k's matrix, @mode.x the
 * transfer function, @mode.y where the chroma lies. HDR comes out as
 * linear scRGB, SDR as sRGB. metal_frame_sdr_params_t. */
struct FrameSDRParams
{
   uint4 dims;
   float4 levels, k;
   uint4 mode;
};

kernel void frame_sdr(texture2d<float, access::read> y [[texture(0)]],
      texture2d<float, access::read> uv [[texture(1)]],
      texture2d<float, access::write> out [[texture(2)]],
      constant FrameSDRParams &p [[buffer(0)]],
      uint2 id [[thread_position_in_grid]])
{
   if (any(id >= p.dims.xy)) return;
   uint2 q = id + p.dims.zw;
   float luma = y.read(q).r * p.levels.x + p.levels.y;
   float2 chroma;
   if (p.mode.y != 0u) {
      float2 at = float2(q) * 0.5f;
      if (p.mode.y == 1u) at.y -= 0.25f;
      int2 lo = int2(floor(at)); float2 f = fract(at);
      int2 hi = min(int2(uv.get_width(), uv.get_height()) - 1,
         int2((p.dims.xy + p.dims.zw - uint2(1)) >> 1));
      float2 a = uv.read(uint2(clamp(lo, int2(0), hi))).rg;
      float2 b = uv.read(uint2(clamp(lo + int2(1,0), int2(0), hi))).rg;
      float2 c = uv.read(uint2(clamp(lo + int2(0,1), int2(0), hi))).rg;
      float2 d = uv.read(uint2(clamp(lo + int2(1,1), int2(0), hi))).rg;
      chroma = mix(mix(a,b,f.x), mix(c,d,f.x), f.y);
   } else chroma = uv.read(q >> 1).rg;
   float2 c = chroma * p.levels.z + p.levels.w;
   float3 rgb = saturate(float3(luma) + float3(p.k.x * c.y,
      p.k.y * c.x + p.k.z * c.y, p.k.w * c.x));
   if (p.mode.x == 16u || p.mode.x == 18u) {
      float3 l;
      if (p.mode.x == 16u) {
         float3 v = pow(rgb, float3(1.0f / 78.84375f));
         l = 125.0f * pow(max(v - 0.8359375f, float3(0.0f)) /
            (18.8515625f - 18.6875f * v), float3(1.0f / 0.1593017578125f));
      } else {
         float3 scene = select((exp((rgb - 0.55991073f) / 0.17883277f) +
            0.28466892f) / 12.0f, rgb * rgb / 3.0f, rgb <= float3(0.5f));
         float luminance = dot(scene, float3(0.2627f, 0.6780f, 0.0593f));
         l = scene * (12.5f * pow(luminance, 0.2f));
      }
      rgb = float3(dot(l, float3(1.660491f, -0.587641f, -0.072850f)),
         dot(l, float3(-0.124550f, 1.132900f, -0.008349f)),
         dot(l, float3(-0.018151f, -0.100579f, 1.118730f)));
   } else if (p.mode.x == 1u) {
      float3 l = select(pow((rgb + 0.099f) / 1.099f, float3(1.0f / 0.45f)),
         rgb / 4.5f, rgb < float3(0.081f));
      rgb = select(1.055f * pow(l, float3(1.0f / 2.4f)) - 0.055f,
         12.92f * l, l <= float3(0.0031308f));
   }
   out.write(float4(rgb, 1.0f), id);
}
/* FRAME_SDR_END */

/* PLANAR_BEGIN */
/* 8-bit 4:2:0 from a staging slot, where the update wrote it, into
 * RGBA: each pixel takes the chroma its 2x2 block shares */
struct PlanarParams
{
   uint w, h, y_off, y_stride, cb_off, cr_off, c_stride, c_step;
   float k[8];
};

kernel void planar_yuv420(device const uchar *src [[buffer(0)]],
      constant PlanarParams &p [[buffer(1)]],
      texture2d<float, access::write> out [[texture(0)]],
      uint2 id [[thread_position_in_grid]])
{
   if (id.x >= p.w || id.y >= p.h) return;
   uint  co = (id.y >> 1) * p.c_stride + (id.x >> 1) * p.c_step;
   float y  = float(src[p.y_off + id.y * p.y_stride + id.x]) / 255.0;
   float cb = float(src[p.cb_off + co]) / 255.0 - 128.0 / 255.0;
   float cr = float(src[p.cr_off + co]) / 255.0 - 128.0 / 255.0;
   float3 rgb = float3(p.k[0] * y + p.k[1]) + float3(p.k[2] * cr,
         p.k[3] * cb + p.k[4] * cr, p.k[5] * cb);
   out.write(float4(saturate(rgb), 1.0), id);
}
/* PLANAR_END */

#pragma mark - views

/* VIEWS_BEGIN */
/* Rect: the part of the texture drawn, top-left first. Clamp: its
 * first and last texel centres, so filtering stops at its edge as at
 * a texture's. The canvas holds the left eye on its left half, the
 * right eye on its right; anaglyph is Dubois' least-squares red/cyan,
 * interlaced takes even rows from the left half, odd from the right.
 * The UI layer is premultiplied. */
struct ViewsUBO { float4x4 mvp; float4 rect; float4 clamp; };
struct ViewsOut { float4 position [[position]]; float2 texcoord; };

vertex ViewsOut views_vertex(uint vid [[vertex_id]],
      constant ViewsUBO &u [[buffer(0)]])
{
   ViewsOut out;
   float2 p     = float2(float(vid & 1u), float(vid >> 1));
   out.position = u.mvp * float4(p, 0.0, 1.0);
   out.texcoord = mix(u.rect.xy, u.rect.zw, p);
   return out;
}

fragment float4 views_rect(ViewsOut in [[stage_in]],
      constant ViewsUBO &u [[buffer(0)]],
      texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]])
{
   return float4(t.sample(s,
         clamp(in.texcoord, u.clamp.xy, u.clamp.zw)).rgb, 1.0);
}

fragment float4 views_media(ViewsOut in [[stage_in]],
      constant ViewsUBO &u [[buffer(0)]], constant float4 *c [[buffer(1)]],
      texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]])
{
   float4 v = t.sample(s, clamp(in.texcoord, u.clamp.xy, u.clamp.zw));
   if (c[3].x > 0.5)
   {
      float3 lin = v.rgb;
      if (c[3].x < 1.5)
      {
         float3 p = pow(max(lin, 0.0), 1.0 / 78.84375);
         float3 n = pow(max(p - 0.8359375, 0.0)
               / max(18.8515625 - 18.6875 * p, 0.000001),
               1.0 / 0.1593017578) * 125.0;
         lin = float3(dot(float3(1.660491,-0.5876411,-0.0728499),n),
               dot(float3(-0.1245505,1.1328999,-0.0083494),n),
               dot(float3(-0.0181508,-0.1005789,1.1187297),n));
      }
      float3 x = float3(dot(c[0].xyz,lin),dot(c[1].xyz,lin),dot(c[2].xyz,lin));
      v.rgb = sign(x) * pow(abs(x), c[1].w);
   }
   return float4(v.rgb, 1.0);
}

fragment float4 views_layer(ViewsOut in [[stage_in]],
      texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]])
{
   return t.sample(s, in.texcoord);
}

fragment float4 views_anaglyph(ViewsOut in [[stage_in]],
      texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]])
{
   float2 uv = float2(in.texcoord.x * 0.5, in.texcoord.y);
   float3 l  = t.sample(s, uv).rgb;
   float3 r  = t.sample(s, uv + float2(0.5, 0.0)).rgb;
   float3 c  = float3(
         dot(l, float3( 0.456100,  0.500484,  0.176381))
       + dot(r, float3(-0.0434706, -0.0879388, -0.00155529)),
         dot(l, float3(-0.0400822, -0.0378246, -0.0157589))
       + dot(r, float3( 0.378476,   0.73364,   -0.0184503)),
         dot(l, float3(-0.0152161, -0.0205971, -0.00546856))
       + dot(r, float3(-0.0721527, -0.112961,   1.2264)));
   return float4(saturate(c), 1.0);
}

fragment float4 views_interlaced(ViewsOut in [[stage_in]],
      texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]])
{
   float row = floor(in.texcoord.y * float(t.get_height()));
   return float4(t.sample(s, float2(in.texcoord.x * 0.5
         + 0.5 * fmod(row, 2.0), in.texcoord.y)).rgb, 1.0);
}
/* VIEWS_END */

#pragma mark - meshes

/* MESH_BEGIN */
struct MeshIn
{
   float3 position [[attribute(0)]];
   float2 texCoord [[attribute(1)]];
   float4 color [[attribute(2)]];
};
struct MeshUniforms { float4x4 mvp; float4 tint; };
struct MeshOut { float4 position [[position]]; float2 texCoord; float4 color; };

vertex MeshOut mesh_vertex(MeshIn in [[stage_in]],
      constant MeshUniforms &u [[buffer(BufferIndexUniforms)]])
{
   MeshOut out;
   out.position = u.mvp * float4(in.position, 1.0);
   out.texCoord = in.texCoord;
   out.color = in.color * u.tint;
   return out;
}

fragment float4 mesh_fragment(MeshOut in [[stage_in]],
      texture2d<float> tex [[texture(TextureIndexColor)]],
      sampler samp [[sampler(SamplerIndexDraw)]])
{
   return in.color * tex.sample(samp, in.texCoord);
}
/* MESH_END */

#pragma mark - music visualizer

/* The other drivers make their source of the same header */
#define vec2 float2
#define vec3 float3
#define vec4 float4
#define mod fmod
#define M_PARAMS ,constant MusicUniforms &mu,texture2d<float> mt,sampler ms
#define M_PASS ,mu,mt,ms
#define M_FRAME mu.music
#define M_VIEW mu.music_view
#define M_SAMPLE(uv) mt.sample(ms,uv,metal::level(0.0))

struct MusicUniforms
{
   float4x4 mvp;
   float4 tint;
   float4 music;
   float4 music_view;
};
struct MusicIn { float3 position [[attribute(0)]]; float2 grid [[attribute(1)]]; };
struct MusicOut { float4 position [[position]]; float2 source; float4 color; };

#include "../music_visualizer_shader.h"
/* It has a variable of this name, a keyword here. Its text is what the
 * Direct3D drivers' compiled shaders are matched by, so it is not changed
 * there. */
#define vertex music_corner
MUSIC_DEFORM_0
MUSIC_DEFORM_1
MUSIC_DEFORM_2
MUSIC_DEFORM_3
MUSIC_DEFORM_4
MUSIC_DEFORM_5
MUSIC_DEFORM_6
MUSIC_DEFORM_7
#undef vertex

vertex MusicOut music_vertex(MusicIn in [[stage_in]],
      constant MusicUniforms &mu [[buffer(BufferIndexUniforms)]],
      texture2d<float> mt [[texture(TextureIndexColor)]],
      sampler ms [[sampler(SamplerIndexDraw)]])
{
   MusicVertex v = music_deform(in.position, in.grid, mu, mt, ms);
   MusicOut o;
   o.position = mu.mvp * float4(v.position, 0, 1);
   o.source = v.position;
   o.color = float4(v.color, 1) * mu.tint;
   return o;
}

fragment float4 music_fragment(MusicOut in [[stage_in]])
{
   if (any(abs(in.source) > 1.0)) discard_fragment();
   return in.color;
}

#undef M_SAMPLE
#undef M_VIEW
#undef M_FRAME
#undef M_PASS
#undef M_PARAMS
#undef mod
#undef vec4
#undef vec3
#undef vec2
