#version 460
/* Picture mode 2: the blurred, dimmed picture behind the 4:3 frame. */
layout(location = 0) in vec2 v_uv;
layout(binding = 0) uniform sampler2D u_src;
layout(location = 0) out vec4 o_col;
void main() {
    vec2 t = vec2(0.05, 0.0667); vec3 c = vec3(0.0);
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++)
        c += texture(u_src, v_uv + t * vec2(float(i), float(j))).rgb;
    o_col = vec4(c * (0.45 / 9.0), 1.0);
}
