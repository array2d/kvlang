#version 330 core
in vec2 point;
uniform vec4 parameters;
out vec4 pixel;
void main() {
    float age = parameters.y;
    float time = parameters.x;
    float radius = length(point);
    float expanded = max(age,0.0);
    float fade = 1.0-smoothstep(.36,1.24,expanded);
    float glow = exp(-radius*radius*1.55)*.32;
    float flash = exp(-pow(abs(radius-.66-2.7*expanded)*13.0,2.0))*.9;
    float strength = age<0.0 ? glow : max(glow*2.0,flash);
    float twinkle = 0.0;
    for (int i=0;i<14;i++) {
        float n = float(i);
        float a = n*2.4+time*.4;
        vec2 p = vec2(cos(a),sin(a))*(.86+.38*fract(n*.312)+(2.2+cos(n))*expanded);
        p.y += .14*sin(time*1.25+3.0*n)+expanded*(1.0-expanded);
        vec2 q = abs(point-p);
        float star = .04+(.5+.5*sin(time*4.0+5.0*n))*.08+expanded*.11;
        twinkle += max(0.0,1.0-min(q.x+q.y*3.8,q.y+q.x*3.8)/star)*1.45;
    }
    float alpha = min(1.0,strength+twinkle)*fade*smoothstep(-1.55,-.88,point.y);
    if (alpha<.004) discard;
    pixel = vec4(mix(vec3(1,.71,.12),vec3(1,1,.82),min(1.0,twinkle)),alpha);
}
