#version 450

layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_col;

layout(set = 1, binding = 0) uniform GeVertConstants {
    uvec4 flags0;
    uvec4 flags1;
    vec4 tex_xform;
};

layout(location = 0) out vec2 out_uv;
layout(location = 1) out vec4 out_col;

void main() {
    gl_Position = in_pos;
    out_uv = in_uv * tex_xform.xy + tex_xform.zw;
    out_col = in_col;
}
