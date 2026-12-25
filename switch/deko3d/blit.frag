#version 460
/* Upload and VRAM copy: exact source fetch, split by bit 15 for the stencil mirror. */
layout(std140, binding = 0) uniform U {
    vec4  xf;    /* shift, x offset, x half extent (blit: 1 / source divisor), scale */
    ivec4 key;   /* semipass / stp pass, set-mask, bilinear, scale */
    ivec4 twin;  /* texture window: mask x, mask y, offset x, offset y */
    ivec4 rect;  /* blit target, native px: x0 y0 x1 y1 */
    ivec4 src;   /* blit source offset, source texels */
    vec4  uv;    /* present: source rect */
    vec4  clampr;/* present: source rect, half a texel in */
} u;
layout(location = 0) noperspective in vec2 v_px;
layout(binding = 0) uniform sampler2D u_src;
layout(location = 0) out vec4 frag;
void main() {
    ivec2 p = ivec2(floor(v_px * u.xf.z));   /* no integer divide on this GPU */
    vec4 c = texelFetch(u_src, p + u.src.xy, 0);
    bool stp = c.a >= 0.5;
    if (u.key.x == 1 && stp) discard;
    if (u.key.x == 2 && !stp) discard;
    frag = vec4(c.rgb, (stp || u.key.y != 0) ? 1.0 : 0.0);
}
