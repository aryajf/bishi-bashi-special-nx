#version 460
/* The picture, opaque; clamped so filtering never reads VRAM beside it. */
layout(std140, binding = 0) uniform U {
    vec4  xf;    /* shift, x offset, x half extent (blit: 1 / source divisor), scale */
    ivec4 key;   /* semipass / stp pass, set-mask, bilinear, scale */
    ivec4 twin;  /* texture window: mask x, mask y, offset x, offset y */
    ivec4 rect;  /* blit target, native px: x0 y0 x1 y1 */
    ivec4 src;   /* blit source offset, source texels */
    vec4  uv;    /* present: source rect */
    vec4  clampr;/* present: source rect, half a texel in */
} u;
layout(location = 0) in vec2 v_uv;
layout(binding = 0) uniform sampler2D u_src;
layout(location = 0) out vec4 o_col;
void main() { o_col = vec4(texture(u_src, clamp(v_uv, u.clampr.xy, u.clampr.zw)).rgb, 1.0); }
