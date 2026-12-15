#version 450

layout(location = 0) in vec2 in_uv;

layout(set = 2, binding = 0) uniform sampler2D tex_curr;
layout(set = 2, binding = 1) uniform sampler2D tex_prev;
layout(set = 3, binding = 0) uniform PostConstants {
    vec4 src_info; // xy: 1/w, 1/h, zw: internal w, h
    vec4 out_info; // xy: out w, h, z: shader_preset, w: interp_t
    vec4 fsr_info; // x: filter_mode, y: frame_gen_mode, z: scaling_mode, w: rcas_sharp
};

layout(location = 0) out vec4 out_target;

float luma(vec3 c) {
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec2 estimate_mv(vec2 uv, vec2 rcp) {
    vec3 cC = texture(tex_curr, uv).rgb;
    vec3 p0 = texture(tex_prev, uv).rgb;
    if (dot(abs(cC - p0), vec3(1.0)) < 0.018) {
        return vec2(0.0);
    }
    vec3 cE = texture(tex_curr, uv + vec2( rcp.x, 0.0)).rgb;
    vec3 cS = texture(tex_curr, uv + vec2(0.0,  rcp.y)).rgb;
    float best_sad = dot(abs(cC - p0), vec3(1.0)) * 0.85;
    vec2 best_mv = vec2(0.0);
    const vec2 dirs[4] = vec2[4](vec2(2.0, 0.0), vec2(-2.0, 0.0), vec2(0.0, 2.0), vec2(0.0, -2.0));
    for (int i = 0; i < 4; ++i) {
        vec2 mv = dirs[i] * rcp;
        vec3 pC = texture(tex_prev, uv + mv).rgb;
        vec3 pE = texture(tex_prev, uv + mv + vec2( rcp.x, 0.0)).rgb;
        vec3 pS = texture(tex_prev, uv + mv + vec2(0.0,  rcp.y)).rgb;
        float sad = (dot(abs(cC - pC), vec3(1.0)) +
                     dot(abs(cE - pE) + abs(cS - pS), vec3(0.5))) * 0.55;
        if (sad < best_sad) {
            best_sad = sad;
            best_mv = mv;
        }
    }
    return best_mv;
}

vec3 sample_base(vec2 uv) {
    if (int(round(fsr_info.x)) == 0) {
        uv = (floor(uv * src_info.zw) + 0.5) * src_info.xy;
    }
    return texture(tex_curr, uv).rgb;
}

vec3 apply_temporal_fsr3(vec3 col, vec2 uv, vec2 rcp, int filt) {
    if (out_info.w < 0.999) {
        if (int(round(fsr_info.y)) == 1) {
            vec2 mv = estimate_mv(uv, rcp);
            float t = out_info.w;
            vec3 fwd = texture(tex_prev, uv + mv * t).rgb;
            vec3 bwd = texture(tex_curr, uv - mv * (1.0 - t)).rgb;
            return mix(fwd, bwd, t);
        }
        vec3 prv = texture(tex_prev, uv).rgb;
        return mix(prv, col, out_info.w);
    }
    if (filt == 4) {
        vec2 mv = estimate_mv(uv, rcp);
        vec3 prv = texture(tex_prev, uv + mv).rgb;
        vec3 n = texture(tex_curr, uv + vec2(0.0, -rcp.y)).rgb;
        vec3 s = texture(tex_curr, uv + vec2(0.0,  rcp.y)).rgb;
        vec3 e = texture(tex_curr, uv + vec2( rcp.x, 0.0)).rgb;
        vec3 w = texture(tex_curr, uv + vec2(-rcp.x, 0.0)).rgb;
        vec3 mn = min(col, min(min(n, s), min(e, w)));
        vec3 mx = max(col, max(max(n, s), max(e, w)));
        return mix(col, clamp(prv, mn, mx), 0.28);
    }
    return col;
}

vec3 apply_fsr_rcas(vec2 uv, vec2 rcp, float sharp) {
    vec3 e  = sample_base(uv);
    vec3 n  = sample_base(uv + vec2(0.0, -rcp.y));
    vec3 s  = sample_base(uv + vec2(0.0,  rcp.y));
    vec3 w  = sample_base(uv + vec2(-rcp.x, 0.0));
    vec3 ea = sample_base(uv + vec2( rcp.x, 0.0));
    vec3 nw = sample_base(uv + vec2(-rcp.x, -rcp.y));
    vec3 ne = sample_base(uv + vec2( rcp.x, -rcp.y));
    vec3 sw = sample_base(uv + vec2(-rcp.x,  rcp.y));
    vec3 se = sample_base(uv + vec2( rcp.x,  rcp.y));

    float gx = abs(luma(ea) - luma(w));
    float gy = abs(luma(s) - luma(n));
    vec2 dir = (gx > gy) ? vec2(0.0, rcp.y * 0.35) : vec2(rcp.x * 0.35, 0.0);
    vec3 easu = e * 0.52 + 0.24 * (sample_base(uv + dir) + sample_base(uv - dir));
    vec3 mn = min(e, min(min(n, s), min(w, ea)));
    vec3 mx = max(e, max(max(n, s), max(w, ea)));
    easu = clamp(easu, mn, mx);

    vec3 mn4 = min(min(n, s), min(w, ea));
    vec3 mx4 = max(max(n, s), max(w, ea));
    vec3 minL = min(mn4, easu);
    vec3 maxL = max(mx4, easu);
    vec3 hitMin = minL / max(4.0 * maxL, vec3(1e-4));
    vec3 hitMax = (1.0 - maxL) / max(4.0 * minL - 4.0, vec3(-1e-4));
    vec3 lobe = max(-hitMin, -hitMax);
    float peak = -1.0 / mix(10.0, 4.5, clamp(sharp, 0.0, 1.0));
    vec3 wgt = clamp(lobe * 0.25, vec3(peak), vec3(0.0));
    float w_avg = (wgt.r + wgt.g + wgt.b) * 0.333333;
    float rcpL = 1.0 / max(1.0 + 4.0 * w_avg, 0.25);
    vec3 rcas = (easu + w_avg * (n + s + w + ea)) * rcpL;
    vec3 mn9 = min(mn, min(min(nw, ne), min(sw, se)));
    vec3 mx9 = max(mx, max(max(nw, ne), max(sw, se)));
    return clamp(rcas, mn9, mx9);
}

vec3 apply_fxaa(vec2 uv, vec2 rcp) {
    vec3 cM  = sample_base(uv);
    vec3 cNW = sample_base(uv + vec2(-rcp.x, -rcp.y));
    vec3 cNE = sample_base(uv + vec2( rcp.x, -rcp.y));
    vec3 cSW = sample_base(uv + vec2(-rcp.x,  rcp.y));
    vec3 cSE = sample_base(uv + vec2( rcp.x,  rcp.y));

    float lNW = luma(cNW), lNE = luma(cNE), lSW = luma(cSW), lSE = luma(cSE), lM = luma(cM);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if ((lMax - lMin) < max(0.04, lMax * 0.12)) return cM;

    vec2 dir;
    dir.x = -((lNW + lNE) - (lSW + lSE));
    dir.y =  ((lNW + lSW) - (lNE + lSE));
    float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, vec2(-6.0), vec2(6.0)) * rcp;

    vec3 rgbA = 0.5 * (sample_base(uv + dir * (1.0 / 3.0 - 0.5)) +
                       sample_base(uv + dir * (2.0 / 3.0 - 0.5)));
    vec3 rgbB = rgbA * 0.5 + 0.25 * (sample_base(uv + dir * -0.5) + sample_base(uv + dir * 0.5));
    float lB = luma(rgbB);
    return (lB < lMin || lB > lMax) ? rgbA : rgbB;
}

