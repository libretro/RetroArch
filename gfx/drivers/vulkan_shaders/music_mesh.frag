#version 310 es
precision highp float;
layout(location=0) in vec2 vSource;
layout(location=1) in vec4 vColor;
layout(location=0) out vec4 FragColor;
void main() { if(any(greaterThan(abs(vSource),vec2(1.0)))) discard; FragColor=vColor; }
