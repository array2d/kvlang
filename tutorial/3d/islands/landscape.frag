#version 330 core
in vec3 point;
in vec3 direction;
in vec3 dye;
in vec3 coordinate;
in vec3 sunlight;
flat in vec3 focus;
in vec2 projected;
in float distanceToEye;
uniform sampler2D atlas;
uniform sampler2DShadow shadow;
uniform vec4 parameters;
out vec4 pixel;

float hash(vec2 p) {
    vec3 q = fract(p.xyx * vec3(.1031,.1030,.0973));
    q += dot(q,q.yzx+33.33);
    return fract((q.x+q.y)*q.z);
}
float noise(vec2 p) {
    vec2 f = fract(p);
    f *= f*(3.0-2.0*f);
    vec2 base = floor(p);
    return mix(mix(hash(base),hash(base+vec2(1,0)),f.x),mix(hash(base+vec2(0,1)),hash(base+1.0),f.x),f.y);
}
float visibility(float incidence) {
    float edge = max(abs(sunlight.x-0.5),abs(sunlight.y-0.5));
    if (edge >= 0.5) return 1.0;
    float amount = 0.0;
    vec3 p = sunlight - vec3(0,0,.00022 + .0007*(1.0-incidence));
    for (int x=-1;x<=1;x++) for (int y=-1;y<=1;y++)
        amount += texture(shadow,p+vec3(vec2(x,y)/2048.0,0));
    return mix(amount/9.0,1.0,smoothstep(.41,.5,edge));
}
float road(float z) {
    float first = clamp(4.0-z,0.0,4.0)*.5;
    float bend = max(0.0,8.0-abs(z+16.0))*.375;
    return first+bend-clamp(-33.0-z,0.0,8.0)*.375;
}
void main() {
    float opacity = 1.0;
    if (point.y>.08 && distanceToEye < focus.z*.84) {
        vec2 offset = (projected/distanceToEye-focus.xy)*vec2(1.65,1.0);
        opacity = max(smoothstep(.48,.78,length(offset)),smoothstep(.71,.84,distanceToEye/focus.z));
        if (opacity < .02) discard;
    }
    vec3 surface = dye;
    vec3 normal = normalize(direction);
    if (coordinate.z>.5) {
        surface *= texture(atlas, coordinate.xy).rgb;
    } else if (point.y == 0.0 && normal.y > .99 && abs(point.x)<14.5) {
        float patches = noise(point.xz*.55)+.32*noise(point.xz*2.8);
        float trail = abs(point.x-road(point.z)) + .61*(patches-.7);
        vec3 meadow = mix(vec3(.37,.69,.29),vec3(.74,.85,.28),patches*.82);
        vec3 sand = mix(vec3(.86,.59,.31),vec3(1,.86,.56),patches*.72);
        surface = mix(sand,meadow,smoothstep(1.12,1.38,trail));
        surface *= 1.0+.03*(noise(point.xz*30.0)-.5);
    }
    float incidence = max(0.0, dot(normal,vec3(-.48,.8,.36)));
    float lit = visibility(incidence);
    vec3 sky = mix(vec3(.84,.66,.57),vec3(.67,.84,1.04),normal.y*.5+.5);
    vec3 direct = vec3(1.0,.945,.76)*(.33+.67*incidence);
    vec3 color = surface*(.655*sky + .69*direct*lit);
    color += .06*vec3(1,.83,.55)*incidence*lit;
    vec2 offset = point.xz - parameters.xy;
    float contact = exp(-dot(offset,offset)*3.0)*exp(-abs(point.y)*7.0-parameters.z);
    color *= 1.0-.34*contact;
    float haze = 1.0-exp(-.00056*max(distanceToEye-6.0,0.0)*max(distanceToEye-6.0,0.0));
    pixel = vec4(mix(color,vec3(.73,.91,.96),haze),opacity);
}