void main() {
    int preset = int(round(out_info.z));
    int filt = int(round(fsr_info.x));
    vec2 rcp = src_info.xy;

    vec3 col;
    if (filt >= 2) {
        col = apply_fsr_rcas(in_uv, rcp, fsr_info.w);
    } else if (preset != 0 && filt != 0) {
        col = apply_fxaa(in_uv, rcp);
    } else {
        col = sample_base(in_uv);
    }
    col = apply_temporal_fsr3(col, in_uv, rcp, filt);

    if (preset == 0) {
        out_target = vec4(col, 1.0);
        return;
    }

    if (preset == 2) { // Persona Vibrance + FXAA + micro-sharpen
        vec3 blur = 0.25 * (sample_base(in_uv + vec2(rcp.x, 0.0)) + sample_base(in_uv - vec2(rcp.x, 0.0)) +
                            sample_base(in_uv + vec2(0.0, rcp.y)) + sample_base(in_uv - vec2(0.0, rcp.y)));
        col = clamp(col + (col - blur) * 0.28, 0.0, 1.0);
        float maxC = max(col.r, max(col.g, col.b));
        float minC = min(col.r, min(col.g, col.b));
        float sat = maxC - minC;
        float lm = luma(col);
        col = clamp(mix(vec3(lm), col, 1.0 + (1.0 - sat) * 0.26), 0.0, 1.0);
        col = clamp(col * (col * (col * 0.14 + 0.88) - 0.02) * 1.03, 0.0, 1.0);
    } else if (preset == 3) { // CRT Scanlines
        float scan = sin(in_uv.y * 272.0 * 3.14159265 * 2.0);
        float grille = sin(in_uv.x * out_info.x * 1.15);
        float mask = 0.90 + 0.10 * scan;
        float sub = 0.96 + 0.04 * grille;
        vec3 bloom = 0.25 * (sample_base(in_uv + vec2(rcp.x * 1.5, 0.0)) +
                             sample_base(in_uv - vec2(rcp.x * 1.5, 0.0)) +
                             sample_base(in_uv + vec2(0.0, rcp.y * 1.5)) +
                             sample_base(in_uv - vec2(0.0, rcp.y * 1.5)));
        col = clamp((col * 1.06 + max(bloom - 0.55, 0.0) * 0.25) * mask * sub, 0.0, 1.0);
    } else if (preset == 4) { // Crisp Bloom + Sharpen
        vec3 b0 = sample_base(in_uv + vec2( rcp.x * 2.5,  rcp.y * 2.5));
        vec3 b1 = sample_base(in_uv + vec2(-rcp.x * 2.5,  rcp.y * 2.5));
        vec3 b2 = sample_base(in_uv + vec2( rcp.x * 2.5, -rcp.y * 2.5));
        vec3 b3 = sample_base(in_uv + vec2(-rcp.x * 2.5, -rcp.y * 2.5));
        vec3 glow = max((b0 + b1 + b2 + b3) * 0.25 - 0.62, 0.0);
        vec3 lap = 0.25 * (sample_base(in_uv + vec2(rcp.x, 0.0)) + sample_base(in_uv - vec2(rcp.x, 0.0)) +
                           sample_base(in_uv + vec2(0.0, rcp.y)) + sample_base(in_uv - vec2(0.0, rcp.y)));
        col = clamp(col + (col - lap) * 0.42 + glow * 0.45, 0.0, 1.0);
    } else if (preset == 5) { // Cel Ink Outline
        float n = luma(sample_base(in_uv + vec2(0.0, -rcp.y)));
        float s = luma(sample_base(in_uv + vec2(0.0,  rcp.y)));
        float e = luma(sample_base(in_uv + vec2( rcp.x, 0.0)));
        float w = luma(sample_base(in_uv + vec2(-rcp.x, 0.0)));
        float edge = clamp((abs(n - s) + abs(e - w)) * 2.2 - 0.16, 0.0, 0.72);
        float lm = luma(col);
        col = clamp(mix(vec3(lm), col, 1.18) * (1.0 - edge * 0.75), 0.0, 1.0);
    } else if (preset == 6) { // PSP Handheld LCD
        float gy = 0.93 + 0.07 * sin(in_uv.y * 272.0 * 6.283185);
        float gx = 0.94 + 0.06 * sin(in_uv.x * 480.0 * 6.283185);
        col = clamp(pow(col, vec3(0.95)) * 1.08 * gx * gy, 0.0, 1.0);
    } else if (preset == 7) { // Warm Retro Film
        vec2 d = in_uv - 0.5;
        float vig = clamp(1.0 - dot(d, d) * 0.45, 0.65, 1.0);
        vec3 warm = vec3(col.r * 1.06 + 0.015, col.g * 1.01, col.b * 0.93);
        col = clamp(warm * vig, 0.0, 1.0);
    } else if (preset == 8) { // CAS Adaptive Sharpen
        vec3 a = sample_base(in_uv + vec2( rcp.x, 0.0));
        vec3 b = sample_base(in_uv + vec2(-rcp.x, 0.0));
        vec3 c = sample_base(in_uv + vec2(0.0,  rcp.y));
        vec3 d = sample_base(in_uv + vec2(0.0, -rcp.y));
        vec3 mn = min(col, min(min(a, b), min(c, d)));
        vec3 mx = max(col, max(max(a, b), max(c, d)));
        vec3 sharp = col + (col * 4.0 - (a + b + c + d)) * 0.18;
        col = clamp(sharp, mn, mx);
    }

    out_target = vec4(col, 1.0);
}
