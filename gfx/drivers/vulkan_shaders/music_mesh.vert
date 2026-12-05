#version 310 es
#extension GL_GOOGLE_include_directive : require
#define M_PARAMS
#define M_PASS
#define M_FRAME global.music
#define M_VIEW global.music_view
#define M_SAMPLE(uv) textureLod(uTex,uv,0.0)
layout(location=0) in vec3 Position;
layout(location=1) in vec2 TexCoord;
layout(location=0) out vec2 vSource;
layout(location=1) out vec4 vColor;
layout(set=0,binding=0,std140) uniform UBO { mat4 MVP; vec4 Tint; vec4 music; vec4 music_view; } global;
layout(set=0,binding=1) uniform highp sampler2D uTex;
#include "../music_visualizer_shader.h"
MUSIC_DEFORM_0
MUSIC_DEFORM_1
MUSIC_DEFORM_2
MUSIC_DEFORM_3
MUSIC_DEFORM_4
MUSIC_DEFORM_5
MUSIC_DEFORM_6
MUSIC_DEFORM_7
void main() { MusicVertex v=music_deform(Position,TexCoord); gl_Position=global.MVP*vec4(v.position,0,1); vSource=v.position; vColor=vec4(v.color,1)*global.Tint; }
