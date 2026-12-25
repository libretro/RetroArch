#version 450

/* Original, its red the width this pass draws at in 2048ths: a view
 * drawn twice at two sizes is two reds. Its blue is full when
 * FinalViewportSize, in the other block, is not that size. */

layout(push_constant) uniform Push
{
   vec4 OutputSize;
} params;

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   vec4 FinalViewportSize;
} global;

#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;

void main()
{
   gl_Position = global.MVP * Position;
   vTexCoord   = TexCoord;
}

#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Original;

void main()
{
   vec4 color = texture(Original, vTexCoord);
   color.r    = params.OutputSize.x / 2048.0;
   if (params.OutputSize != global.FinalViewportSize)
      color.b = 1.0;
   FragColor  = vec4(color.rgb, 1.0);
}
