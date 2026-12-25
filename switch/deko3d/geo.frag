#version 460
layout(location = 0) noperspective in vec4 v_col;
layout(location = 0) out vec4 o_col;
void main() { o_col = v_col; }
