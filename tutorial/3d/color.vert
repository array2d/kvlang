#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 pigment;
uniform mat4 transform;
out vec3 color;

void main() {
    gl_Position = transform * vec4(position, 1.0);
    color = pigment;
}
