/* D3D9's bokeh in ps_2_0's 64 instructions: the lights are placed by
 * the vertex shader, and their edges fall off by a square. */
uniform float4x4 modelViewProj;
uniform float2 OutputSize;
uniform float time;

#define LIGHTS 8
#define PHA(i) (sin(float(i) * 546.13 + 1.0) * 0.5 + 0.5)
#define SIZ(i) pow(sin(float(i) * 651.74 + 5.0) * 0.5 + 0.5, 4.0)
#define RAD(i) (0.1 + 0.5 * SIZ(i) + sin(PHA(i) + SIZ(i)) / 4.0)

float2 light_at(int i, float speed, float aspect)
{
   float pha = PHA(i);
   float siz = SIZ(i);
   float rad = RAD(i);
   return float2(
      sin(float(i) * 321.55 + 4.1) * aspect + sin(speed / 15.0 + pha + siz),
      -1.0 - rad + (2.0 + 2.0 * rad)
         * frac(pha + 0.3 * (speed / 7.0) * (0.2 + 0.8 * siz)));
}

void main_vertex(
   float4 position : POSITION,
   float2 texcoord : TEXCOORD0,
   out float4 oPosition : POSITION,
   out float4 uv_to7 : TEXCOORD0,
   out float2 to0 : TEXCOORD1,
   out float2 to1 : TEXCOORD2,
   out float2 to2 : TEXCOORD3,
   out float2 to3 : TEXCOORD4,
   out float2 to4 : TEXCOORD5,
   out float2 to5 : TEXCOORD6,
   out float2 to6 : TEXCOORD7,
   out float4 tints : COLOR0)
{
   float2 uv;
   float speed = time * 4.0;
   float aspect = OutputSize.x / OutputSize.y;
   oPosition = mul(modelViewProj, position);
   uv = float2(oPosition.x / oPosition.w, -oPosition.y / oPosition.w);
   uv.x *= aspect;
   to0 = uv - light_at(0, speed, aspect);
   to1 = uv - light_at(1, speed, aspect);
   to2 = uv - light_at(2, speed, aspect);
   to3 = uv - light_at(3, speed, aspect);
   to4 = uv - light_at(4, speed, aspect);
   to5 = uv - light_at(5, speed, aspect);
   to6 = uv - light_at(6, speed, aspect);
   uv_to7 = float4(uv, uv - light_at(7, speed, aspect));
   /* The two reds, both within 0 to 1 at a third */
   tints = float4((0.194 * sin(speed / 6.0) + 0.3),
         (1.1 * sin(speed / 9.0) + 1.1) / 3.0, 0.0, 0.0);
}

/* A light's weight where it is @d away, squared */
float light(int i, float2 d)
{
   float rad = RAD(i);
   float w = saturate(1.0 / 0.9775 - dot(d, d) / (rad * rad * 0.9775));
   return w * w;
}

#define MIXED(i) (0.5 + 0.5 * sin(float(i)))
#define TINT0(i) (float3(PHA(i), 1.0, 1.0) * (1.0 - MIXED(i)))
#define TINT1(i) (float3(1.0, PHA(i), 1.0) * MIXED(i))
#define LIGHT(i, d) w = light(i, d); \
   sum0 += TINT0(i) * w; sum1 += TINT1(i) * w

float4 main_fragment(
   float4 uv_to7 : TEXCOORD0,
   float2 to0 : TEXCOORD1,
   float2 to1 : TEXCOORD2,
   float2 to2 : TEXCOORD3,
   float2 to3 : TEXCOORD4,
   float2 to4 : TEXCOORD5,
   float2 to5 : TEXCOORD6,
   float2 to6 : TEXCOORD7,
   float4 tints : COLOR0) : COLOR
{
   float w;
   float3 color;
   float3 sum0 = float3(0.0, 0.0, 0.0);
   float3 sum1 = float3(0.0, 0.0, 0.0);
   LIGHT(0, to0);
   LIGHT(1, to1);
   LIGHT(2, to2);
   LIGHT(3, to3);
   LIGHT(4, to4);
   LIGHT(5, to5);
   LIGHT(6, to6);
   LIGHT(7, uv_to7.wz);
   color = float3(0.3, 0.2, tints.x) * sum0
      + float3(0.4, 0.2, tints.y * 3.0 - 0.8) * sum1;
   /* sqrt(1.5 - 0.5 * length(uv)), near enough */
   color *= 1.2247 - 0.128 * dot(uv_to7.xy, uv_to7.xy);
   return float4(color, 0.5);
}
