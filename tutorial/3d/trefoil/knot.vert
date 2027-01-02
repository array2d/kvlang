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
    vec3 right = vec3(transform[0][0], transform[1][0], transform[2][0]);
    vec3 up = vec3(transform[0][1], transform[1][1], transform[2][1]);
    vec3 forward = vec3(transform[0][3], transform[1][3], transform[2][3]);
    vec3 horizontal = right * (-gl_Position.x / dot(right, right));
    vec3 vertical = up * (-gl_Position.y / dot(up, up));
    sight = horizontal + vertical - forward * gl_Position.w;
}
