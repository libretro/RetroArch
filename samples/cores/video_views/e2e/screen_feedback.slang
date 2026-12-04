#version 450

/* A screen's own preset in the views e2e: its input, with blue where
 * it drew green the frame before, so cyan for green only while it reads
 * its own feedback. */

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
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
layout(set = 0, binding = 3) uniform sampler2D PassFeedback0;

void main()
{
   vec3 c = texture(Original, vTexCoord).rgb;
   FragColor = vec4(c.rg, max(c.b, texture(PassFeedback0, vTexCoord).g),
         1.0);
}
