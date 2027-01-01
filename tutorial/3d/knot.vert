#version 330 core
layout(location = 0) in vec3 parameter;
uniform mat4 transform;
out vec3 sight;
out float shade;
out vec3 normal;
out vec2 coordinate;

const float turn = 6.28318530718;

vec3 curve(float t) {
    return 0.45 * vec3(sin(t) + 2.0 * sin(2.0 * t), 2.0 * cos(2.0 * t) - cos(t), -sin(3.0 * t));
}

void main() {
    float t = turn * fract(parameter.x);
    float angle = turn * fract(parameter.y);
    vec3 tangent = normalize(curve(t + 0.002) - curve(t - 0.002));
    vec3 side = normalize(cross(tangent, vec3(0.0, 0.0, 1.0)));
    normal = side * cos(angle) + cross(side, tangent) * sin(angle);
    vec3 position = curve(t) + parameter.z * normal;
    float occlusion = 0.0;
    for (int index = 0; index < 32; ++index) {
        vec3 offset = curve(turn * float(index) / 32.0) - position;
        float squared = dot(offset, offset);
        occlusion += max(dot(normal, offset), 0.0) / (squared * sqrt(squared));
    }
    shade = exp(-0.15 * occlusion);
    coordinate = parameter.xy;
    gl_Position = transform * vec4(position, 1.0);
    sight = vec3(-gl_Position.x / transform[0][0], -gl_Position.y / transform[1][1], gl_Position.w);
}
