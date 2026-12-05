/* screen_lut.slang in GLSL: the frame mixed toward the LUT's blue by
 * LUT_MIX, which the preset file sets away from its default */
#pragma parameter LUT_MIX "LUT mix" 0.0 0.0 1.0 1.0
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
COMPAT_VARYING vec4 TEX0;
uniform mat4 MVPMatrix;
void main()
{
   gl_Position = MVPMatrix * VertexCoord;
   TEX0.xy     = TexCoord.xy;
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
#ifdef PARAMETER_UNIFORM
uniform float LUT_MIX;
#else
#define LUT_MIX 0.0
#endif
uniform sampler2D Texture;
uniform sampler2D ScreenLut;
COMPAT_VARYING vec4 TEX0;
void main()
{
   FragColor = vec4(mix(COMPAT_TEXTURE(Texture, TEX0.xy).rgb,
         COMPAT_TEXTURE(ScreenLut, vec2(0.5)).rgb, LUT_MIX), 1.0);
}
#endif
