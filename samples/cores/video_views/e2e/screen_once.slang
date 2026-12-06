#version 450

/* A screen's own preset in the views e2e, run once a frame: its first
 * pass writes in red the frame count modulo 4, plus 1, over 5, and in
 * green whether its feedback holds the frame before's, which a second
 * run in a frame or a remade target never does; the second pass draws
 * green where it did, else red. */

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   uint FrameCount;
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
   float last = float((global.FrameCount + 3u) % 4u + 1u) / 5.0;
   float once = abs(texture(PassFeedback0, vTexCoord).r - last) < 0.05
      ? 1.0 : 0.0;
   FragColor  = vec4(float(global.FrameCount % 4u + 1u) / 5.0, once, 0.0,
         1.0) + 0.0 * texture(Original, vTexCoord);
}
