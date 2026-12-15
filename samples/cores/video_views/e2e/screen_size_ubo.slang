#version 450

/* screen_size with OutputSize and FinalViewportSize in the UBO, as
 * presets with many parameters keep them */

layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
   vec4 OutputSize;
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

bool drawn_at(vec2 size, vec2 step)
{
   return all(lessThan(abs(size * step - 1.0), vec2(0.1)));
}

void main()
{
   vec2 step = abs(vec2(dFdx(vTexCoord.x), dFdy(vTexCoord.y)));
   bool sized  = drawn_at(global.OutputSize.xy, step);
   bool placed = drawn_at(global.FinalViewportSize.xy, step);
   FragColor   = vec4(sized ? 0.0 : 1.0, sized && placed ? 1.0 : 0.0,
         sized && !placed ? 1.0 : 0.0, 1.0)
      + 0.0 * texture(Original, vTexCoord);
}
