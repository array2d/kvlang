#version 330 core
layout(location=0) in vec3 samplePoint;
uniform mat4 transform;
uniform mat4 model;
out vec3 normal;
out float stripe;
const float turn = 6.28318530718;
vec3 curve(float t) {
    return vec3(sin(t)+2.0*sin(2.0*t),2.0*cos(2.0*t)-cos(t),-sin(3.0*t))*.4;
}
void main() {
    float t = turn*fract(samplePoint.x);
    float angle = turn*fract(samplePoint.y);
    vec3 tangent = normalize(curve(t+.002)-curve(t-.002));
    vec3 side = normalize(cross(tangent, vec3(0,0,1)));
    vec3 outward = side*cos(angle)+cross(side,tangent)*sin(angle);
    vec3 position = curve(t)+outward*samplePoint.z*.67;
    normal = normalize(mat3(model)*outward);
    stripe = t;
    gl_Position = transform * model * vec4(position,1);
}
