#version 460
/* Textured primitives (psxrecomp geo_tex.vert). */
layout(std140, binding = 0) uniform U {
    vec4  xf;    /* shift, x offset, x half extent (blit: 1 / source divisor), scale */
    ivec4 key;   /* semipass / stp pass, set-mask, bilinear, scale */
    ivec4 twin;  /* texture window: mask x, mask y, offset x, offset y */
    ivec4 rect;  /* blit target, native px: x0 y0 x1 y1 */
    ivec4 src;   /* blit source offset, source texels */
    vec4  uv;    /* present: source rect */
    vec4  clampr;/* present: source rect, half a texel in */
} u;
layout(location = 0) in vec2  a_pos;
layout(location = 1) in vec2  a_uv;
layout(location = 2) in vec4  a_col;
layout(location = 3) in vec2  a_tpage;
layout(location = 4) in vec2  a_clut;
layout(location = 5) in float a_depth;
layout(location = 6) in float a_raw;
layout(location = 7) in vec4  a_limits;
layout(location = 8) in float a_q;
layout(location = 0) noperspective out vec2 v_uv;
layout(location = 1) noperspective out vec4 v_col;
layout(location = 2) flat out ivec4 v_page;     /* texture page, CLUT */
layout(location = 3) flat out ivec4 v_limits;
layout(location = 4) flat out ivec4 v_mode;     /* depth, raw, perspective */
layout(location = 5) smooth out vec2 v_uv_p;
void main() {
    v_uv = a_uv; v_uv_p = a_uv; v_col = a_col;
    v_page = ivec4(vec4(a_tpage, a_clut) + 0.5);
    v_mode = ivec4(int(a_depth + 0.5), int(a_raw + 0.5), a_q > 0.0 ? 1 : 0, 0);
    v_limits = ivec4(floor(a_limits + 0.5));
    float w = (a_q > 0.0) ? (1.0 / a_q) : 1.0;
    vec2 ndc = vec2((a_pos.x + u.xf.x + u.xf.y) / u.xf.z - 1.0,
                    1.0 - (a_pos.y + u.xf.x) / 256.0);
    gl_Position = vec4(ndc * w, 0.0, w);
}
