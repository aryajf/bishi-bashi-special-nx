#version 460
/* Textured fragments: 1555 VRAM, CLUT decode, texture window (psxrecomp geo_tex.frag). */
layout(std140, binding = 0) uniform U {
    vec4  xf;    /* shift, x offset, x half extent (blit: 1 / source divisor), scale */
    ivec4 key;   /* semipass / stp pass, set-mask, bilinear, scale */
    ivec4 twin;  /* texture window: mask x, mask y, offset x, offset y */
    ivec4 rect;  /* blit target, native px: x0 y0 x1 y1 */
    ivec4 src;   /* blit source offset, source texels */
    vec4  uv;    /* present: source rect */
    vec4  clampr;/* present: source rect, half a texel in */
} u;
layout(location = 0) noperspective in vec2 v_uv;
layout(location = 1) noperspective in vec4 v_col;
layout(location = 2) flat in ivec4 v_page;
layout(location = 3) flat in ivec4 v_limits;
layout(location = 4) flat in ivec4 v_mode;
layout(location = 5) smooth in vec2 v_uv_p;
layout(binding = 0) uniform usampler2D u_vram;
layout(location = 0) out vec4 frag;
int vram_at(int x, int y) {
    return int(texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r);
}
int fetch_texel(int tu, int tv) {
    tu &= 255; tv &= 255;
    if ((u.twin.x | u.twin.y) != 0) {
        tu = (tu & ~(u.twin.x * 8)) | ((u.twin.z & u.twin.x) * 8);
        tv = (tv & ~(u.twin.y * 8)) | ((u.twin.w & u.twin.y) * 8);
    } else {
        tu = clamp(tu, v_limits.x, v_limits.z);
        tv = clamp(tv, v_limits.y, v_limits.w);
    }
    if (v_mode.x == 0) {
        int px = vram_at(v_page.x + (tu >> 2), v_page.y + tv);
        return vram_at(v_page.z + ((px >> ((tu & 3) * 4)) & 0xF), v_page.w);
    } else if (v_mode.x == 1) {
        int px = vram_at(v_page.x + (tu >> 1), v_page.y + tv);
        return vram_at(v_page.z + ((px >> ((tu & 1) * 8)) & 0xFF), v_page.w);
    }
    return vram_at(v_page.x + tu, v_page.y + tv);
}
vec3 col5(int raw) {
    return vec3(float(raw & 31), float((raw >> 5) & 31), float((raw >> 10) & 31)) / 31.0;
}
void main() {
    int stp; vec3 rgb;
    vec2 uv = (v_mode.z != 0) ? v_uv_p : v_uv;
    if (u.key.z == 0) {
        int raw = fetch_texel(int(floor(uv.x)), int(floor(uv.y)));
        if (raw == 0) discard;
        rgb = col5(raw);
        stp = (raw >> 15) & 1;
    } else {
        uv += vec2(u.xf.x);
        int iu = int(floor(uv.x)), iv = int(floor(uv.y));
        float fx = uv.x - float(iu) - 0.5, fy = uv.y - float(iv) - 0.5;
        int sx = fx < 0.0 ? -1 : 1, sy = fy < 0.0 ? -1 : 1;
        fx = abs(fx); fy = abs(fy);
        int c00 = fetch_texel(iu, iv);
        if (c00 == 0) discard;
        int c10 = fetch_texel(iu + sx, iv);
        int c01 = fetch_texel(iu, iv + sy);
        int c11 = fetch_texel(iu + sx, iv + sy);
        float w00 = (1.0 - fx) * (1.0 - fy);
        float w10 = (c10 == 0 ? 0.0 : 1.0) * fx * (1.0 - fy);
        float w01 = (c01 == 0 ? 0.0 : 1.0) * (1.0 - fx) * fy;
        float w11 = (c11 == 0 ? 0.0 : 1.0) * fx * fy;
        float opac = w00 + w10 + w01 + w11;
        rgb = (col5(c00) * w00 + col5(c10) * w10 + col5(c01) * w01 + col5(c11) * w11) / opac;
        float stpf = (float((c00 >> 15) & 1) * w00 + float((c10 >> 15) & 1) * w10
                    + float((c01 >> 15) & 1) * w01 + float((c11 >> 15) & 1) * w11) / opac;
        stp = stpf >= 0.5 ? 1 : 0;
    }
    if (u.key.x == 1 && stp == 1) discard;
    if (u.key.x == 2 && stp == 0) discard;
    if (v_mode.y == 0) rgb = clamp(rgb * v_col.rgb * 2.0, 0.0, 1.0);
    frag = vec4(rgb, (stp == 1 || u.key.y == 1) ? 1.0 : 0.0);
}
