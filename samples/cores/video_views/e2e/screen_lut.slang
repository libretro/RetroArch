#version 450

/* A screen's own preset in the views e2e with a LUT and a parameter:
 * the frame mixed toward the LUT's blue by LUT_MIX, which the preset
 * file sets away from its default. */

layout(push_constant) uniform Push
{
   float LUT_MIX;
} params;

#pragma parameter LUT_MIX "LUT mix" 0.0 0.0 1.0 1.0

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
layout(set = 0, binding = 3) uniform sampler2D ScreenLut;

void main()
{
   FragColor = vec4(mix(texture(Original, vTexCoord).rgb,
         texture(ScreenLut, vec2(0.5)).rgb, params.LUT_MIX), 1.0);
}
