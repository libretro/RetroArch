#version 450

/* A screen's own preset in the views e2e, drawn in three sub-frames:
 * the later ones write their number and the count, (3, 3) / 4 for the
 * last, and the first is blue where its feedback holds that, else
 * red. */

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   uint CurrentSubFrame;
   uint TotalSubFrames;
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
   vec3 f = texture(PassFeedback0, vTexCoord).rgb;
   vec3 c = vec3(1.0, 0.0, 0.0);
   if (global.CurrentSubFrame > 1u)
      c = vec3(float(global.CurrentSubFrame), float(global.TotalSubFrames),
            0.0) / 4.0;
   else if (abs(f.r - 0.75) < 0.1 && abs(f.g - 0.75) < 0.1)
      c = vec3(0.0, 0.0, 1.0);
   FragColor = vec4(c, 1.0) + 0.0 * texture(Original, vTexCoord);
}
