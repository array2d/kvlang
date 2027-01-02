#version 330 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec3 color;
layout(location=3) in vec3 texturePoint;
uniform mat4 model;
uniform mat4 transform;
uniform mat4 light;
out vec3 point;
out vec3 direction;
out vec3 dye;
out vec3 coordinate;
out vec3 sunlight;
uniform vec4 parameters;
flat out vec3 focus;
out vec2 projected;
out float distanceToEye;
void main() {
    vec4 world = model * vec4(position, 1.0);
    gl_Position = transform * world;
    point = world.xyz;
    direction = normalize(mat3(model) * normal);
    dye = color;
    coordinate = texturePoint;
    sunlight = (light * world).xyz * 0.5 + 0.5;
    vec4 player = transform * vec4(parameters.x,parameters.z+1.0,parameters.y,1.0);
    focus = vec3(player.xy/player.w,player.w);
    projected = gl_Position.xy;
    distanceToEye = gl_Position.w;
}
