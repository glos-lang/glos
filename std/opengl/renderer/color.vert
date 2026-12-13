#version 330 core

layout (location = 0) in vec3 aPosition;
layout (location = 1) in vec4 aColor;
layout (location = 2) in vec2 aUV;

uniform mat4 projection;

out vec4 color;
out vec2 UV;

void main() {
    gl_Position = projection * vec4(aPosition, 1.0);
    color = aColor;
    UV = aUV;
}
