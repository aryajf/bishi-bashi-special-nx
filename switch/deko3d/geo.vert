#version 460
/* Untextured geometry. VRAM pixels to clip space: deko3d's clip y points up. */
layout(std140, binding = 0) uniform U {
    vec4  xf;    /* shift, x offset, x half extent (blit: 1 / source divisor), scale */
    ivec4 key;   /* semipass / stp pass, set-mask, bilinear, scale */
    ivec4 twin;  /* texture window: mask x, mask y, offset x, offset y */
    ivec4 rect;  /* blit target, native px: x0 y0 x1 y1 */
    ivec4 src;   /* blit source offset, source texels */
    vec4  uv;    /* present: source rect */
    vec4  clampr;/* present: source rect, half a texel in */
} u;
layout(location = 0) in vec2 in_pos;
layout(location = 1) in vec4 in_col;
layout(location = 0) noperspective out vec4 v_col;
void main() {
    gl_Position = vec4((in_pos.x + u.xf.x + u.xf.y) / u.xf.z - 1.0,
                       1.0 - (in_pos.y + u.xf.x) / 256.0, 0.0, 1.0);
    v_col = in_col;
}
