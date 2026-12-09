#version 450

/* A screen's own preset in the views e2e: blue, with the accelerometer's
 * reading in g as red. */

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   vec3 Accelerometer;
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
   FragColor = vec4(clamp(length(global.Accelerometer) / 9.81, 0.0, 1.0),
         0.0, 1.0, 1.0) + 0.0 * texture(Original, vTexCoord);
}
