#include "../../common/music_visualizer_shader.h"
static const char *const music_hlsl_prefix[] = {
 "#define vec2 float2\n#define vec3 float3\n#define vec4 float4\n#define mix lerp\n#define mod fmod\n#define M_PARAMS\n#define M_PASS\n",
 "struct MusicUniforms { float4x4 mvp; float4 tint; float4 music; float4 music_view; }; uniform MusicUniforms global;\n",
 "uniform sampler s0; uniform Texture2D<float4> t0;\n#define M_FRAME global.music\n#define M_VIEW global.music_view\n#define M_SAMPLE(uv) t0.SampleLevel(s0,uv,0.0)\n",
 NULL };
static const char *const music_hlsl_suffix[] = {
 "struct MusicOut { float4 position:SV_POSITION; float2 source:TEXCOORD0; float4 color:COLOR; };\n",
 "MusicOut VSMain(float3 position:POSITION,float2 grid:TEXCOORD0,float4 color:COLOR) { MusicVertex v=music_deform(position,grid); MusicOut o; o.position=mul(global.mvp,float4(v.position,0,1)); o.source=v.position; o.color=float4(v.color,1)*global.tint; return o; }\n",
 "float4 PSMain(MusicOut i):SV_TARGET { if(any(abs(i.source)>1.0)) discard; return i.color; }\n", NULL };
