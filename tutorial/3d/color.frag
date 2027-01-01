#version 330 core
in vec3 color;
layout(location = 0) out vec4 pixel;

void main() {
    pixel = vec4(color, 1.0);
}
