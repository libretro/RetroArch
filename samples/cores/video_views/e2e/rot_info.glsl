/* Encodes Rotation/4 in R, OriginalAspectRotated == 1/OriginalAspect in G,
 * and pass-0 viewport-scaled size (480x360) in B. */
#if defined(VERTEX)
#if __VERSION__ >= 130
#define COMPAT_ATTRIBUTE in
#else
#define COMPAT_ATTRIBUTE attribute
#endif
COMPAT_ATTRIBUTE vec4 VertexCoord;
COMPAT_ATTRIBUTE vec4 TexCoord;
uniform mat4 MVPMatrix;
void main()
{
   gl_Position = MVPMatrix * VertexCoord;
}
#elif defined(FRAGMENT)
#ifdef GL_ES
precision mediump float;
#endif
#if __VERSION__ >= 130
out vec4 FragColor;
#else
#define FragColor gl_FragColor
#endif
uniform int Rotation;
uniform float OriginalAspect;
uniform float OriginalAspectRotated;
uniform vec2 OutputSize;
void main()
{
   float r = float(Rotation) / 4.0;
   float g = (OriginalAspect > 0.0
         && abs(OriginalAspectRotated - (1.0 / OriginalAspect)) < 0.01)
      ? 1.0 : 0.0;
   float b = (abs(OutputSize.x - 480.0) <= 1.0
         && abs(OutputSize.y - 360.0) <= 1.0)
      ? 1.0 : 0.0;
   FragColor = vec4(r, g, b, 1.0);
}
#endif
