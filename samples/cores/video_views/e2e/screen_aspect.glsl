/* screen_aspect.slang in GLSL: green where OriginalAspect is 2:1, red
 * where it is 3:2, else blue */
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
uniform sampler2D Texture;
uniform float OriginalAspect;
COMPAT_VARYING vec4 TEX0;
void main()
{
   vec3 c = vec3(0.0, 0.0, 1.0);
   if (abs(OriginalAspect - 2.0) < 0.01)
      c = vec3(0.0, 1.0, 0.0);
   else if (abs(OriginalAspect - 1.5) < 0.01)
      c = vec3(1.0, 0.0, 0.0);
   FragColor = vec4(c, 1.0) + 0.0 * COMPAT_TEXTURE(Texture, TEX0.xy);
}
#endif
