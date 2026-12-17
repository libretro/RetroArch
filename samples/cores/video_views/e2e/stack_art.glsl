/* stack_art.slang in GLSL: swizzle RGB to BRG and derive alpha from Original */
#if defined(VERTEX)
#if __VERSION__ >= 130
#define COMPAT_VARYING out
#define COMPAT_ATTRIBUTE in
#else
#define COMPAT_VARYING varying
#define COMPAT_ATTRIBUTE attribute
#endif
COMPAT_ATTRIBUTE vec4 VertexCoord;
COMPAT_ATTRIBUTE vec4 TexCoord;
COMPAT_ATTRIBUTE vec4 OrigTexCoord;
COMPAT_VARYING vec4 TEX0;
COMPAT_VARYING vec4 ORIG_TEX0;
uniform mat4 MVPMatrix;
void main()
{
   gl_Position  = MVPMatrix * VertexCoord;
   TEX0.xy      = TexCoord.xy;
   ORIG_TEX0.xy = OrigTexCoord.xy;
}
#elif defined(FRAGMENT)
#ifdef GL_ES
precision mediump float;
#endif
#if __VERSION__ >= 130
#define COMPAT_VARYING in
#define COMPAT_TEXTURE texture
out vec4 FragColor;
#else
#define COMPAT_VARYING varying
#define FragColor gl_FragColor
#define COMPAT_TEXTURE texture2D
#endif
uniform sampler2D Texture;
uniform sampler2D OrigTexture;
COMPAT_VARYING vec4 TEX0;
COMPAT_VARYING vec4 ORIG_TEX0;
void main()
{
   float a   = clamp(COMPAT_TEXTURE(OrigTexture, ORIG_TEX0.xy).a * 4.0, 0.0, 1.0);
   FragColor = vec4(COMPAT_TEXTURE(Texture, TEX0.xy).brg, a);
}
#endif
