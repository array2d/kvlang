#version 330 core
layout(location=0) in vec3 position;
uniform mat4 transform;
out vec3 origin;
out vec3 sight;
void main() {
    mat4 unproject = inverse(transform);
    vec4 nearPoint = unproject * vec4(position.xy,-1.0,1.0);
    vec4 farPoint = unproject * vec4(position.xy,1.0,1.0);
    origin = nearPoint.xyz / nearPoint.w;
    sight = farPoint.xyz / farPoint.w - origin;
    gl_Position = vec4(position.xy,0.999998,1.0);
}
