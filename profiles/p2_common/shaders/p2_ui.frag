#version 450

layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_col;

layout(set = 2, binding = 0) uniform sampler2D ui_tex;

layout(location = 0) out vec4 out_target;

void main() {
    if (in_uv.x < 0.0) {
        out_target = in_col;
        return;
    }
    float mask = texture(ui_tex, in_uv).r;
    out_target = vec4(in_col.rgb, in_col.a * mask);
}
