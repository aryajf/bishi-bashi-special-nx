#version 460
/* Pack: the scaled picture back to native 1555 words (top left sample of each block). */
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
layout(binding = 0) uniform sampler2D u_hr;
layout(location = 0) out uvec4 o_raw;
void main() {
    ivec2 p = ivec2(floor(v_px));
    uvec4 c = uvec4(texelFetch(u_hr, p * u.key.w, 0) * 255.0 + 0.5);
    o_raw = uvec4((c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10) |
                  (c.a >= 128u ? 0x8000u : 0u), 0u, 0u, 0u);
}
