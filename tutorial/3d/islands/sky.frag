#version 330 core
in vec3 origin;
in vec3 sight;
uniform mat4 transform;
uniform vec4 parameters;
out vec4 pixel;

float hash(vec2 p) {
    vec3 q = fract(p.xyx * vec3(.1131,.1099,.1373));
    q += dot(q,q.yzx+33.33);
    return fract((q.x+q.y)*q.z);
}

float noise(vec2 p) {
    vec2 f = fract(p);
    f *= f*(3.0-2.0*f);
    vec2 i = floor(p);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+1.0),f.x),f.y);
}

const vec3 horizon = vec3(.73,.91,.96);
vec3 clouds(vec3 direction, float time) {
    vec2 plane = direction.xz / (direction.y+.08);
    vec2 point = plane*1.14 + origin.xz*.002 + vec2(time*.01,5.0);
    float cover = noise(point*.98)+noise(point*2.5)*.38+noise(point*6.0)*.11;
    vec3 sky = mix(horizon,vec3(.09,.55,.90),smoothstep(-.04,.3,direction.y));
    vec3 white = mix(vec3(.91,.96,1.0),vec3(1,.999,.92),smoothstep(.85,1.0,cover));
    return mix(sky,white,smoothstep(.83,.88,cover)*smoothstep(.008,.14,direction.y));
}

vec3 sea(vec2 point, float distanceToEye, float time) {
    float shore = min(length(point-vec2(0,9)),min(length(point-vec2(4,-16)),length(point-vec2(0,-41))))-10.0;
    vec2 drift = vec2(time*.72,time*.34);
    float crest = noise(point*vec2(1.1,4.5)+drift)+.36*noise(point*vec2(2,9)-drift);
    float swell = noise(point*.45-drift*.15);
    vec3 color = mix(vec3(.06,.55,.77),vec3(.25,.89,.84),swell*.7+.6*(1.0-smoothstep(0.0,10.0,shore)));
    float foam = 1.0-smoothstep(.35,.88,shore+.14*sin(time*2.0+point.x)+.17*crest);
    foam += smoothstep(.98,1.16,crest)*(.3+.65*swell);
    foam += .32*(1.0-smoothstep(.04,.19,abs(sin(shore*3.0+time*1.3+crest))))*exp(-.38*abs(shore));
    color = mix(color,vec3(.92,1,1),clamp(foam,0.0,1.0));
    return mix(color,horizon,smoothstep(15.0,52.0,distanceToEye));
}

void main() {
    vec3 direction = normalize(sight);
    float time = parameters.w;
    gl_FragDepth = .999999;
    if (direction.y>0.0) {
        pixel = vec4(clouds(direction,time),1);
        return;
    }
    float travel = (-1.56-origin.y) / min(direction.y,-.0001);
    vec3 point = origin + direction*travel;
    if (travel>70.0 || travel<=0.0) {
        pixel = vec4(horizon,1.0);
        return;
    }
    vec4 projected = transform * vec4(point,1.0);
    gl_FragDepth = projected.z/projected.w*.5+.5;
    pixel = vec4(sea(point.xz,travel,time),1.0);
}
