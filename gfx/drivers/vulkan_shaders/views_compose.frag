#version 310 es
precision highp float;
precision highp int;
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 1) uniform highp sampler2D uTex;

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   vec4 Clamp;
   /* Opacity, blend, straight alpha (-1 for blank),
    * linear + 2 to re-encode an sRGB-decoded source. */
   vec4 Compose;
} global;

vec4 weighted(ivec2 p)
{
   vec4 c = texelFetch(uTex, p, 0);
   return vec4(c.rgb * c.a, c.a);
}

void main()
{
   vec2 uv = clamp(vTexCoord, global.Clamp.xy, global.Clamp.zw);
   float blend = global.Compose.y;
   bool argb = global.Compose.z > 0.0 && blend != 3.0;
   bool encode = global.Compose.w >= 2.0;
   bool linear = global.Compose.w - (encode ? 2.0 : 0.0) != 0.0;
   vec4 s;
   if (global.Compose.z < 0.0)
      s = vec4(0.0, 0.0, 0.0, 1.0);
   else if (argb && linear)
   {
      vec2 size = vec2(textureSize(uTex, 0));
      vec2 pos = uv * size - 0.5;
      ivec2 first = ivec2(global.Clamp.xy * size);
      ivec2 last = ivec2(global.Clamp.zw * size);
      ivec2 p = ivec2(floor(pos));
      ivec2 lo = clamp(p, first, last);
      ivec2 hi = clamp(p + 1, first, last);
      vec2 f = fract(pos);
      s = mix(mix(weighted(lo), weighted(ivec2(hi.x, lo.y)), f.x),
              mix(weighted(ivec2(lo.x, hi.y)), weighted(hi), f.x), f.y);
      s.rgb = s.a > 0.0 ? s.rgb / s.a : vec3(0.0);
   }
   else
      s = texture(uTex, uv);

   float a = (argb ? s.a : 1.0) * global.Compose.x;
   vec3 rgb = clamp(s.rgb, 0.0, 1.0);
   if (encode)
      rgb = mix(rgb * 12.92, 1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055,
            step(vec3(0.0031308), rgb));
   if (blend == 3.0)
      FragColor = vec4(rgb, 1.0);
   else if (blend == 2.0)
      FragColor = vec4(mix(vec3(1.0), rgb, a), a);
   else
      FragColor = vec4(rgb * a, a);
}
