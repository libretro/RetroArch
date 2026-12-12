#version 450

/* A screen's own preset in the views e2e: green alone, after
 * screen_lut.slang, whose LUT_MIX it declares again with another
 * initial value. */

#pragma parameter LUT_MIX "LUT mix" 0.5 0.0 1.0 1.0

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
layout(set = 0, binding = 2) uniform sampler2D Source;

void main()
{
   FragColor = vec4(0.0, texture(Source, vTexCoord).g, 0.0, 1.0);
}
