#version 330 core
in vec3 sight;
in float shade;
in vec3 normal;
in vec2 coordinate;
layout(location = 0) out vec4 pixel;

float stripe(float phase, float width) {
    float distance = abs(fract(phase + 0.5) - 0.5);
    float edge = fwidth(phase) * 0.6;
    return 1.0 - smoothstep(width - edge, width + edge, distance);
}

void main() {
    vec3 surface = normalize(normal);
    vec3 view = normalize(sight);
    vec3 lamp = vec3(-0.5, 0.9, 0.7);
    vec3 light = normalize(lamp);
    vec3 reflection = reflect(-view, surface);
    float rim = pow(1.0 - max(dot(view, surface), 0.0), 3.0);
    float across = coordinate.y + 2.0 * coordinate.x;
    float band = stripe(across, 0.213);
    float seam = stripe(across - 0.23, 0.006) + stripe(across + 0.23, 0.006);
    vec3 enamel = mix(vec3(0.008, 0.115, 0.155), vec3(0.016, 0.54, 0.56), surface.y * 0.5 + 0.5);
    vec3 pigment = mix(enamel, vec3(0.99, 0.165, 0.055), band);
    pigment = mix(pigment, vec3(1.0, 0.67, 0.27), seam);
    float diffuse = max(dot(surface, light), 0.0);
    float softbox = smoothstep(0.74, 0.99, dot(reflection, light));
    float highlight = pow(max(dot(reflection, light), 0.0), 55.0);
    vec3 backlight = vec3(0.75, 0.2, -0.6);
    float edge = smoothstep(0.84, 0.91, dot(reflection, normalize(backlight)));
    vec3 color = pigment * (0.22 + 0.9 * diffuse + 0.18 * surface.y);
    color += vec3(0.9, 0.97, 1.0) * (0.15 * softbox + 0.6 * highlight + 0.22 * edge + 0.35 * rim);
    pixel = vec4(pow(color * shade, vec3(1.0 / 2.2)), 1.0);
}
