/* D3D9's snowflakes in ps_2_0's 64 instructions: seven flakes for
 * fourteen, placed by the vertex shader, each eight wedges that do
 * not turn, with no brighter core. */
uniform float4x4 modelViewProj;
uniform float2 OutputSize;
uniform float time;

float rand_float(float x)
{
   return frac(sin(dot(float2(x, 1.0), float2(12.9898, 78.233))) * 43758.5453);
}

#define FLAKE_O(i) (rand_float(float(i) / 3.0) * 15.0)
#define FLAKE_Z(i) rand_float(float(i) + 13.0)

float2 flake_at(int i)
{
   float o = FLAKE_O(i);
   float z = FLAKE_Z(i);
   float fall = time * ((z + 1.0) / 2.0) + o;
   return float2(
      1.8 - 3.6 * (rand_float(floor(fall / 2.0)) + sin(time * o / 1000.0) / 10.0),
      1.0 - fmod(fall, 2.0));
}

/* The way to a flake, and its sum and difference for the wedges */
float4 flake_to(float2 d)
{
   return float4(d, d.x + d.y, d.x - d.y);
}

void main_vertex(
   float4 position : POSITION,
   float2 texcoord : TEXCOORD0,
   out float4 oPosition : POSITION,
   out float4 to0 : TEXCOORD0,
   out float4 to1 : TEXCOORD1,
   out float4 to2 : TEXCOORD2,
   out float4 to3 : TEXCOORD3,
   out float4 to4 : TEXCOORD4,
   out float4 to5 : TEXCOORD5,
   out float4 to6 : TEXCOORD6)
{
   float2 p;
   oPosition = mul(modelViewProj, position);
   p = float2(oPosition.x / oPosition.w * OutputSize.x / OutputSize.y,
         oPosition.y / oPosition.w);
   to0 = flake_to(p - flake_at(1));
   to1 = flake_to(p - flake_at(2));
   to2 = flake_to(p - flake_at(3));
   to3 = flake_to(p - flake_at(4));
   to4 = flake_to(p - flake_at(5));
   to5 = flake_to(p - flake_at(6));
   to6 = flake_to(p - flake_at(7));
}

/* Every other wedge of a flake */
float flake(int i, float4 d)
{
   float z = FLAKE_Z(i);
   float wedge = (d.x * d.y) * (d.z * d.w);
   float disc = saturate((z / 400.0 - dot(d.xy, d.xy)) * 65536.0);
   return (wedge < 0.0 ? 0.0 : disc) * z;
}

float4 main_fragment(
   float4 to0 : TEXCOORD0,
   float4 to1 : TEXCOORD1,
   float4 to2 : TEXCOORD2,
   float4 to3 : TEXCOORD3,
   float4 to4 : TEXCOORD4,
   float4 to5 : TEXCOORD5,
   float4 to6 : TEXCOORD6) : COLOR
{
   float c = flake(1, to0) + flake(2, to1) + flake(3, to2) + flake(4, to3)
      + flake(5, to4) + flake(6, to5) + flake(7, to6);
   return float4(c, c, c, c);
}
