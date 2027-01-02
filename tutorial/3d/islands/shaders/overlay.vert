#version 330 core
layout(location=0) in vec3 position;
uniform mat4 transform;
out vec2 point;
flat out vec2 canvas;
void main() {
    float aspect = length(vec3(transform[0].y,transform[1].y,transform[2].y)) / length(vec3(transform[0].x,transform[1].x,transform[2].x));
    canvas = vec2(aspect,1.0) * max(720.0,960.0/aspect);
    point = (position.xy * vec2(.5,-.5) + .5)*canvas;
    gl_Position = vec4(position.xy,-.9999,1.0);
}
