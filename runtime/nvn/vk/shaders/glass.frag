#version 450
// The frosted pane of the pause menu's Glass look: the presented picture far out of focus inside a rounded box, drawn over the picture and
// under the overlay. The game stands still while the menu is open, so this runs only when the menu itself is drawn again.
// rect: the source rectangle, as in present.vert; box: the pane in window pixels; g: corner radius, blur radius across and down (parts of
// the source), opacity. 96 samples on a golden spiral, turned a little from pixel to pixel: what is left of the pattern is fine grain, as in frosted glass
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform PC { vec4 rect; vec4 box; vec4 g; } pc;
void main() {
    vec2 h = (pc.box.zw - pc.box.xy) * 0.5, q = abs(gl_FragCoord.xy - pc.box.xy - h) - h + pc.g.x;
    float a = clamp(pc.g.x - length(max(q, 0.0)) - min(max(q.x, q.y), 0.0) + 0.5, 0.0, 1.0) * pc.g.w;
    if (a <= 0.0) { o = vec4(0.0); return; }
    vec2 lo = min(pc.rect.xy, pc.rect.zw), hi = max(pc.rect.xy, pc.rect.zw);
    float turn = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3 c = vec3(0.0); float w = 0.0;
    for (int i = 0; i < 96; i++) {
        float t = (float(i) + 0.5) / 96.0, an = float(i) * 2.3999632 + turn, k = exp(-2.2 * t);
        c += k * textureLod(src, clamp(uv + sqrt(t) * vec2(cos(an), sin(an)) * pc.g.yz, lo, hi), 0.0).rgb; w += k;
    }
    c /= w;
    c = clamp(mix(vec3(dot(c, vec3(0.2126, 0.7152, 0.0722))), c, 1.3), 0.0, 1.0);   // colours a little stronger, as behind real glass
    o = vec4(c * a, a);
}
