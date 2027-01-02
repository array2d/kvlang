#version 330 core
in vec2 point;
flat in vec2 canvas;
uniform vec4 parameters;
uniform sampler2D atlas;
out vec4 pixel;

void sprite(vec2 corner, vec2 start, vec2 size, float opacity) {
    vec2 offset = point-corner;
    if (offset.x<0.0 || offset.y<0.0 || offset.x>=size.x || offset.y>=size.y) return;
    vec4 paint = texture(atlas,(start+offset)/vec2(1024,768));
    paint.a *= opacity;
    pixel = vec4(mix(pixel.rgb*pixel.a,paint.rgb,paint.a),paint.a+pixel.a*(1.0-paint.a));
    if (pixel.a>0.0) pixel.rgb /= pixel.a;
}

void digit(int number, float offset) {
    sprite(vec2(canvas.x-145.0+offset,33.0), vec2(270+26*number,84), vec2(26,36), 1.0);
}

void main() {
    float elapsed = parameters.x;
    float score = parameters.y;
    float age = parameters.z;
    float position = parameters.w;
    float vignette = smoothstep(.41,.73,length(point/canvas-.5))*.21;
    pixel = vec4(.055,.125,.21,vignette);
    sprite(vec2(16,13), vec2(0,94*score), vec2(243,92), 1.0);
    sprite(vec2(canvas.x-199,13), vec2(260,0), vec2(184,80), 1.0);
    int ticks = int(elapsed*100.0);
    digit(ticks/60000%10,0.0);
    digit(ticks/6000%10,15.0);
    digit(10,26.0);
    digit(ticks/1000%6,37.0);
    digit(ticks/100%10,52.0);
    digit(11,62.0);
    digit(ticks/10%10,72.0);
    digit(ticks%10,87.0);
    if (score==3.0) {
        float progress = smoothstep(.12,.5,age);
        sprite(vec2(canvas.x*.5-260,32.0+progress*28.0), vec2(0,566), vec2(522,170), progress);
    } else {
        if (elapsed<3.0) {
            sprite(vec2(canvas.x*.5-174,21), vec2(265,127), vec2(356,66), 1.0-smoothstep(1.3,3.0,elapsed));
        }
        float warning = smoothstep(20.7,22.8,-position)*(1.0-smoothstep(27.7,29.6,-position));
        if (warning>0.0) sprite(vec2(canvas.x*.5-138,canvas.y-95),vec2(0,477),vec2(278,80),warning);
        float help = (1.0-smoothstep(2.2,3.85,elapsed))*(1.0-warning);
        if (help>0.0) sprite(vec2(canvas.x*.5-321,canvas.y-93),vec2(0,393),vec2(645,73),help);
    }
}
