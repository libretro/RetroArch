#version 450

/* A screen's own preset in the views e2e: green where OriginalAspect is
 * 2:1, red where it is 3:2, else blue. */

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   float OriginalAspect;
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
   vec3 c = vec3(0.0, 0.0, 1.0);
   if (abs(global.OriginalAspect - 2.0) < 0.01)
      c = vec3(0.0, 1.0, 0.0);
   else if (abs(global.OriginalAspect - 1.5) < 0.01)
      c = vec3(1.0, 0.0, 0.0);
   FragColor = vec4(c, 1.0) + 0.0 * texture(Original, vTexCoord);
}
