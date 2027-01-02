#version 330 core
layout(location=0) in vec3 position;
uniform mat4 transform;
uniform mat4 model;
uniform vec4 parameters;
out vec2 point;
void main() {
    vec4 center = transform * model[3];
    point = position.xy * (parameters.y<0.0 ? 1.75 : 3.65);
    center.xy += point * vec2(length(vec3(transform[0].x,transform[1].x,transform[2].x)),length(vec3(transform[0].y,transform[1].y,transform[2].y)));
    gl_Position = center;
}
