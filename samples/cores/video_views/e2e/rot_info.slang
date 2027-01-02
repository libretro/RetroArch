#version 450

/* Encodes Rotation/4 in R, OriginalAspectRotated == 1/OriginalAspect in G,
 * and pass-0 viewport-scaled size (480x360) in B. */

layout(push_constant) uniform Push
{
   vec4 OutputSize;
   uint Rotation;
   float OriginalAspect;
   float OriginalAspectRotated;
} params;

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
} global;

#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
void main()
{
   gl_Position = global.MVP * Position;
}

#pragma stage fragment
layout(location = 0) out vec4 FragColor;
void main()
{
   float r = float(params.Rotation) / 4.0;
   float g = (params.OriginalAspect > 0.0
         && abs(params.OriginalAspectRotated - (1.0 / params.OriginalAspect)) < 0.01)
      ? 1.0 : 0.0;
   float b = (abs(params.OutputSize.x - 480.0) <= 1.0
         && abs(params.OutputSize.y - 360.0) <= 1.0)
      ? 1.0 : 0.0;
   FragColor = vec4(r, g, b, 1.0);
}
