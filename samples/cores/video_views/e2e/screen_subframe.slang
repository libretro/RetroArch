#version 450

/* A screen's own preset in the views e2e, drawn in three sub-frames:
 * the second writes its number and the count over 4, the third the same
 * where its feedback holds the second's, and the first is blue where its
 * feedback holds the third's, else red. */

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
   vec3 f  = texture(PassFeedback0, vTexCoord).rgb;
   vec3 c  = vec3(1.0, 0.0, 0.0);
   uint n  = global.CurrentSubFrame;
   float t = float(global.TotalSubFrames) / 4.0;
   if (n == 2u || (n > 2u && abs(f.r - float(n - 1u) / 4.0) < 0.1
         && abs(f.g - t) < 0.1))
      c = vec3(float(n) / 4.0, t, 0.0);
   else if (n == 1u && abs(f.r - 0.75) < 0.1 && abs(f.g - 0.75) < 0.1)
      c = vec3(0.0, 0.0, 1.0);
   FragColor = vec4(c, 1.0) + 0.0 * texture(Original, vTexCoord);
}
