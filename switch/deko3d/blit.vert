#version 460
/* Rectangle blit (no vertex input). v_px runs through the target's pixel centres. */
layout(std140, binding = 0) uniform U {
    vec4  xf;    /* shift, x offset, x half extent (blit: 1 / source divisor), scale */
    ivec4 key;   /* semipass / stp pass, set-mask, bilinear, scale */
    ivec4 twin;  /* texture window: mask x, mask y, offset x, offset y */
    ivec4 rect;  /* blit target, native px: x0 y0 x1 y1 */
    ivec4 src;   /* blit source offset, source texels */
    vec4  uv;    /* present: source rect */
    vec4  clampr;/* present: source rect, half a texel in */
} u;
layout(location = 0) noperspective out vec2 v_px;
void main() {
    int i = gl_VertexID;
    vec2 c = vec2((i == 1 || i == 3 || i == 5) ? 1.0 : 0.0, (i == 2 || i >= 4) ? 1.0 : 0.0);
    vec2 p = mix(vec2(u.rect.xy), vec2(u.rect.zw), c) + vec2(u.xf.x);
    v_px = p * u.xf.w;
    gl_Position = vec4(p.x / 512.0 - 1.0, 1.0 - p.y / 256.0, 0.0, 1.0);
}
