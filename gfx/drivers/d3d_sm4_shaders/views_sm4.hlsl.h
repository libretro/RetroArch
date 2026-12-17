
#define SRC(...) #__VA_ARGS__
SRC(
   /* Rect: the part of the texture drawn, top-left first. Clamp: its
    * first and last texel centres, so filtering stops at its edge as at
    * a texture's. */
   struct UBO
   {
      float4x4 modelViewProj;
      float4 Rect;
      float4 Clamp;
   };
   uniform UBO global;
   /* Opacity, blend, straight alpha (-1 for blank), linear. */
   uniform float4 Compose;

   struct PSInput
   {
      float4 position : SV_POSITION;
      float2 texcoord : TEXCOORD0;
   };
   PSInput VSMain(float4 position : POSITION, float2 texcoord : TEXCOORD0, float4 color : COLOR)
   {
      PSInput result;
      result.position = mul(global.modelViewProj, position);
      result.texcoord = lerp(global.Rect.xy, global.Rect.zw, texcoord);
      return result;
   }
   uniform sampler s0;
   uniform Texture2D <float4> t0;

   /* A view of the frame, as the stock chain draws a texture of its own */
   float4 PSRect(PSInput input) : SV_TARGET
   {
      return float4(t0.Sample(s0,
            clamp(input.texcoord, global.Clamp.xy, global.Clamp.zw)).rgb, 1.0);
   }

   /* The UI layer, premultiplied */
   float4 PSLayer(PSInput input) : SV_TARGET
   {
      return t0.Sample(s0, input.texcoord);
   }

   /* The canvas: left eye on the left half, right eye on the right.
    * Dubois least-squares red/cyan matrices. */
   float4 PSAnaglyph(PSInput input) : SV_TARGET
   {
      float2 uv = float2(input.texcoord.x * 0.5, input.texcoord.y);
      float3 l  = t0.Sample(s0, uv).rgb;
      float3 r  = t0.Sample(s0, uv + float2(0.5, 0.0)).rgb;
      float3 c  = float3(
            dot(l, float3( 0.456100,  0.500484,  0.176381))
          + dot(r, float3(-0.0434706, -0.0879388, -0.00155529)),
            dot(l, float3(-0.0400822, -0.0378246, -0.0157589))
          + dot(r, float3( 0.378476,   0.73364,   -0.0184503)),
            dot(l, float3(-0.0152161, -0.0205971, -0.00546856))
          + dot(r, float3(-0.0721527, -0.112961,   1.2264)));
      return float4(saturate(c), 1.0);
   }

   /* The canvas: even rows from the left half, odd from the right */
   float4 PSInterlaced(PSInput input) : SV_TARGET
   {
      uint w, h;
      float row;
      t0.GetDimensions(w, h);
      row = floor(input.texcoord.y * h);
      return float4(t0.Sample(s0, float2(input.texcoord.x * 0.5
            + 0.5 * fmod(row, 2.0), input.texcoord.y)).rgb, 1.0);
   }

   float4 views_weighted(int2 p)
   {
      float4 c = t0.Load(int3(p, 0));
      return float4(c.rgb * c.a, c.a);
   }

   /* Stack member: straight-alpha four-tap filter and blend pre-multiply */
   float4 PSCompose(PSInput input) : SV_TARGET
   {
      float2 uv = clamp(input.texcoord, global.Clamp.xy, global.Clamp.zw);
      float blend = Compose.y;
      bool argb = Compose.z > 0.0 && blend != 3.0;
      float4 s;
      if (Compose.z < 0.0)
         s = float4(0.0, 0.0, 0.0, 1.0);
      else if (argb && Compose.w != 0.0)
      {
         uint tw, th;
         float2 size, pos, f;
         int2 first, last, p, lo, hi;
         t0.GetDimensions(tw, th);
         size  = float2(tw, th);
         pos   = uv * size - 0.5;
         first = int2(global.Clamp.xy * size);
         last  = int2(global.Clamp.zw * size);
         p     = int2(floor(pos));
         lo    = clamp(p, first, last);
         hi    = clamp(p + 1, first, last);
         f     = frac(pos);
         s     = lerp(lerp(views_weighted(lo),
                           views_weighted(int2(hi.x, lo.y)), f.x),
                      lerp(views_weighted(int2(lo.x, hi.y)),
                           views_weighted(hi), f.x), f.y);
         s.rgb = s.a > 0.0 ? s.rgb / s.a : float3(0.0, 0.0, 0.0);
      }
      else
         s = t0.SampleLevel(s0, uv, 0.0);

      float a = (argb ? s.a : 1.0) * Compose.x;
      float3 rgb = saturate(s.rgb);
      if (blend == 3.0)
         return float4(rgb, 1.0);
      if (blend == 2.0)
         return float4(lerp(float3(1.0, 1.0, 1.0), rgb, a), a);
      return float4(rgb * a, a);
   }
)
