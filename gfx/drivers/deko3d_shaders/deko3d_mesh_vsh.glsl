#version 460

/* A gfx_display mesh vertex: position, texture coordinates and colour,
 * the last two normalised integers. The menu's fragment shader draws it. */

layout (location = 0) in vec3 inPos;
layout (location = 1) in vec2 inUV;
layout (location = 2) in vec4 inColor;

layout (binding = 0, std140) uniform Mesh {
    mat4 mvp;
    vec4 tint;
} u;

layout (location = 0) out vec2 vUV;
layout (location = 1) out vec4 vColor;

void main()
{
    gl_Position = u.mvp * vec4(inPos, 1.0);
    vUV    = inUV;
    vColor = inColor * u.tint;
}
