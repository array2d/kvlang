#version 330 core
in vec3 normal;
in float stripe;
uniform vec4 parameters;
out vec4 pixel;
void main() {
    vec3 n = normalize(normal);
    float gloss = dot(n,normalize(vec3(-.5,.8,.35)));
    vec3 amber = mix(vec3(.75,.22,.015),vec3(1,.72,.055),smoothstep(-.8,.2,gloss));
    vec3 gold = mix(amber,vec3(1,.98,.69),smoothstep(.3,.87,gloss));
    float glint = pow(max(0.0,cos(stripe*3.0-parameters.x*2.3)),14.0);
    pixel = vec4(gold+glint*vec3(.28,.31,.25)+.3*pow(1.0-abs(n.z),4.0),1.0);
}
