/* D3D9's snow in ps_2_0's 64 instructions: three layers for eight,
 * their grids from the vertex shader, one sway for all. */
#ifdef SNOW_SIMPLE
#define SNOW_SPEED 0.06
#define SNOW_SHARP 1024.0
#define SNOW_COUNT 0.2
#else
#define SNOW_SPEED 0.1
#define SNOW_SHARP 130.6
#define SNOW_COUNT 0.28
#endif
uniform float4x4 modelViewProj;
uniform float2 OutputSize;
uniform float time;

void main_vertex(
   float4 position : POSITION,
   float2 texcoord : TEXCOORD0,
   out float4 oPosition : POSITION,
   out float4 grid01 : TEXCOORD0,
   out float4 grid2 : TEXCOORD1)
{
   float2 pos, fall;
   float tim = time * SNOW_SPEED;
   oPosition = mul(modelViewProj, position);
   pos = float2(
      (oPosition.x / oPosition.w * 0.5 + 0.5) * OutputSize.x,
      (0.5 - oPosition.y / oPosition.w * 0.5) * OutputSize.y) / OutputSize.x;
   pos.y = 1.0 - pos.y;
   fall = tim * float2(-0.5, 1.0) * 4.0;
   fall = fall - 12.8 * floor(fall / 12.8);
   grid01.xy = (pos / 0.7 + fall) * 20.0;
   grid01.zw = (pos / 0.4 + fall + 3.7) * 20.0;
   grid2.xy = (pos / 0.25 + fall + 7.3) * 20.0;
   grid2.z = pos.y * 1.2 / 6.2831853 + tim;
   grid2.w = min(pos.y * 4.0, 1.0);
}

float snow_layer(float2 grid, float sway, float weight)
{
   float2 cell, at, h;
   grid.x += sway;
   at = frac(grid);
   cell = grid - at;
   h.x = frac(dot(cell, float2(0.7548777, 0.5698403)));
   h.y = frac(h.x * 91.3458);
   at -= 0.5 + 0.25 * h;
   return h.y < SNOW_COUNT
      ? max(weight - dot(at, at) * (SNOW_SHARP * weight), 0.0) : 0.0;
}

float4 main_fragment(float4 grid01 : TEXCOORD0, float4 grid2 : TEXCOORD1) : COLOR
{
   float sway = abs(frac(grid2.z) - 0.5) * 40.0 - 10.0;
   float a = snow_layer(grid01.xy, sway, 0.42)
      + snow_layer(grid01.zw, sway, 0.35)
      + snow_layer(grid2.xy, sway, 0.31);
   return float4(1.0, 1.0, 1.0, a * grid2.w);
}
