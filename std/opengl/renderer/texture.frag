#version 330 core

in vec4 color;
in vec2 UV;

uniform sampler2D sampler;

out vec4 FragColor;

void main() {
    FragColor = color * texture(sampler, UV);
}
