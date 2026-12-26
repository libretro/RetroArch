/* Each sprite binds a view of one slice. Filtering and mip selection
 * stay within the mask, even for coordinates beyond its edges. */
Texture2DArray<float> mask_texture : register(t0);
SamplerState mask_sampler : register(s0);

float4 PSMain(float4 position : SV_Position, float2 uv : TEXCOORD0,
      float4 tint : COLOR) : SV_Target
{
   float coverage = mask_texture.Sample(mask_sampler, float3(uv, 0));
   return float4(tint.rgb, tint.a * coverage);
}
