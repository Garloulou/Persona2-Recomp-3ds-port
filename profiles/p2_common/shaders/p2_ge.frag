#version 450

layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_col;

layout(set = 2, binding = 0) uniform sampler2D tex0;
layout(set = 3, binding = 0) uniform GeFragConstants {
    uvec4 flags0; // x: has_tex, y: tex_func, z: alpha_from_tex, w: clear_mode
    uvec4 flags1; // x: alpha_test_enabled, y: alpha_func, z: alpha_ref, w: alpha_mask
    vec4 tex_xform;
};

layout(location = 0) out vec4 out_target;

bool alpha_passes(uint func, uint a, uint refv, uint maskv) {
    uint am = a & maskv;
    uint rm = refv & maskv;
    if (func == 0u) return false;
    if (func == 1u) return true;
    if (func == 2u) return am == rm;
    if (func == 3u) return am != rm;
    if (func == 4u) return am < rm;
    if (func == 5u) return am <= rm;
    if (func == 6u) return am > rm;
    if (func == 7u) return am >= rm;
    return true;
}

void main() {
    if (flags0.w != 0u) {
        out_target = in_col;
        return;
    }

    vec4 out_col = in_col;
    if (flags0.x != 0u) {
        vec4 texel = texture(tex0, in_uv);
        float ta = (flags0.z != 0u) ? texel.a : 1.0;

        if (flags0.z != 0u) {
            if (flags0.y == 0u || flags0.y == 2u) {
                out_col.a *= ta;
            } else if (flags0.y != 1u) {
                out_col.a = ta;
            }
        }

        if (flags1.x != 0u) {
            uint a_u8 = uint(clamp(round(out_col.a * 255.0), 0.0, 255.0));
            if (!alpha_passes(flags1.y, a_u8, flags1.z, flags1.w)) discard;
        }

        if (flags0.y == 0u) {
            out_col.rgb *= texel.rgb;
        } else if (flags0.y == 1u) {
            out_col.rgb = mix(out_col.rgb, texel.rgb, ta);
        } else if (flags0.y == 2u) {
            out_col.rgb = out_col.rgb * (1.0 - texel.rgb) + texel.rgb;
        } else {
            out_col.rgb = texel.rgb;
        }
    } else {
        if (flags1.x != 0u) {
            uint a_u8 = uint(clamp(round(out_col.a * 255.0), 0.0, 255.0));
            if (!alpha_passes(flags1.y, a_u8, flags1.z, flags1.w)) discard;
        }
    }

    out_target = clamp(out_col, 0.0, 1.0);
}
