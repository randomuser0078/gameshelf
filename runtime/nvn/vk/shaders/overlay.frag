#version 450
// The in-game overlay (runtime/overlay.c) over the presented picture: the canvas is premultiplied RGBA the size of the window, one texel
// per pixel. misc.x darkens the picture behind (a menu), misc.y fades the canvas. Blended ONE, ONE_MINUS_SRC_ALPHA: the output alpha
// carries both, so picture * (1 - a) * (1 - dim) + canvas
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
layout(set = 0, binding = 0) uniform sampler2D ov;
layout(push_constant) uniform PC { vec4 rect; vec4 misc; vec4 sharp; } pc;
void main() {
    vec4 c = texelFetch(ov, ivec2(gl_FragCoord.xy), 0) * pc.misc.y;
    o = vec4(c.rgb, 1.0 - (1.0 - c.a) * (1.0 - pc.misc.x));
}
