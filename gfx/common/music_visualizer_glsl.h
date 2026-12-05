#ifndef GFX_MUSIC_DEFORM_GLSL_H
#define GFX_MUSIC_DEFORM_GLSL_H
#include "music_visualizer_shader.h"
static INLINE char *gfx_music_deform_glsl(void)
{
   static const char *const prefix[] = {
      "#version 130\n#ifdef GL_ES\nprecision highp float;\n#endif\n#define M_PARAMS\n#define M_PASS\n#define M_FRAME Music\n#define M_VIEW MusicView\n",
      "#if __VERSION__ >= 130\n#define M_SAMPLE(uv) textureLod(Texture,uv,0.0)\n#define M_ATTRIBUTE in\n#define M_VARYING out\n#else\n#define M_SAMPLE(uv) texture2DLod(Texture,uv,0.0)\n#define M_ATTRIBUTE attribute\n#define M_VARYING varying\n#endif\n",
      "M_ATTRIBUTE vec3 VertexCoord; M_ATTRIBUTE vec2 TexCoord; uniform mat4 MVPMatrix; uniform vec4 Tint; uniform vec4 Music; uniform vec4 MusicView; uniform sampler2D Texture; M_VARYING vec2 tex_coord; M_VARYING vec4 color;\n", NULL };
   static const char *const suffix[] = {
      "void main() { MusicVertex v=music_deform(VertexCoord,TexCoord); gl_Position=MVPMatrix*vec4(v.position,0.0,1.0); tex_coord=v.position; color=vec4(v.color,1.0)*Tint; }\n", NULL };
   return gfx_music_deform_source(prefix, suffix);
}
#endif
