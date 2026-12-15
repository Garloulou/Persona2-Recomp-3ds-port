#include "p2_d3d11_gpu.hpp"
#include "p2_prompt_glyphs.hpp"
#include "p2_soft_gpu.hpp"
#include "p2_texture_decode.hpp"
#include "p2_xbrz.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <unordered_map>

#if defined(P2_HAS_SDL3)
#include <SDL3/SDL.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#endif

namespace p2_psp::gpu {
namespace {

constexpr std::uint32_t kNativeW = 480u;
constexpr std::uint32_t kNativeH = 272u;
constexpr std::size_t kMaxGpuTextures = 768u;
constexpr std::uint32_t kDynamicVbCapacity = 65536u;

#if defined(_WIN32)

// Compact, crisp 8x8 ASCII bitmap font (codes 0x20..0x7E) rendered cleanly into a GPU texture.
// Each byte encodes 8 horizontal pixels (bit 7 = leftmost).
constexpr std::array<std::array<std::uint8_t, 8>, 95> kFont8x8{{
    {{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}}, // ' '
    {{0x18,0x18,0x18,0x18,0x18,0x00,0x18,0x00}}, // '!'
    {{0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}}, // '"'
    {{0x24,0x7E,0x24,0x24,0x7E,0x24,0x00,0x00}}, // '#'
    {{0x18,0x3E,0x58,0x3C,0x1A,0x7C,0x18,0x00}}, // '$'
    {{0x62,0x64,0x08,0x10,0x26,0x46,0x00,0x00}}, // '%'
    {{0x30,0x48,0x30,0x5A,0x44,0x3A,0x00,0x00}}, // '&'
    {{0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}}, // '\''
    {{0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}}, // '('
    {{0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}}, // ')'
    {{0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}}, // '*'
    {{0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}}, // '+'
    {{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}}, // ','
    {{0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}}, // '-'
    {{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}}, // '.'
    {{0x02,0x04,0x08,0x10,0x20,0x40,0x00,0x00}}, // '/'
    {{0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}}, // '0'
    {{0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}}, // '1'
    {{0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}}, // '2'
    {{0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}}, // '3'
    {{0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}}, // '4'
    {{0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}}, // '5'
    {{0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}}, // '6'
    {{0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}}, // '7'
    {{0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}}, // '8'
    {{0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}}, // '9'
    {{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}}, // ':'
    {{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}}, // ';'
    {{0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}}, // '<'
    {{0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}}, // '='
    {{0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}}, // '>'
    {{0x3C,0x66,0x06,0x0C,0x18,0x00,0x18,0x00}}, // '?'
    {{0x3C,0x66,0x6E,0x6A,0x6E,0x60,0x3C,0x00}}, // '@'
    {{0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}}, // 'A'
    {{0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}}, // 'B'
    {{0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}}, // 'C'
    {{0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}}, // 'D'
    {{0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}}, // 'E'
    {{0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}}, // 'F'
    {{0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}}, // 'G'
    {{0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}}, // 'H'
    {{0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}}, // 'I'
    {{0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}}, // 'J'
    {{0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}}, // 'K'
    {{0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}}, // 'L'
    {{0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}}, // 'M'
    {{0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}}, // 'N'
    {{0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}}, // 'O'
    {{0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}}, // 'P'
    {{0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}}, // 'Q'
    {{0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}}, // 'R'
    {{0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}}, // 'S'
    {{0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}}, // 'T'
    {{0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}}, // 'U'
    {{0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}}, // 'V'
    {{0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}}, // 'W'
    {{0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}}, // 'X'
    {{0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}}, // 'Y'
    {{0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}}, // 'Z'
    {{0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}}, // '['
    {{0x40,0x20,0x10,0x08,0x04,0x02,0x00,0x00}}, // '\\'
    {{0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}}, // ']'
    {{0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}}, // '^'
    {{0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}}, // '_'
    {{0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}}, // '`'
    {{0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}}, // 'a'
    {{0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}}, // 'b'
    {{0x00,0x00,0x3C,0x66,0x60,0x66,0x3C,0x00}}, // 'c'
    {{0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}}, // 'd'
    {{0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}}, // 'e'
    {{0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}}, // 'f'
    {{0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}}, // 'g'
    {{0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}}, // 'h'
    {{0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}}, // 'i'
    {{0x0C,0x00,0x1C,0x0C,0x0C,0x6C,0x38,0x00}}, // 'j'
    {{0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}}, // 'k'
    {{0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}}, // 'l'
    {{0x00,0x00,0x66,0x7F,0x6B,0x63,0x63,0x00}}, // 'm'
    {{0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}}, // 'n'
    {{0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}}, // 'o'
    {{0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}}, // 'p'
    {{0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}}, // 'q'
    {{0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}}, // 'r'
    {{0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}}, // 's'
    {{0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}}, // 't'
    {{0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}}, // 'u'
    {{0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}}, // 'v'
    {{0x00,0x00,0x63,0x63,0x6B,0x7F,0x36,0x00}}, // 'w'
    {{0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}}, // 'x'
    {{0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}}, // 'y'
    {{0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}}, // 'z'
    {{0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}}, // '{'
    {{0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}}, // '|'
    {{0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}}, // '}'
    {{0x00,0x32,0x4C,0x00,0x00,0x00,0x00,0x00}}, // '~'
}};

// HLSL Shaders compiled once at initialization via D3DCompile.
constexpr const char *kGeShaderHlsl = R"(
cbuffer GeConstants : register(b0) {
    uint4 flags0; // x: has_tex, y: tex_func, z: alpha_from_tex, w: clear_mode
    uint4 flags1; // x: alpha_test_enabled, y: alpha_func, z: alpha_ref, w: alpha_mask
    float4 tex_xform; // xy: uv scale, zw: uv offset
};

struct VSIn {
    float4 pos : POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

Texture2D tex0 : register(t0);
SamplerState samp0 : register(s0);

PSIn VSMain(VSIn input) {
    PSIn o;
    o.pos = input.pos;
    o.uv  = input.uv * tex_xform.xy + tex_xform.zw;
    o.col = input.col;
    return o;
}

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

float4 PSMain(PSIn input) : SV_Target {
    if (flags0.w != 0u) {
        return input.col;
    }

    float4 out_col = input.col;
    if (flags0.x != 0u) {
        float4 texel = tex0.Sample(samp0, input.uv);
        float ta = (flags0.z != 0u) ? texel.a : 1.0f;

        if (flags0.z != 0u) {
            if (flags0.y == 0u || flags0.y == 2u) {
                out_col.a *= ta;
            } else if (flags0.y != 1u) {
                out_col.a = ta;
            }
        }

        if (flags1.x != 0u) {
            uint a_u8 = (uint)clamp(round(out_col.a * 255.0f), 0.0f, 255.0f);
            if (!alpha_passes(flags1.y, a_u8, flags1.z, flags1.w)) discard;
        }

        if (flags0.y == 0u) { // MODULATE
            out_col.rgb *= texel.rgb;
        } else if (flags0.y == 1u) { // DECAL
            out_col.rgb = lerp(out_col.rgb, texel.rgb, ta);
        } else if (flags0.y == 2u) { // BLEND
            out_col.rgb = out_col.rgb * (1.0f - texel.rgb) + texel.rgb;
        } else { // REPLACE / ADD fallback
            out_col.rgb = texel.rgb;
        }
    } else {
        if (flags1.x != 0u) {
            uint a_u8 = (uint)clamp(round(out_col.a * 255.0f), 0.0f, 255.0f);
            if (!alpha_passes(flags1.y, a_u8, flags1.z, flags1.w)) discard;
        }
    }

    return saturate(out_col);
}
)";

constexpr const char *kPostShaderHlsl = R"(
cbuffer PostConstants : register(b0) {
    float4 src_info;  // xy: texel size (1/w, 1/h), zw: internal res w, h
    float4 out_info;  // xy: viewport w, h, z: shader_preset, w: interp_t
    float4 fsr_info;  // x: filter_mode (0:Near,1:Lin,2:FSR1 Bal,3:FSR1 Ultra,4:FSR3 Temporal), y: frame_gen, z: scale_mode, w: sharp
};

struct VSIn {
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

Texture2D tex_curr : register(t0);
Texture2D tex_prev : register(t1);
SamplerState samp_lin : register(s0);

PSIn VSMain(VSIn input) {
    PSIn o;
    o.pos = float4(input.pos, 0.0f, 1.0f);
    o.uv  = input.uv;
    return o;
}

float luma(float3 c) {
    return dot(c, float3(0.299f, 0.587f, 0.114f));
}

// Fast 5-direction optical-flow motion estimator (invoked at most once per pixel).
float2 estimate_mv(float2 uv, float2 rcp) {
    float3 cC = tex_curr.Sample(samp_lin, uv).rgb;
    float3 p0 = tex_prev.Sample(samp_lin, uv).rgb;
    if (dot(abs(cC - p0), float3(1.0f, 1.0f, 1.0f)) < 0.018f) {
        return float2(0.0f, 0.0f);
    }
    float3 cE = tex_curr.Sample(samp_lin, uv + float2( rcp.x, 0.0f)).rgb;
    float3 cS = tex_curr.Sample(samp_lin, uv + float2(0.0f,  rcp.y)).rgb;
    float best_sad = dot(abs(cC - p0), float3(1.0f, 1.0f, 1.0f)) * 0.85f;
    float2 best_mv = float2(0.0f, 0.0f);
    [unroll]
    for (int i = 0; i < 4; ++i) {
        float2 d = (i == 0) ? float2( 2.0f,  0.0f) :
                   (i == 1) ? float2(-2.0f,  0.0f) :
                   (i == 2) ? float2( 0.0f,  2.0f) :
                              float2( 0.0f, -2.0f);
        float2 mv = d * rcp;
        float3 pC = tex_prev.Sample(samp_lin, uv + mv).rgb;
        float3 pE = tex_prev.Sample(samp_lin, uv + mv + float2( rcp.x, 0.0f)).rgb;
        float3 pS = tex_prev.Sample(samp_lin, uv + mv + float2(0.0f,  rcp.y)).rgb;
        float sad = (dot(abs(cC - pC), float3(1.0f, 1.0f, 1.0f)) +
                     dot(abs(cE - pE) + abs(cS - pS), float3(0.5f, 0.5f, 0.5f))) * 0.55f;
        if (sad < best_sad) {
            best_sad = sad;
            best_mv = mv;
        }
    }
    return best_mv;
}

float3 sample_base(float2 uv) {
    if ((int)round(fsr_info.x) == 0) {
        uv = (floor(uv * src_info.zw) + 0.5f) * src_info.xy;
    }
    return tex_curr.Sample(samp_lin, uv).rgb;
}

float3 apply_temporal_fsr3(float3 col, float2 uv, float2 rcp, int filt) {
    if (out_info.w < 0.999f) {
        if ((int)round(fsr_info.y) == 1) {
            float2 mv = estimate_mv(uv, rcp);
            float t = out_info.w;
            float3 fwd = tex_prev.Sample(samp_lin, uv + mv * t).rgb;
            float3 bwd = tex_curr.Sample(samp_lin, uv - mv * (1.0f - t)).rgb;
            return lerp(fwd, bwd, t);
        }
        float3 prv = tex_prev.Sample(samp_lin, uv).rgb;
        return lerp(prv, col, out_info.w);
    }
    if (filt == 4) {
        float2 mv = estimate_mv(uv, rcp);
        float3 prv = tex_prev.Sample(samp_lin, uv + mv).rgb;
        float3 n = tex_curr.Sample(samp_lin, uv + float2(0.0f, -rcp.y)).rgb;
        float3 s = tex_curr.Sample(samp_lin, uv + float2(0.0f,  rcp.y)).rgb;
        float3 e = tex_curr.Sample(samp_lin, uv + float2( rcp.x, 0.0f)).rgb;
        float3 w = tex_curr.Sample(samp_lin, uv + float2(-rcp.x, 0.0f)).rgb;
        float3 mn = min(col, min(min(n, s), min(e, w)));
        float3 mx = max(col, max(max(n, s), max(e, w)));
        return lerp(col, clamp(prv, mn, mx), 0.28f);
    }
    return col;
}

// GPU FidelityFX FSR EASU directional edge-adaptive reconstruct + RCAS contrast sharpen.
float3 apply_fsr_rcas(float2 uv, float2 rcp, float sharp) {
    float3 e = sample_base(uv);
    float3 n = sample_base(uv + float2(0.0f, -rcp.y));
    float3 s = sample_base(uv + float2(0.0f,  rcp.y));
    float3 w = sample_base(uv + float2(-rcp.x, 0.0f));
    float3 ea = sample_base(uv + float2( rcp.x, 0.0f));
    float3 nw = sample_base(uv + float2(-rcp.x, -rcp.y));
    float3 ne = sample_base(uv + float2( rcp.x, -rcp.y));
    float3 sw = sample_base(uv + float2(-rcp.x,  rcp.y));
    float3 se = sample_base(uv + float2( rcp.x,  rcp.y));

    // Edge-directed EASU blend along the flatter gradient axis to smooth stair-stepping.
    float gx = abs(luma(ea) - luma(w));
    float gy = abs(luma(s) - luma(n));
    float2 dir = (gx > gy) ? float2(0.0f, rcp.y * 0.35f) : float2(rcp.x * 0.35f, 0.0f);
    float3 easu = e * 0.52f + 0.24f * (sample_base(uv + dir) + sample_base(uv - dir));
    float3 mn = min(e, min(min(n, s), min(w, ea)));
    float3 mx = max(e, max(max(n, s), max(w, ea)));
    easu = clamp(easu, mn, mx);

    // RCAS (Robust Contrast-Adaptive Sharpening) strictly clamped against overshoot halos.
    float3 mn4 = min(min(n, s), min(w, ea));
    float3 mx4 = max(max(n, s), max(w, ea));
    float3 minL = min(mn4, easu);
    float3 maxL = max(mx4, easu);
    float3 hitMin = minL / max(4.0f * maxL, float3(1e-4f, 1e-4f, 1e-4f));
    float3 hitMax = (1.0f - maxL) / max(4.0f * minL - 4.0f, float3(-1e-4f, -1e-4f, -1e-4f));
    float3 lobe = max(-hitMin, -hitMax);
    float peak = -1.0f / lerp(10.0f, 4.5f, saturate(sharp));
    float3 wgt = clamp(lobe * 0.25f, float3(peak, peak, peak), float3(0.0f, 0.0f, 0.0f));
    float rcpL = 1.0f / max(1.0f + 4.0f * ((wgt.r + wgt.g + wgt.b) * 0.333333f), 0.25f);
    float w_avg = (wgt.r + wgt.g + wgt.b) * 0.333333f;
    float3 rcas = (easu + w_avg * (n + s + w + ea)) * rcpL;
    // Also suppress diagonal ringing via 3x3 bounds
    float3 mn9 = min(mn, min(min(nw, ne), min(sw, se)));
    float3 mx9 = max(mx, max(max(nw, ne), max(sw, se)));
    return clamp(rcas, mn9, mx9);
}

// Fast FXAA edge anti-aliasing across internal resolution buffer.
float3 apply_fxaa(float2 uv, float2 rcp) {
    float3 cM = sample_base(uv);
    float3 cNW = sample_base(uv + float2(-rcp.x, -rcp.y));
    float3 cNE = sample_base(uv + float2( rcp.x, -rcp.y));
    float3 cSW = sample_base(uv + float2(-rcp.x,  rcp.y));
    float3 cSE = sample_base(uv + float2( rcp.x,  rcp.y));

    float lNW = luma(cNW), lNE = luma(cNE), lSW = luma(cSW), lSE = luma(cSE), lM = luma(cM);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if ((lMax - lMin) < max(0.04f, lMax * 0.12f)) return cM;

    float2 dir;
    dir.x = -((lNW + lNE) - (lSW + lSE));
    dir.y =  ((lNW + lSW) - (lNE + lSE));
    float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125f, 1.0f / 128.0f);
    float rcpDirMin = 1.0f / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-6.0f, -6.0f), float2(6.0f, 6.0f)) * rcp;

    float3 rgbA = 0.5f * (sample_base(uv + dir * (1.0f / 3.0f - 0.5f)) +
                          sample_base(uv + dir * (2.0f / 3.0f - 0.5f)));
    float3 rgbB = rgbA * 0.5f + 0.25f * (sample_base(uv + dir * -0.5f) + sample_base(uv + dir * 0.5f));
    float lB = luma(rgbB);
    return (lB < lMin || lB > lMax) ? rgbA : rgbB;
}

float4 PSMain(PSIn input) : SV_Target {
    int preset = (int)round(out_info.z);
    int filt = (int)round(fsr_info.x);
    float2 rcp = src_info.xy;

    float3 col;
    if (filt >= 2) {
        col = apply_fsr_rcas(input.uv, rcp, fsr_info.w);
    } else if (preset != 0 && filt != 0) {
        col = apply_fxaa(input.uv, rcp);
    } else {
        col = sample_base(input.uv);
    }
    col = apply_temporal_fsr3(col, input.uv, rcp, filt);

    if (preset == 0) {
        return float4(col, 1.0f);
    }

    if (preset == 2) { // Persona Vibrance + micro-sharpen
        float3 blur = 0.25f * (sample_base(input.uv + float2(rcp.x, 0)) + sample_base(input.uv - float2(rcp.x, 0)) +
                               sample_base(input.uv + float2(0, rcp.y)) + sample_base(input.uv - float2(0, rcp.y)));
        col = saturate(col + (col - blur) * 0.28f);
        float maxC = max(col.r, max(col.g, col.b));
        float minC = min(col.r, min(col.g, col.b));
        float sat = maxC - minC;
        float lm = luma(col);
        col = saturate(lerp(float3(lm, lm, lm), col, 1.0f + (1.0f - sat) * 0.26f));
        col = saturate(col * (col * (col * 0.14f + 0.88f) - 0.02f) * 1.03f);
    } else if (preset == 3) { // PSP LCD / CRT Scanlines
        float scan = sin(input.uv.y * 272.0f * 3.14159265f * 2.0f);
        float grille = sin(input.uv.x * out_info.x * 1.15f);
        float mask = 0.90f + 0.10f * scan;
        float sub = 0.96f + 0.04f * grille;
        float3 bloom = 0.25f * (sample_base(input.uv + float2(rcp.x * 1.5f, 0)) +
                                sample_base(input.uv - float2(rcp.x * 1.5f, 0)) +
                                sample_base(input.uv + float2(0, rcp.y * 1.5f)) +
                                sample_base(input.uv - float2(0, rcp.y * 1.5f)));
        col = saturate((col * 1.06f + max(bloom - 0.55f, 0.0f) * 0.25f) * mask * sub);
    } else if (preset == 4) { // Crisp Bloom + Sharpen
        float3 b0 = sample_base(input.uv + float2( rcp.x * 2.5f,  rcp.y * 2.5f));
        float3 b1 = sample_base(input.uv + float2(-rcp.x * 2.5f,  rcp.y * 2.5f));
        float3 b2 = sample_base(input.uv + float2( rcp.x * 2.5f, -rcp.y * 2.5f));
        float3 b3 = sample_base(input.uv + float2(-rcp.x * 2.5f, -rcp.y * 2.5f));
        float3 glow = max((b0 + b1 + b2 + b3) * 0.25f - 0.62f, 0.0f);
        float3 lap = 0.25f * (sample_base(input.uv + float2(rcp.x, 0)) + sample_base(input.uv - float2(rcp.x, 0)) +
                              sample_base(input.uv + float2(0, rcp.y)) + sample_base(input.uv - float2(0, rcp.y)));
        col = saturate(col + (col - lap) * 0.42f + glow * 0.45f);
    } else if (preset == 5) { // Cel Ink Outline
        float n = luma(sample_base(input.uv + float2(0.0f, -rcp.y)));
        float s = luma(sample_base(input.uv + float2(0.0f,  rcp.y)));
        float e = luma(sample_base(input.uv + float2( rcp.x, 0.0f)));
        float w = luma(sample_base(input.uv + float2(-rcp.x, 0.0f)));
        float edge = saturate((abs(n - s) + abs(e - w)) * 2.2f - 0.16f);
        edge = min(edge, 0.72f);
        float lm = luma(col);
        col = saturate(lerp(float3(lm, lm, lm), col, 1.18f) * (1.0f - edge * 0.75f));
    } else if (preset == 6) { // PSP Handheld LCD
        float gy = 0.93f + 0.07f * sin(input.uv.y * 272.0f * 6.283185f);
        float gx = 0.94f + 0.06f * sin(input.uv.x * 480.0f * 6.283185f);
        col = saturate(pow(max(col, 0.0f), 0.95f) * 1.08f * gx * gy);
    } else if (preset == 7) { // Warm Retro Film
        float2 d = input.uv - 0.5f;
        float vig = clamp(1.0f - dot(d, d) * 0.45f, 0.65f, 1.0f);
        float3 warm = float3(col.r * 1.06f + 0.015f, col.g * 1.01f, col.b * 0.93f);
        col = saturate(warm * vig);
    } else if (preset == 8) { // CAS Adaptive Sharpen
        float3 a = sample_base(input.uv + float2( rcp.x, 0.0f));
        float3 b = sample_base(input.uv + float2(-rcp.x, 0.0f));
        float3 c = sample_base(input.uv + float2(0.0f,  rcp.y));
        float3 d = sample_base(input.uv + float2(0.0f, -rcp.y));
        float3 mn = min(col, min(min(a, b), min(c, d)));
        float3 mx = max(col, max(max(a, b), max(c, d)));
        float3 sharp = col + (col * 4.0f - (a + b + c + d)) * 0.18f;
        col = clamp(sharp, mn, mx);
    }

    return float4(col, 1.0f);
}
)";

constexpr const char *kUiShaderHlsl = R"(
struct VSIn {
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

Texture2D ui_tex : register(t0);
SamplerState ui_samp : register(s0);

PSIn VSMain(VSIn input) {
    PSIn o;
    o.pos = float4(input.pos, 0.0f, 1.0f);
    o.uv  = input.uv;
    o.col = input.col;
    return o;
}

float4 PSMain(PSIn input) : SV_Target {
    if (input.uv.x < 0.0f) {
        return input.col;
    }
    float mask = ui_tex.Sample(ui_samp, input.uv).r;
    return float4(input.col.rgb, input.col.a * mask);
}
)";

struct GeVertex {
    float x, y, z, w;
    float u, v;
    std::uint32_t col;
};

struct PostVertex {
    float x, y, u, v;
};

struct UiVertex {
    float x, y, u, v;
    std::uint32_t col;
};

struct GeConstants {
    std::uint32_t flags0[4]{};
    std::uint32_t flags1[4]{};
    float tex_xform[4]{1.0f, 1.0f, 0.0f, 0.0f};
};

struct PostConstants {
    float src_info[4]{};
    float out_info[4]{};
    float fsr_info[4]{};
};

struct CachedGpuTexture {
    ID3D11Texture2D *tex{};
    ID3D11ShaderResourceView *srv{};
    int orig_w{};
    int orig_h{};
    int gpu_w{};
    int gpu_h{};
    std::uint64_t pack_id{};
    std::uint64_t last_used{};
};

struct GpuRenderTarget {
    ID3D11Texture2D *color{};
    ID3D11RenderTargetView *rtv{};
    ID3D11ShaderResourceView *srv{};
    ID3D11Texture2D *depth{};
    ID3D11DepthStencilView *dsv{};
    int w{};
    int h{};
    bool drawn_this_frame{false};
    std::uint64_t last_used{};
};

void safe_release(IUnknown *obj) {
    if (obj != nullptr) obj->Release();
}

std::array<float, 16> mul_mat4(const std::array<float, 16> &a, const std::array<float, 16> &b) {
    std::array<float, 16> out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[static_cast<std::size_t>(k) * 4u + row] * b[static_cast<std::size_t>(col) * 4u + k];
            }
            out[static_cast<std::size_t>(col) * 4u + row] = sum;
        }
    }
    return out;
}

std::array<float, 4> mul_mat4_vec4(const std::array<float, 16> &m, const std::array<float, 4> &v) {
    std::array<float, 4> out{};
    for (int row = 0; row < 4; ++row) {
        out[row] = m[row] * v[0] + m[4 + row] * v[1] + m[8 + row] * v[2] + m[12 + row] * v[3];
    }
    return out;
}

D3D11_COMPARISON_FUNC map_depth_func(std::uint32_t fn) noexcept {
    switch (fn) {
    case 0u: return D3D11_COMPARISON_NEVER;
    case 1u: return D3D11_COMPARISON_ALWAYS;
    case 2u: return D3D11_COMPARISON_EQUAL;
    case 3u: return D3D11_COMPARISON_NOT_EQUAL;
    case 4u: return D3D11_COMPARISON_LESS;
    case 5u: return D3D11_COMPARISON_LESS_EQUAL;
    case 6u: return D3D11_COMPARISON_GREATER;
    case 7u: return D3D11_COMPARISON_GREATER_EQUAL;
    default: return D3D11_COMPARISON_GREATER_EQUAL;
    }
}

D3D11_BLEND map_blend_factor(std::uint32_t factor, bool is_src) noexcept {
    switch (factor) {
    case 0u: return is_src ? D3D11_BLEND_DEST_COLOR : D3D11_BLEND_SRC_COLOR;
    case 1u: return is_src ? D3D11_BLEND_INV_DEST_COLOR : D3D11_BLEND_INV_SRC_COLOR;
    case 2u: return D3D11_BLEND_SRC_ALPHA;
    case 3u: return D3D11_BLEND_INV_SRC_ALPHA;
    case 4u: return D3D11_BLEND_DEST_ALPHA;
    case 5u: return D3D11_BLEND_INV_DEST_ALPHA;
    case 6u:
    case 8u: return D3D11_BLEND_ONE;
    case 7u:
    case 9u: return D3D11_BLEND_ZERO;
    case 10u: return D3D11_BLEND_BLEND_FACTOR;
    default: return is_src ? D3D11_BLEND_ONE : D3D11_BLEND_ZERO;
    }
}

D3D11_BLEND_OP map_blend_op(std::uint32_t eq) noexcept {
    switch (eq) {
    case 1u: return D3D11_BLEND_OP_SUBTRACT;
    case 2u: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 3u: return D3D11_BLEND_OP_MIN;
    case 4u: return D3D11_BLEND_OP_MAX;
    case 0u:
    default: return D3D11_BLEND_OP_ADD;
    }
}

#endif

} // namespace

struct D3D11GpuBackend::Impl {
#if defined(_WIN32)
    SDL_Window *window{};
    HWND hwnd{};
    ID3D11Device *dev{};
    ID3D11DeviceContext *ctx{};
    IDXGISwapChain *swapchain{};
    ID3D11RenderTargetView *backbuffer_rtv{};

    ID3D11VertexShader *ge_vs{};
    ID3D11PixelShader *ge_ps{};
    ID3D11InputLayout *ge_il{};
    ID3D11Buffer *ge_vb{};
    ID3D11Buffer *ge_cb{};

    ID3D11VertexShader *post_vs{};
    ID3D11PixelShader *post_ps{};
    ID3D11InputLayout *post_il{};
    ID3D11Buffer *post_vb{};
    ID3D11Buffer *post_cb{};

    ID3D11VertexShader *ui_vs{};
    ID3D11PixelShader *ui_ps{};
    ID3D11InputLayout *ui_il{};
    ID3D11Buffer *ui_vb{};

    ID3D11SamplerState *samp_nearest_wrap{};
    ID3D11SamplerState *samp_nearest_clamp{};
    ID3D11SamplerState *samp_linear_wrap{};
    ID3D11SamplerState *samp_linear_clamp{};

    ID3D11RasterizerState *rast_none{};
    ID3D11RasterizerState *rast_cw{};
    ID3D11RasterizerState *rast_ccw{};
    ID3D11BlendState *blend_ui{};

    ID3D11Texture2D *font_tex{};
    ID3D11ShaderResourceView *font_srv{};

    // Fallback EDRAM CPU upload texture + immutable curr/prev snapshots for GPU Frame Gen & display ticks.
    ID3D11Texture2D *edram_tex{};
    ID3D11ShaderResourceView *edram_srv{};
    ID3D11Texture2D *curr_scene_tex{};
    ID3D11ShaderResourceView *curr_scene_srv{};
    int curr_scene_w{};
    int curr_scene_h{};
    ID3D11Texture2D *prev_scene_tex{};
    ID3D11ShaderResourceView *prev_scene_srv{};
    int prev_scene_w{};
    int prev_scene_h{};

    ID3D11ShaderResourceView *active_scene_srv{};
    int active_scene_w{static_cast<int>(kNativeW)};
    int active_scene_h{static_cast<int>(kNativeH)};
    bool have_prev_scene{false};

    std::unordered_map<std::uint64_t, ID3D11DepthStencilState *> ds_cache;
    std::unordered_map<std::uint64_t, ID3D11BlendState *> blend_cache;
    std::unordered_map<std::uint64_t, CachedGpuTexture> textures;
    std::unordered_map<std::uint32_t, CachedGpuTexture> dynamic_textures;
    std::unordered_map<std::uint32_t, std::pair<std::uint64_t, int>> tex_churn;
    std::unordered_map<std::uint32_t, GpuRenderTarget> targets;

    std::vector<GeVertex> ge_verts;
    std::vector<UiVertex> ui_verts;
    std::vector<std::uint32_t> xbrz_scratch;
    float ui_logical_w{450.0f};
    float ui_logical_h{276.0f};
    std::uint64_t draw_serial{};

    bool init_swapchain_rtv(int w, int h) {
        safe_release(backbuffer_rtv);
        backbuffer_rtv = nullptr;
        if (w <= 0 || h <= 0) return false;
        HRESULT hr = swapchain->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) return false;
        ID3D11Texture2D *bb = nullptr;
        hr = swapchain->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void **>(&bb));
        if (FAILED(hr) || bb == nullptr) return false;
        hr = dev->CreateRenderTargetView(bb, nullptr, &backbuffer_rtv);
        bb->Release();
        return SUCCEEDED(hr);
    }

    ID3D11DepthStencilState *get_depth_state(const DepthState &ds, bool clear_mode, std::uint32_t clear_flags) {
        const bool test = !clear_mode && ds.test_enabled;
        const bool write = clear_mode ? ((clear_flags & 4u) != 0u) : ds.write_enabled;
        const std::uint32_t fn = clear_mode ? 1u : ds.function;
        const std::uint64_t key = (static_cast<std::uint64_t>(test ? 1u : 0u)) |
                                  (static_cast<std::uint64_t>(write ? 1u : 0u) << 1u) |
                                  (static_cast<std::uint64_t>(fn & 7u) << 2u);
        auto it = ds_cache.find(key);
        if (it != ds_cache.end()) return it->second;

        D3D11_DEPTH_STENCIL_DESC desc{};
        desc.DepthEnable = (test || write) ? TRUE : FALSE;
        desc.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = test ? map_depth_func(fn) : D3D11_COMPARISON_ALWAYS;
        ID3D11DepthStencilState *state = nullptr;
        dev->CreateDepthStencilState(&desc, &state);
        ds_cache.emplace(key, state);
        return state;
    }

    ID3D11BlendState *get_blend_state(const BlendState &bs, bool clear_mode) {
        const bool enabled = !clear_mode && bs.enabled;
        const std::uint64_t key = enabled
            ? (1ull | (static_cast<std::uint64_t>(bs.source_factor) << 1u) |
               (static_cast<std::uint64_t>(bs.destination_factor) << 8u) |
               (static_cast<std::uint64_t>(bs.equation) << 16u))
            : 0ull;
        auto it = blend_cache.find(key);
        if (it != blend_cache.end()) return it->second;

        D3D11_BLEND_DESC desc{};
        desc.RenderTarget[0].BlendEnable = enabled ? TRUE : FALSE;
        desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (enabled) {
            desc.RenderTarget[0].SrcBlend = map_blend_factor(bs.source_factor, true);
            desc.RenderTarget[0].DestBlend = map_blend_factor(bs.destination_factor, false);
            desc.RenderTarget[0].BlendOp = map_blend_op(bs.equation);
            desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
            desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
            desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        }
        ID3D11BlendState *state = nullptr;
        dev->CreateBlendState(&desc, &state);
        blend_cache.emplace(key, state);
        return state;
    }

    void destroy_targets() {
        for (auto &[addr, rt] : targets) {
            (void)addr;
            safe_release(rt.color);
            safe_release(rt.rtv);
            safe_release(rt.srv);
            safe_release(rt.depth);
            safe_release(rt.dsv);
        }
        targets.clear();
        active_scene_srv = nullptr;
        have_prev_scene = false;
    }

    void destroy_textures() {
        for (auto &[k, t] : textures) {
            (void)k;
            safe_release(t.tex);
            safe_release(t.srv);
        }
        textures.clear();
        for (auto &[a, t] : dynamic_textures) {
            (void)a;
            safe_release(t.tex);
            safe_release(t.srv);
        }
        dynamic_textures.clear();
        tex_churn.clear();
    }

    GpuRenderTarget *get_or_create_target(std::uint32_t addr, int scale) {
        const std::uint32_t norm = addr & 0x1FFFFFFFu;
        const int req_w = static_cast<int>(kNativeW) * std::clamp(scale, 1, 4);
        const int req_h = static_cast<int>(kNativeH) * std::clamp(scale, 1, 4);
        auto &rt = targets[norm];
        if (rt.color != nullptr && rt.w == req_w && rt.h == req_h) {
            return &rt;
        }
        safe_release(rt.color);
        safe_release(rt.rtv);
        safe_release(rt.srv);
        safe_release(rt.depth);
        safe_release(rt.dsv);
        rt = GpuRenderTarget{};

        D3D11_TEXTURE2D_DESC cdesc{};
        cdesc.Width = static_cast<UINT>(req_w);
        cdesc.Height = static_cast<UINT>(req_h);
        cdesc.MipLevels = 1;
        cdesc.ArraySize = 1;
        cdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        cdesc.SampleDesc.Count = 1;
        cdesc.Usage = D3D11_USAGE_DEFAULT;
        cdesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&cdesc, nullptr, &rt.color))) return nullptr;
        if (FAILED(dev->CreateRenderTargetView(rt.color, nullptr, &rt.rtv))) return nullptr;
        if (FAILED(dev->CreateShaderResourceView(rt.color, nullptr, &rt.srv))) return nullptr;

        D3D11_TEXTURE2D_DESC ddesc = cdesc;
        ddesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        ddesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(dev->CreateTexture2D(&ddesc, nullptr, &rt.depth))) return nullptr;
        if (FAILED(dev->CreateDepthStencilView(rt.depth, nullptr, &rt.dsv))) return nullptr;

        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        ctx->ClearRenderTargetView(rt.rtv, black);
        ctx->ClearDepthStencilView(rt.dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        rt.w = req_w;
        rt.h = req_h;
        return &rt;
    }

    const CachedGpuTexture *fetch_texture(const psprecomp::GuestMemory &memory, const TextureState &tex,
        TexturePackManager &pack, const HwGpuSettings &cfg) {
        if (!tex.enabled || tex.width == 0u || tex.height == 0u || tex.address == 0u) return nullptr;
        const std::uint64_t base_key = texture_key(memory, tex);

        thread_local std::vector<std::uint32_t> raw_rgba;
        const std::uint32_t norm_addr = tex.address & 0x1FFFFFFFu;
        auto &churn_entry = tex_churn[norm_addr];
        if (churn_entry.first != base_key) {
            churn_entry.first = base_key;
            if (churn_entry.second < 10) ++churn_entry.second;
        }
        const bool is_video = tex.width >= 480u && tex.height >= 240u && tex.format == TextureFormat::Rgba8888;
        const bool is_render_target = targets.contains(norm_addr);
        const HdTextureImage *hd_img = nullptr;
        std::uint64_t pack_id = 0u;
        if (!is_video && !is_render_target && cfg.hd_textures && pack.has_entries()) {
            hd_img = pack.lookup_or_queue(memory, tex, pack_id);
        }

        const bool is_video_or_dynamic = hd_img == nullptr && (is_video || churn_entry.second >= 2);
        const bool eligible_2d = !is_video_or_dynamic && hd_img == nullptr && !is_render_target && tex.width <= 512u && tex.height <= 512u;
        const int active_xbrz = (cfg.xbrz_scale >= 2 && eligible_2d) ? cfg.xbrz_scale : 0;
        const bool active_hd_detail = (cfg.hd_textures && active_xbrz == 0 && eligible_2d);
        const std::uint64_t cache_key = base_key ^ (static_cast<std::uint64_t>(active_xbrz) << 58u) ^
                                        (static_cast<std::uint64_t>(active_hd_detail ? 1u : 0u) << 57u) ^
                                        (static_cast<std::uint64_t>(cfg.prompt_style) << 54u) ^
                                        (pack_id * 0x9E3779B97F4A7C15ull);
        ++draw_serial;

        if (is_video_or_dynamic) {
            auto dit = dynamic_textures.find(norm_addr);
            if (dit != dynamic_textures.end() && dit->second.pack_id == base_key &&
                dit->second.orig_w == tex.width && dit->second.orig_h == tex.height) {
                dit->second.last_used = draw_serial;
                return &dit->second;
            }
            if (!decode_texture(memory, tex, raw_rgba) || raw_rgba.empty()) return nullptr;
            if (dit != dynamic_textures.end() && dit->second.tex != nullptr &&
                dit->second.gpu_w == static_cast<int>(tex.width) && dit->second.gpu_h == static_cast<int>(tex.height)) {
                ctx->UpdateSubresource(dit->second.tex, 0, nullptr, raw_rgba.data(),
                    static_cast<UINT>(tex.width * 4u), 0);
                dit->second.pack_id = base_key;
                dit->second.last_used = draw_serial;
                return &dit->second;
            }
            if (dit != dynamic_textures.end()) {
                safe_release(dit->second.tex);
                safe_release(dit->second.srv);
                dynamic_textures.erase(dit);
            }
            D3D11_TEXTURE2D_DESC dtdesc{};
            dtdesc.Width = tex.width;
            dtdesc.Height = tex.height;
            dtdesc.MipLevels = 1;
            dtdesc.ArraySize = 1;
            dtdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            dtdesc.SampleDesc.Count = 1;
            dtdesc.Usage = D3D11_USAGE_DEFAULT;
            dtdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA dsub{raw_rgba.data(), static_cast<UINT>(tex.width * 4u), 0};
            CachedGpuTexture dyn{};
            dyn.orig_w = tex.width;
            dyn.orig_h = tex.height;
            dyn.gpu_w = tex.width;
            dyn.gpu_h = tex.height;
            dyn.pack_id = base_key;
            dyn.last_used = draw_serial;
            if (FAILED(dev->CreateTexture2D(&dtdesc, &dsub, &dyn.tex)) ||
                FAILED(dev->CreateShaderResourceView(dyn.tex, nullptr, &dyn.srv))) {
                safe_release(dyn.tex);
                safe_release(dyn.srv);
                return nullptr;
            }
            return &dynamic_textures.emplace(norm_addr, dyn).first->second;
        }

        if (auto it = textures.find(cache_key); it != textures.end()) {
            it->second.last_used = draw_serial;
            return &it->second;
        }

        const std::uint32_t *upload_ptr = nullptr;
        int upload_w = tex.width;
        int upload_h = tex.height;
        if (hd_img != nullptr && !hd_img->pixels.empty()) {
            upload_ptr = hd_img->pixels.data();
            upload_w = hd_img->width;
            upload_h = hd_img->height;
        } else {
            if (!decode_texture(memory, tex, raw_rgba) || raw_rgba.empty()) return nullptr;
            pack.maybe_dump_texture(memory, tex, raw_rgba.data());
            (void)patch_in_game_button_prompts(raw_rgba, tex.width, tex.height,
                static_cast<PromptStyle>(std::clamp(cfg.prompt_style, 0, 3)));
            if (active_xbrz >= 2) {
                upscale_texture_2d(raw_rgba.data(), tex.width, tex.height, active_xbrz, xbrz_scratch, upload_w, upload_h);
                upload_ptr = xbrz_scratch.data();
            } else if (active_hd_detail) {
                upscale_hd_detail_2x(raw_rgba.data(), tex.width, tex.height, xbrz_scratch);
                upload_w = tex.width * 2;
                upload_h = tex.height * 2;
                upload_ptr = xbrz_scratch.data();
            } else {
                upload_ptr = raw_rgba.data();
            }
        }

        if (textures.size() >= kMaxGpuTextures) {
            auto oldest = std::min_element(textures.begin(), textures.end(),
                [](const auto &a, const auto &b) { return a.second.last_used < b.second.last_used; });
            if (oldest != textures.end()) {
                safe_release(oldest->second.tex);
                safe_release(oldest->second.srv);
                textures.erase(oldest);
            }
        }

        D3D11_TEXTURE2D_DESC tdesc{};
        tdesc.Width = static_cast<UINT>(upload_w);
        tdesc.Height = static_cast<UINT>(upload_h);
        tdesc.MipLevels = 1;
        tdesc.ArraySize = 1;
        tdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        tdesc.SampleDesc.Count = 1;
        tdesc.Usage = D3D11_USAGE_IMMUTABLE;
        tdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA sub{};
        sub.pSysMem = upload_ptr;
        sub.SysMemPitch = static_cast<UINT>(upload_w * 4);

        CachedGpuTexture gpu_tex{};
        gpu_tex.orig_w = tex.width;
        gpu_tex.orig_h = tex.height;
        gpu_tex.gpu_w = upload_w;
        gpu_tex.gpu_h = upload_h;
        gpu_tex.pack_id = pack_id;
        gpu_tex.last_used = draw_serial;
        if (FAILED(dev->CreateTexture2D(&tdesc, &sub, &gpu_tex.tex)) ||
            FAILED(dev->CreateShaderResourceView(gpu_tex.tex, nullptr, &gpu_tex.srv))) {
            safe_release(gpu_tex.tex);
            safe_release(gpu_tex.srv);
            return nullptr;
        }
        return &textures.emplace(cache_key, gpu_tex).first->second;
    }

    void latch_scene_snapshot(ID3D11ShaderResourceView *src_srv, int w, int h) {
        if (src_srv == nullptr || w <= 0 || h <= 0) return;
        ID3D11Resource *src_res = nullptr;
        src_srv->GetResource(&src_res);
        if (src_res == nullptr) return;

        if (curr_scene_tex == nullptr || curr_scene_w != w || curr_scene_h != h) {
            safe_release(curr_scene_srv);
            safe_release(curr_scene_tex);
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = static_cast<UINT>(w);
            desc.Height = static_cast<UINT>(h);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (SUCCEEDED(dev->CreateTexture2D(&desc, nullptr, &curr_scene_tex))) {
                dev->CreateShaderResourceView(curr_scene_tex, nullptr, &curr_scene_srv);
                curr_scene_w = w;
                curr_scene_h = h;
            }
        }
        if (curr_scene_tex != nullptr && curr_scene_srv != nullptr) {
            ctx->CopyResource(curr_scene_tex, src_res);
            active_scene_srv = curr_scene_srv;
            active_scene_w = w;
            active_scene_h = h;
        }
        src_res->Release();
    }
#endif
};

D3D11GpuBackend::D3D11GpuBackend() : impl_(new Impl()) {}

D3D11GpuBackend::~D3D11GpuBackend() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool D3D11GpuBackend::active() const noexcept {
#if defined(_WIN32)
    return impl_ != nullptr && impl_->dev != nullptr && impl_->swapchain != nullptr;
#else
    return false;
#endif
}

bool D3D11GpuBackend::initialize(SDL_Window *window, const std::string &game_title, const HwGpuSettings &settings) {
    shutdown();
    settings_ = settings;
    settings_.internal_scale = std::clamp(settings_.internal_scale, 1, 4);
#if !defined(_WIN32) || !defined(P2_HAS_SDL3)
    (void)window;
    (void)game_title;
    return false;
#else
    if (window == nullptr) return false;
    HWND hwnd = static_cast<HWND>(
        SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (hwnd == nullptr) return false;

    int win_w = 960, win_h = 544;
    SDL_GetWindowSizeInPixels(window, &win_w, &win_h);
    out_w_ = std::max(win_w, 1);
    out_h_ = std::max(win_h, 1);

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = static_cast<UINT>(out_w_);
    scd.BufferDesc.Height = static_cast<UINT>(out_h_);
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2,
        D3D11_SDK_VERSION, &scd, &impl_->swapchain, &impl_->dev, nullptr, &impl_->ctx);
    if (FAILED(hr)) {
        // Fallback without FLIP_DISCARD on older Win7/DXGI drivers.
        scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        scd.BufferCount = 1;
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2,
            D3D11_SDK_VERSION, &scd, &impl_->swapchain, &impl_->dev, nullptr, &impl_->ctx);
    }
    if (FAILED(hr) || impl_->dev == nullptr || impl_->swapchain == nullptr) {
        std::cerr << "[d3d11] Failed to initialize hardware device (hr=0x" << std::hex << hr << std::dec << ")\n";
        shutdown();
        return false;
    }

    impl_->window = window;
    impl_->hwnd = hwnd;

    ID3D11Texture2D *bb = nullptr;
    hr = impl_->swapchain->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void **>(&bb));
    if (FAILED(hr) || bb == nullptr || FAILED(impl_->dev->CreateRenderTargetView(bb, nullptr, &impl_->backbuffer_rtv))) {
        safe_release(bb);
        shutdown();
        return false;
    }
    bb->Release();

    const auto compile_shader = [](const char *src, const char *entry, const char *target, ID3DBlob **blob) -> bool {
        ID3DBlob *err = nullptr;
        HRESULT res = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, entry, target,
            D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, blob, &err);
        if (FAILED(res)) {
            if (err != nullptr) {
                std::cerr << "[d3d11] Shader error (" << entry << "): "
                          << static_cast<const char *>(err->GetBufferPointer()) << "\n";
                err->Release();
            }
            return false;
        }
        safe_release(err);
        return true;
    };

    ID3DBlob *vsb = nullptr, *psb = nullptr;
    if (!compile_shader(kGeShaderHlsl, "VSMain", "vs_4_0", &vsb) ||
        !compile_shader(kGeShaderHlsl, "PSMain", "ps_4_0", &psb)) {
        safe_release(vsb);
        safe_release(psb);
        shutdown();
        return false;
    }
    impl_->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &impl_->ge_vs);
    impl_->dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &impl_->ge_ps);
    const D3D11_INPUT_ELEMENT_DESC ge_ied[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(GeVertex, x), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(GeVertex, u), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(GeVertex, col), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    impl_->dev->CreateInputLayout(ge_ied, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &impl_->ge_il);
    vsb->Release();
    psb->Release();

    if (!compile_shader(kPostShaderHlsl, "VSMain", "vs_4_0", &vsb) ||
        !compile_shader(kPostShaderHlsl, "PSMain", "ps_4_0", &psb)) {
        safe_release(vsb);
        safe_release(psb);
        shutdown();
        return false;
    }
    impl_->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &impl_->post_vs);
    impl_->dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &impl_->post_ps);
    const D3D11_INPUT_ELEMENT_DESC post_ied[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(PostVertex, x), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(PostVertex, u), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    impl_->dev->CreateInputLayout(post_ied, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &impl_->post_il);
    vsb->Release();
    psb->Release();

    if (!compile_shader(kUiShaderHlsl, "VSMain", "vs_4_0", &vsb) ||
        !compile_shader(kUiShaderHlsl, "PSMain", "ps_4_0", &psb)) {
        safe_release(vsb);
        safe_release(psb);
        shutdown();
        return false;
    }
    impl_->dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &impl_->ui_vs);
    impl_->dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &impl_->ui_ps);
    const D3D11_INPUT_ELEMENT_DESC ui_ied[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(UiVertex, x), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(UiVertex, u), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(UiVertex, col), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    impl_->dev->CreateInputLayout(ui_ied, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &impl_->ui_il);
    vsb->Release();
    psb->Release();

    D3D11_BUFFER_DESC bdesc{};
    bdesc.Usage = D3D11_USAGE_DYNAMIC;
    bdesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bdesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bdesc.ByteWidth = kDynamicVbCapacity * sizeof(GeVertex);
    impl_->dev->CreateBuffer(&bdesc, nullptr, &impl_->ge_vb);

    bdesc.ByteWidth = 6 * sizeof(PostVertex);
    impl_->dev->CreateBuffer(&bdesc, nullptr, &impl_->post_vb);

    bdesc.ByteWidth = 16384 * sizeof(UiVertex);
    impl_->dev->CreateBuffer(&bdesc, nullptr, &impl_->ui_vb);

    bdesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bdesc.ByteWidth = sizeof(GeConstants);
    impl_->dev->CreateBuffer(&bdesc, nullptr, &impl_->ge_cb);

    bdesc.ByteWidth = sizeof(PostConstants);
    impl_->dev->CreateBuffer(&bdesc, nullptr, &impl_->post_cb);

    const auto make_sampler = [this](D3D11_FILTER f, D3D11_TEXTURE_ADDRESS_MODE addr) {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = f;
        sd.AddressU = addr;
        sd.AddressV = addr;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11SamplerState *s = nullptr;
        impl_->dev->CreateSamplerState(&sd, &s);
        return s;
    };
    impl_->samp_nearest_wrap = make_sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP);
    impl_->samp_nearest_clamp = make_sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP);
    impl_->samp_linear_wrap = make_sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_WRAP);
    impl_->samp_linear_clamp = make_sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);

    D3D11_RASTERIZER_DESC rdesc{};
    rdesc.FillMode = D3D11_FILL_SOLID;
    rdesc.ScissorEnable = TRUE;
    rdesc.DepthClipEnable = FALSE;
    rdesc.CullMode = D3D11_CULL_NONE;
    impl_->dev->CreateRasterizerState(&rdesc, &impl_->rast_none);
    rdesc.CullMode = D3D11_CULL_BACK;
    rdesc.FrontCounterClockwise = FALSE;
    impl_->dev->CreateRasterizerState(&rdesc, &impl_->rast_cw);
    rdesc.FrontCounterClockwise = TRUE;
    impl_->dev->CreateRasterizerState(&rdesc, &impl_->rast_ccw);

    D3D11_BLEND_DESC uibd{};
    uibd.RenderTarget[0].BlendEnable = TRUE;
    uibd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    uibd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    uibd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    uibd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    uibd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    uibd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    uibd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    impl_->dev->CreateBlendState(&uibd, &impl_->blend_ui);

    // Build 128x64 8-bit alpha atlas (16 cols x 8 rows of 8x8 ASCII glyphs).
    std::array<std::uint8_t, 128 * 64> atlas{};
    for (int ch = 0; ch < 95; ++ch) {
        const int gx = (ch % 16) * 8;
        const int gy = (ch / 16) * 8;
        for (int row = 0; row < 8; ++row) {
            const std::uint8_t bits = kFont8x8[static_cast<std::size_t>(ch)][static_cast<std::size_t>(row)];
            for (int col = 0; col < 8; ++col) {
                atlas[static_cast<std::size_t>(gy + row) * 128u + static_cast<std::size_t>(gx + col)] =
                    ((bits >> (7 - col)) & 1u) ? 255u : 0u;
            }
        }
    }
    D3D11_TEXTURE2D_DESC fdesc{};
    fdesc.Width = 128;
    fdesc.Height = 64;
    fdesc.MipLevels = 1;
    fdesc.ArraySize = 1;
    fdesc.Format = DXGI_FORMAT_R8_UNORM;
    fdesc.SampleDesc.Count = 1;
    fdesc.Usage = D3D11_USAGE_IMMUTABLE;
    fdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA fsub{atlas.data(), 128, 0};
    if (SUCCEEDED(impl_->dev->CreateTexture2D(&fdesc, &fsub, &impl_->font_tex))) {
        impl_->dev->CreateShaderResourceView(impl_->font_tex, nullptr, &impl_->font_srv);
    }

    D3D11_TEXTURE2D_DESC edesc{};
    edesc.Width = kNativeW;
    edesc.Height = kNativeH;
    edesc.MipLevels = 1;
    edesc.ArraySize = 1;
    edesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    edesc.SampleDesc.Count = 1;
    edesc.Usage = D3D11_USAGE_DEFAULT;
    edesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(impl_->dev->CreateTexture2D(&edesc, nullptr, &impl_->edram_tex))) {
        impl_->dev->CreateShaderResourceView(impl_->edram_tex, nullptr, &impl_->edram_srv);
    }

    tex_pack_.initialize(game_title, settings.mods_dir);
    tex_pack_.set_enabled(settings_.hd_textures);
    return true;
#endif
}

void D3D11GpuBackend::shutdown() {
#if defined(_WIN32)
    if (impl_ == nullptr) return;
    tex_pack_.shutdown();
    if (impl_->swapchain != nullptr) {
        impl_->swapchain->SetFullscreenState(FALSE, nullptr);
    }
    if (impl_->ctx != nullptr) {
        impl_->ctx->ClearState();
        impl_->ctx->Flush();
    }
    impl_->destroy_targets();
    impl_->destroy_textures();
    for (auto &[k, s] : impl_->ds_cache) { (void)k; safe_release(s); }
    impl_->ds_cache.clear();
    for (auto &[k, s] : impl_->blend_cache) { (void)k; safe_release(s); }
    impl_->blend_cache.clear();
    safe_release(impl_->curr_scene_srv); impl_->curr_scene_srv = nullptr;
    safe_release(impl_->curr_scene_tex); impl_->curr_scene_tex = nullptr;
    safe_release(impl_->prev_scene_srv); impl_->prev_scene_srv = nullptr;
    safe_release(impl_->prev_scene_tex); impl_->prev_scene_tex = nullptr;
    impl_->curr_scene_w = 0;
    impl_->curr_scene_h = 0;
    impl_->prev_scene_w = 0;
    impl_->prev_scene_h = 0;
    impl_->active_scene_srv = nullptr;
    impl_->active_scene_w = static_cast<int>(kNativeW);
    impl_->active_scene_h = static_cast<int>(kNativeH);
    impl_->have_prev_scene = false;
    impl_->draw_serial = 0u;
    impl_->ge_verts.clear();
    impl_->ui_verts.clear();
    safe_release(impl_->edram_srv); impl_->edram_srv = nullptr;
    safe_release(impl_->edram_tex); impl_->edram_tex = nullptr;
    safe_release(impl_->font_srv); impl_->font_srv = nullptr;
    safe_release(impl_->font_tex); impl_->font_tex = nullptr;
    safe_release(impl_->blend_ui); impl_->blend_ui = nullptr;
    safe_release(impl_->rast_none); impl_->rast_none = nullptr;
    safe_release(impl_->rast_cw); impl_->rast_cw = nullptr;
    safe_release(impl_->rast_ccw); impl_->rast_ccw = nullptr;
    safe_release(impl_->samp_nearest_wrap); impl_->samp_nearest_wrap = nullptr;
    safe_release(impl_->samp_nearest_clamp); impl_->samp_nearest_clamp = nullptr;
    safe_release(impl_->samp_linear_wrap); impl_->samp_linear_wrap = nullptr;
    safe_release(impl_->samp_linear_clamp); impl_->samp_linear_clamp = nullptr;
    safe_release(impl_->ge_vb); impl_->ge_vb = nullptr;
    safe_release(impl_->ge_cb); impl_->ge_cb = nullptr;
    safe_release(impl_->ge_il); impl_->ge_il = nullptr;
    safe_release(impl_->ge_vs); impl_->ge_vs = nullptr;
    safe_release(impl_->ge_ps); impl_->ge_ps = nullptr;
    safe_release(impl_->post_vb); impl_->post_vb = nullptr;
    safe_release(impl_->post_cb); impl_->post_cb = nullptr;
    safe_release(impl_->post_il); impl_->post_il = nullptr;
    safe_release(impl_->post_vs); impl_->post_vs = nullptr;
    safe_release(impl_->post_ps); impl_->post_ps = nullptr;
    safe_release(impl_->ui_vb); impl_->ui_vb = nullptr;
    safe_release(impl_->ui_il); impl_->ui_il = nullptr;
    safe_release(impl_->ui_vs); impl_->ui_vs = nullptr;
    safe_release(impl_->ui_ps); impl_->ui_ps = nullptr;
    safe_release(impl_->backbuffer_rtv); impl_->backbuffer_rtv = nullptr;
    safe_release(impl_->swapchain); impl_->swapchain = nullptr;
    safe_release(impl_->ctx); impl_->ctx = nullptr;
    safe_release(impl_->dev); impl_->dev = nullptr;
    impl_->window = nullptr;
    impl_->hwnd = nullptr;
#endif
}

void D3D11GpuBackend::update_settings(const HwGpuSettings &settings) {
#if defined(_WIN32)
    const bool tex_dirty = (settings_.xbrz_scale != settings.xbrz_scale) ||
                           (settings_.hd_textures != settings.hd_textures) ||
                           (settings_.prompt_style != settings.prompt_style);
    settings_ = settings;
    settings_.internal_scale = std::clamp(settings_.internal_scale, 1, 4);
    tex_pack_.set_enabled(settings_.hd_textures);
    if (tex_dirty && impl_ != nullptr && impl_->dev != nullptr) {
        impl_->destroy_textures();
    }
#else
    settings_ = settings;
#endif
}

void D3D11GpuBackend::on_window_resized() {
#if defined(_WIN32) && defined(P2_HAS_SDL3)
    if (!active() || impl_->window == nullptr) return;
    int win_w = 1, win_h = 1;
    SDL_GetWindowSizeInPixels(impl_->window, &win_w, &win_h);
    if (win_w > 0 && win_h > 0 && (win_w != out_w_ || win_h != out_h_)) {
        out_w_ = win_w;
        out_h_ = win_h;
        impl_->init_swapchain_rtv(out_w_, out_h_);
    }
#endif
}

void D3D11GpuBackend::apply_transfer(const psprecomp::GuestMemory &memory, const BlockTransfer &transfer) {
    (void)memory;
    (void)transfer;
    // Future optimization: direct GPU-to-GPU RT blit for VRAM copies if needed.
}

void D3D11GpuBackend::apply_draw(const psprecomp::GuestMemory &memory, const DrawCall &call) {
#if !defined(_WIN32)
    (void)memory; (void)call;
#else
    if (!active() || call.vertices.empty() || call.target.color_address == 0u) return;

    const int scale = settings_.internal_scale;
    GpuRenderTarget *rt = impl_->get_or_create_target(call.target.color_address, scale);
    if (rt == nullptr) return;
    rt->drawn_this_frame = true;

    const CachedGpuTexture *tex = (!call.clear_mode && call.texture.enabled)
        ? impl_->fetch_texture(memory, call.texture, tex_pack_, settings_)
        : nullptr;
    const bool has_tex = (tex != nullptr && tex->srv != nullptr);

    const std::array<float, 16> mvp = call.through
        ? std::array<float, 16>{}
        : mul_mat4(call.projection, mul_mat4(call.view, call.world));

    const auto xform_vert = [&](const Vertex &src) -> GeVertex {
        GeVertex v{};
        if (call.through) {
            v.x = (src.position[0] / 480.0f) * 2.0f - 1.0f;
            v.y = 1.0f - (src.position[1] / 272.0f) * 2.0f;
            v.z = std::clamp(src.position[2] / 65535.0f, 0.0f, 1.0f);
            v.w = 1.0f;
        } else {
            const auto clip = mul_mat4_vec4(mvp, {src.position[0], src.position[1], src.position[2], 1.0f});
            const float cw = clip[3];
            const float x_off = call.viewport.x_offset - call.viewport.offset_x;
            const float y_off = call.viewport.y_offset - call.viewport.offset_y;
            v.x = ((clip[0] * call.viewport.x_scale + cw * x_off) * (2.0f / 480.0f)) - cw;
            v.y = cw - ((clip[1] * call.viewport.y_scale + cw * y_off) * (2.0f / 272.0f));
            v.z = (clip[2] * call.viewport.z_scale + cw * call.viewport.z_offset) / 65535.0f;
            v.w = cw;
        }
        v.u = src.texcoord[0];
        v.v = src.texcoord[1];
        v.col = src.color;
        return v;
    };

    impl_->ge_verts.clear();
    const std::size_t count = call.indices.empty() ? call.vertices.size() : call.indices.size();
    const auto get_src_vtx = [&](std::size_t idx) -> const Vertex & {
        const std::size_t vi = call.indices.empty() ? idx : call.indices[idx];
        return call.vertices[std::min(vi, call.vertices.size() - 1u)];
    };

    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    switch (call.primitive) {
    case PrimitiveType::Triangles:
        for (std::size_t i = 0; i + 2u < count; i += 3u) {
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i)));
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i + 1u)));
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i + 2u)));
        }
        break;
    case PrimitiveType::TriangleStrip:
        for (std::size_t i = 0; i + 2u < count; ++i) {
            const GeVertex v0 = xform_vert(get_src_vtx((i & 1u) ? (i + 1u) : i));
            const GeVertex v1 = xform_vert(get_src_vtx((i & 1u) ? i : (i + 1u)));
            const GeVertex v2 = xform_vert(get_src_vtx(i + 2u));
            impl_->ge_verts.push_back(v0);
            impl_->ge_verts.push_back(v1);
            impl_->ge_verts.push_back(v2);
        }
        break;
    case PrimitiveType::TriangleFan: {
        if (count >= 3u) {
            const GeVertex v0 = xform_vert(get_src_vtx(0u));
            for (std::size_t i = 1u; i + 1u < count; ++i) {
                impl_->ge_verts.push_back(v0);
                impl_->ge_verts.push_back(xform_vert(get_src_vtx(i)));
                impl_->ge_verts.push_back(xform_vert(get_src_vtx(i + 1u)));
            }
        }
        break;
    }
    case PrimitiveType::Sprites:
        for (std::size_t i = 0; i + 1u < count; i += 2u) {
            const GeVertex a = xform_vert(get_src_vtx(i));
            const GeVertex b = xform_vert(get_src_vtx(i + 1u));
            GeVertex tl{a.x, a.y, b.z, b.w, a.u, a.v, b.col};
            GeVertex tr{b.x, a.y, b.z, b.w, b.u, a.v, b.col};
            GeVertex bl{a.x, b.y, b.z, b.w, a.u, b.v, b.col};
            GeVertex br{b.x, b.y, b.z, b.w, b.u, b.v, b.col};
            impl_->ge_verts.push_back(tl);
            impl_->ge_verts.push_back(tr);
            impl_->ge_verts.push_back(bl);
            impl_->ge_verts.push_back(tr);
            impl_->ge_verts.push_back(br);
            impl_->ge_verts.push_back(bl);
        }
        break;
    case PrimitiveType::Lines:
        topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
        for (std::size_t i = 0; i + 1u < count; i += 2u) {
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i)));
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i + 1u)));
        }
        break;
    case PrimitiveType::LineStrip:
        topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
        for (std::size_t i = 0; i < count; ++i) {
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i)));
        }
        break;
    case PrimitiveType::Points:
        topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
        for (std::size_t i = 0; i < count; ++i) {
            impl_->ge_verts.push_back(xform_vert(get_src_vtx(i)));
        }
        break;
    }

    if (impl_->ge_verts.empty()) return;
    const std::size_t upload_count = std::min<std::size_t>(impl_->ge_verts.size(), kDynamicVbCapacity);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(impl_->ctx->Map(impl_->ge_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    std::memcpy(mapped.pData, impl_->ge_verts.data(), upload_count * sizeof(GeVertex));
    impl_->ctx->Unmap(impl_->ge_vb, 0);

    GeConstants cb{};
    cb.flags0[0] = has_tex ? 1u : 0u;
    cb.flags0[1] = call.texture.function;
    cb.flags0[2] = call.texture.alpha_from_texture ? 1u : 0u;
    cb.flags0[3] = call.clear_mode ? 1u : 0u;
    cb.flags1[0] = call.alpha_test.enabled ? 1u : 0u;
    cb.flags1[1] = call.alpha_test.function;
    cb.flags1[2] = call.alpha_test.reference;
    cb.flags1[3] = call.alpha_test.mask;
    if (has_tex) {
        if (call.through) {
            cb.tex_xform[0] = 1.0f / static_cast<float>(std::max(1, tex->orig_w));
            cb.tex_xform[1] = 1.0f / static_cast<float>(std::max(1, tex->orig_h));
            cb.tex_xform[2] = 0.0f;
            cb.tex_xform[3] = 0.0f;
        } else {
            cb.tex_xform[0] = call.texture.scale_u;
            cb.tex_xform[1] = call.texture.scale_v;
            cb.tex_xform[2] = call.texture.offset_u;
            cb.tex_xform[3] = call.texture.offset_v;
        }
    }
    if (SUCCEEDED(impl_->ctx->Map(impl_->ge_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        impl_->ctx->Unmap(impl_->ge_cb, 0);
    }

    ID3D11RenderTargetView *rtv = rt->rtv;
    impl_->ctx->OMSetRenderTargets(1, &rtv, rt->dsv);

    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(rt->w), static_cast<float>(rt->h), 0.0f, 1.0f};
    impl_->ctx->RSSetViewports(1, &vp);

    D3D11_RECT scissor{};
    scissor.left = static_cast<LONG>(std::clamp<std::uint32_t>(call.viewport.scissor_x1, 0u, kNativeW - 1u)) * scale;
    scissor.top = static_cast<LONG>(std::clamp<std::uint32_t>(call.viewport.scissor_y1, 0u, kNativeH - 1u)) * scale;
    scissor.right = static_cast<LONG>(std::clamp<std::uint32_t>(call.viewport.scissor_x2 + 1u, 1u, kNativeW)) * scale;
    scissor.bottom = static_cast<LONG>(std::clamp<std::uint32_t>(call.viewport.scissor_y2 + 1u, 1u, kNativeH)) * scale;
    impl_->ctx->RSSetScissorRects(1, &scissor);

    const bool can_cull = !call.clear_mode && !call.through && call.culling_enabled &&
                          call.primitive != PrimitiveType::Sprites;
    impl_->ctx->RSSetState(can_cull ? (call.cull_clockwise ? impl_->rast_cw : impl_->rast_ccw) : impl_->rast_none);

    impl_->ctx->OMSetDepthStencilState(impl_->get_depth_state(call.depth, call.clear_mode, call.clear_flags), 0);

    float bf[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (!call.clear_mode && call.blend.enabled) {
        const std::uint32_t fx = (call.blend.source_factor == 10u) ? call.blend.fixed_source : call.blend.fixed_destination;
        bf[0] = static_cast<float>(fx & 0xFFu) / 255.0f;
        bf[1] = static_cast<float>((fx >> 8u) & 0xFFu) / 255.0f;
        bf[2] = static_cast<float>((fx >> 16u) & 0xFFu) / 255.0f;
        bf[3] = 1.0f;
    }
    impl_->ctx->OMSetBlendState(impl_->get_blend_state(call.blend, call.clear_mode), bf, 0xFFFFFFFFu);

    UINT stride = sizeof(GeVertex), offset = 0;
    impl_->ctx->IASetInputLayout(impl_->ge_il);
    impl_->ctx->IASetVertexBuffers(0, 1, &impl_->ge_vb, &stride, &offset);
    impl_->ctx->IASetPrimitiveTopology(topo);
    impl_->ctx->VSSetShader(impl_->ge_vs, nullptr, 0);
    impl_->ctx->PSSetShader(impl_->ge_ps, nullptr, 0);
    impl_->ctx->VSSetConstantBuffers(0, 1, &impl_->ge_cb);
    impl_->ctx->PSSetConstantBuffers(0, 1, &impl_->ge_cb);

    if (has_tex) {
        const bool use_linear = (settings_.texture_filter != 0) &&
            (call.texture.mag_filter != 0u || call.texture.min_filter != 0u || tex->gpu_w != tex->orig_w);
        const bool clamp_uv = (call.texture.wrap_s != 0u && call.texture.wrap_t != 0u);
        ID3D11SamplerState *samp = use_linear
            ? (clamp_uv ? impl_->samp_linear_clamp : impl_->samp_linear_wrap)
            : (clamp_uv ? impl_->samp_nearest_clamp : impl_->samp_nearest_wrap);
        impl_->ctx->PSSetShaderResources(0, 1, &tex->srv);
        impl_->ctx->PSSetSamplers(0, 1, &samp);
    }

    impl_->ctx->Draw(static_cast<UINT>(upload_count), 0);
#endif
}

void D3D11GpuBackend::begin_display_frame(std::uint32_t fb_addr,
    const std::function<const std::uint32_t*()> &fallback) {
#if !defined(_WIN32)
    (void)fb_addr; (void)fallback;
#else
    if (!active()) return;
    // Rotate previous immutable curr_scene into prev_scene cleanly (pointer + size swap when matching).
    if (impl_->curr_scene_tex != nullptr && impl_->curr_scene_w > 0 && impl_->curr_scene_h > 0) {
        if (impl_->prev_scene_tex == nullptr || impl_->prev_scene_w != impl_->curr_scene_w || impl_->prev_scene_h != impl_->curr_scene_h) {
            safe_release(impl_->prev_scene_tex);
            safe_release(impl_->prev_scene_srv);
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = static_cast<UINT>(impl_->curr_scene_w);
            desc.Height = static_cast<UINT>(impl_->curr_scene_h);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (SUCCEEDED(impl_->dev->CreateTexture2D(&desc, nullptr, &impl_->prev_scene_tex))) {
                impl_->dev->CreateShaderResourceView(impl_->prev_scene_tex, nullptr, &impl_->prev_scene_srv);
                impl_->prev_scene_w = impl_->curr_scene_w;
                impl_->prev_scene_h = impl_->curr_scene_h;
            }
        }
        if (impl_->prev_scene_tex != nullptr) {
            std::swap(impl_->curr_scene_tex, impl_->prev_scene_tex);
            std::swap(impl_->curr_scene_srv, impl_->prev_scene_srv);
            std::swap(impl_->curr_scene_w, impl_->prev_scene_w);
            std::swap(impl_->curr_scene_h, impl_->prev_scene_h);
            impl_->have_prev_scene = true;
        }
    }

    const std::uint32_t norm = fb_addr & 0x1FFFFFFFu;
    auto it = impl_->targets.find(norm);
    if (it != impl_->targets.end() && it->second.drawn_this_frame && it->second.srv != nullptr) {
        impl_->latch_scene_snapshot(it->second.srv, it->second.w, it->second.h);
    } else if (impl_->edram_tex != nullptr) {
        impl_->ctx->UpdateSubresource(impl_->edram_tex, 0, nullptr, fallback(), kNativeW * 4u, 0);
        impl_->latch_scene_snapshot(impl_->edram_srv, static_cast<int>(kNativeW), static_cast<int>(kNativeH));
    }

    for (auto &[addr, rt] : impl_->targets) {
        (void)addr;
        rt.drawn_this_frame = false;
    }
#endif
}

void D3D11GpuBackend::render_scene_pass(float interp_t, int frame_gen_mode) {
#if !defined(_WIN32)
    (void)interp_t; (void)frame_gen_mode;
#else
    if (!active() || impl_->backbuffer_rtv == nullptr) return;
    on_window_resized();

    const float clear_col[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    impl_->ctx->OMSetRenderTargets(1, &impl_->backbuffer_rtv, nullptr);
    impl_->ctx->ClearRenderTargetView(impl_->backbuffer_rtv, clear_col);

    D3D11_VIEWPORT full_vp{0.0f, 0.0f, static_cast<float>(out_w_), static_cast<float>(out_h_), 0.0f, 1.0f};
    D3D11_RECT full_sc{0, 0, out_w_, out_h_};
    impl_->ctx->RSSetViewports(1, &full_vp);
    impl_->ctx->RSSetScissorRects(1, &full_sc);
    impl_->ctx->RSSetState(impl_->rast_none);
    impl_->ctx->OMSetDepthStencilState(nullptr, 0);
    impl_->ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);

    if (impl_->active_scene_srv == nullptr) return;

    float dst_x = 0.0f, dst_y = 0.0f, dst_w = static_cast<float>(out_w_), dst_h = static_cast<float>(out_h_);
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    if (settings_.scaling_mode == 1 && out_w_ >= static_cast<int>(kNativeW) && out_h_ >= static_cast<int>(kNativeH)) {
        const int s = std::max(1, std::min(out_w_ / static_cast<int>(kNativeW), out_h_ / static_cast<int>(kNativeH)));
        dst_w = static_cast<float>(static_cast<int>(kNativeW) * s);
        dst_h = static_cast<float>(static_cast<int>(kNativeH) * s);
        dst_x = (static_cast<float>(out_w_) - dst_w) * 0.5f;
        dst_y = (static_cast<float>(out_h_) - dst_h) * 0.5f;
    } else if (settings_.scaling_mode == 3) {
        const float target_aspect = static_cast<float>(kNativeW) / static_cast<float>(kNativeH);
        const float win_aspect = out_h_ > 0 ? static_cast<float>(out_w_) / static_cast<float>(out_h_) : target_aspect;
        if (win_aspect > target_aspect) {
            const float keep_v = target_aspect / win_aspect;
            v0 = (1.0f - keep_v) * 0.5f;
            v1 = 1.0f - v0;
        } else {
            const float keep_u = win_aspect / target_aspect;
            u0 = (1.0f - keep_u) * 0.5f;
            u1 = 1.0f - u0;
        }
    } else if (settings_.scaling_mode == 0) {
        const float target_aspect = static_cast<float>(kNativeW) / static_cast<float>(kNativeH);
        const float win_aspect = out_h_ > 0 ? static_cast<float>(out_w_) / static_cast<float>(out_h_) : target_aspect;
        if (win_aspect > target_aspect) {
            dst_h = static_cast<float>(out_h_);
            dst_w = dst_h * target_aspect;
            dst_x = (static_cast<float>(out_w_) - dst_w) * 0.5f;
        } else {
            dst_w = static_cast<float>(out_w_);
            dst_h = dst_w / target_aspect;
            dst_y = (static_cast<float>(out_h_) - dst_h) * 0.5f;
        }
    }

    const float x0 = (dst_x / static_cast<float>(out_w_)) * 2.0f - 1.0f;
    const float x1 = ((dst_x + dst_w) / static_cast<float>(out_w_)) * 2.0f - 1.0f;
    const float y0 = 1.0f - (dst_y / static_cast<float>(out_h_)) * 2.0f;
    const float y1 = 1.0f - ((dst_y + dst_h) / static_cast<float>(out_h_)) * 2.0f;

    const PostVertex quad[6] = {
        {x0, y0, u0, v0}, {x1, y0, u1, v0}, {x0, y1, u0, v1},
        {x1, y0, u1, v0}, {x1, y1, u1, v1}, {x0, y1, u0, v1},
    };
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(impl_->ctx->Map(impl_->post_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, quad, sizeof(quad));
        impl_->ctx->Unmap(impl_->post_vb, 0);
    }

    PostConstants pc{};
    pc.src_info[0] = 1.0f / static_cast<float>(std::max(1, impl_->active_scene_w));
    pc.src_info[1] = 1.0f / static_cast<float>(std::max(1, impl_->active_scene_h));
    pc.src_info[2] = static_cast<float>(impl_->active_scene_w);
    pc.src_info[3] = static_cast<float>(impl_->active_scene_h);
    pc.out_info[0] = dst_w;
    pc.out_info[1] = dst_h;
    pc.out_info[2] = static_cast<float>(settings_.shader_preset);
    pc.out_info[3] = (frame_gen_mode != 0 && impl_->have_prev_scene && impl_->prev_scene_w == impl_->active_scene_w &&
                      impl_->prev_scene_h == impl_->active_scene_h)
        ? std::clamp(interp_t, 0.0f, 1.0f)
        : 1.0f;
    pc.fsr_info[0] = static_cast<float>(settings_.texture_filter);
    pc.fsr_info[1] = static_cast<float>(frame_gen_mode);
    pc.fsr_info[2] = static_cast<float>(settings_.scaling_mode);
    pc.fsr_info[3] = (settings_.texture_filter == 3) ? 0.85f : (settings_.texture_filter == 4 ? 0.65f : 0.35f);
    if (SUCCEEDED(impl_->ctx->Map(impl_->post_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &pc, sizeof(pc));
        impl_->ctx->Unmap(impl_->post_cb, 0);
    }

    UINT stride = sizeof(PostVertex), offset = 0;
    impl_->ctx->IASetInputLayout(impl_->post_il);
    impl_->ctx->IASetVertexBuffers(0, 1, &impl_->post_vb, &stride, &offset);
    impl_->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    impl_->ctx->VSSetShader(impl_->post_vs, nullptr, 0);
    impl_->ctx->PSSetShader(impl_->post_ps, nullptr, 0);
    impl_->ctx->PSSetConstantBuffers(0, 1, &impl_->post_cb);

    ID3D11ShaderResourceView *srvs[2] = {
        impl_->active_scene_srv,
        impl_->prev_scene_srv != nullptr ? impl_->prev_scene_srv : impl_->active_scene_srv};
    impl_->ctx->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState *samp = (settings_.texture_filter == 0)
        ? impl_->samp_nearest_clamp
        : impl_->samp_linear_clamp;
    impl_->ctx->PSSetSamplers(0, 1, &samp);
    impl_->ctx->Draw(6, 0);
#endif
}

void D3D11GpuBackend::begin_overlay(float ui_scale, float logical_w, float logical_h) {
#if !defined(_WIN32)
    (void)ui_scale; (void)logical_w; (void)logical_h;
#else
    (void)ui_scale;
    if (!active()) return;
    impl_->ui_verts.clear();
    impl_->ui_logical_w = std::max(logical_w, 1.0f);
    impl_->ui_logical_h = std::max(logical_h, 1.0f);
#endif
}

void D3D11GpuBackend::fill_rect(float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
#if !defined(_WIN32)
    (void)x; (void)y; (void)w; (void)h; (void)r; (void)g; (void)b; (void)a;
#else
    if (!active() || a == 0u || w <= 0.0f || h <= 0.0f) return;
    const float x0 = (x / impl_->ui_logical_w) * 2.0f - 1.0f;
    const float x1 = ((x + w) / impl_->ui_logical_w) * 2.0f - 1.0f;
    const float y0 = 1.0f - (y / impl_->ui_logical_h) * 2.0f;
    const float y1 = 1.0f - ((y + h) / impl_->ui_logical_h) * 2.0f;
    const std::uint32_t col = static_cast<std::uint32_t>(r) | (static_cast<std::uint32_t>(g) << 8u) |
                              (static_cast<std::uint32_t>(b) << 16u) | (static_cast<std::uint32_t>(a) << 24u);
    impl_->ui_verts.push_back({x0, y0, -1.0f, -1.0f, col});
    impl_->ui_verts.push_back({x1, y0, -1.0f, -1.0f, col});
    impl_->ui_verts.push_back({x0, y1, -1.0f, -1.0f, col});
    impl_->ui_verts.push_back({x1, y0, -1.0f, -1.0f, col});
    impl_->ui_verts.push_back({x1, y1, -1.0f, -1.0f, col});
    impl_->ui_verts.push_back({x0, y1, -1.0f, -1.0f, col});
#endif
}

void D3D11GpuBackend::stroke_rect(float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    constexpr float t = 1.0f;
    fill_rect(x, y, w, t, r, g, b, a);
    fill_rect(x, y + h - t, w, t, r, g, b, a);
    fill_rect(x, y, t, h, r, g, b, a);
    fill_rect(x + w - t, y, t, h, r, g, b, a);
}

void D3D11GpuBackend::draw_text(float x, float y, const char *text, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
#if !defined(_WIN32)
    (void)x; (void)y; (void)text; (void)r; (void)g; (void)b; (void)a;
#else
    if (!active() || text == nullptr || a == 0u) return;
    const std::uint32_t col = static_cast<std::uint32_t>(r) | (static_cast<std::uint32_t>(g) << 8u) |
                              (static_cast<std::uint32_t>(b) << 16u) | (static_cast<std::uint32_t>(a) << 24u);
    float cx = x;
    for (const char *p = text; *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c >= 0x20u && c <= 0x7Eu) {
            const int idx = static_cast<int>(c - 0x20u);
            const float u0 = static_cast<float>((idx % 16) * 8) / 128.0f;
            const float v0 = static_cast<float>((idx / 16) * 8) / 64.0f;
            const float u1 = u0 + 8.0f / 128.0f;
            const float v1 = v0 + 8.0f / 64.0f;

            const float x0 = (cx / impl_->ui_logical_w) * 2.0f - 1.0f;
            const float x1 = ((cx + 8.0f) / impl_->ui_logical_w) * 2.0f - 1.0f;
            const float y0 = 1.0f - (y / impl_->ui_logical_h) * 2.0f;
            const float y1 = 1.0f - ((y + 8.0f) / impl_->ui_logical_h) * 2.0f;

            impl_->ui_verts.push_back({x0, y0, u0, v0, col});
            impl_->ui_verts.push_back({x1, y0, u1, v0, col});
            impl_->ui_verts.push_back({x0, y1, u0, v1, col});
            impl_->ui_verts.push_back({x1, y0, u1, v0, col});
            impl_->ui_verts.push_back({x1, y1, u1, v1, col});
            impl_->ui_verts.push_back({x0, y1, u0, v1, col});
        }
        cx += 8.0f;
    }
#endif
}

void D3D11GpuBackend::flush_overlay() {
#if defined(_WIN32)
    if (!active()) return;
    if (!impl_->ui_verts.empty() && impl_->backbuffer_rtv != nullptr) {
        const std::size_t count = std::min<std::size_t>(impl_->ui_verts.size(), 16384u);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(impl_->ctx->Map(impl_->ui_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, impl_->ui_verts.data(), count * sizeof(UiVertex));
            impl_->ctx->Unmap(impl_->ui_vb, 0);

            impl_->ctx->OMSetRenderTargets(1, &impl_->backbuffer_rtv, nullptr);
            impl_->ctx->OMSetBlendState(impl_->blend_ui, nullptr, 0xFFFFFFFFu);
            UINT stride = sizeof(UiVertex), offset = 0;
            impl_->ctx->IASetInputLayout(impl_->ui_il);
            impl_->ctx->IASetVertexBuffers(0, 1, &impl_->ui_vb, &stride, &offset);
            impl_->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            impl_->ctx->VSSetShader(impl_->ui_vs, nullptr, 0);
            impl_->ctx->PSSetShader(impl_->ui_ps, nullptr, 0);
            impl_->ctx->PSSetShaderResources(0, 1, &impl_->font_srv);
            impl_->ctx->PSSetSamplers(0, 1, &impl_->samp_nearest_clamp);
            impl_->ctx->Draw(static_cast<UINT>(count), 0);
        }
    }
    impl_->ui_verts.clear();
#endif
}

bool D3D11GpuBackend::present(bool allow_vsync, bool nonblocking) {
#if defined(_WIN32)
    if (!active()) return false;
    return impl_->swapchain->Present((allow_vsync && settings_.vsync) ? 1u : 0u,
        nonblocking ? DXGI_PRESENT_DO_NOT_WAIT : 0u) == S_OK;
#else
    (void)allow_vsync; (void)nonblocking;
    return false;
#endif
}

void D3D11GpuBackend::end_overlay_and_present() {
    flush_overlay();
    present();
}

bool D3D11GpuBackend::capture_backbuffer_rgba(std::vector<std::uint32_t> &out_rgba, int &out_w, int &out_h) {
#if !defined(_WIN32)
    (void)out_rgba; (void)out_w; (void)out_h;
    return false;
#else
    if (!active()) return false;
    ID3D11Texture2D *bb = nullptr;
    if (FAILED(impl_->swapchain->GetBuffer(0, IID_ID3D11Texture2D, reinterpret_cast<void **>(&bb))) || bb == nullptr) {
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    bb->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    if (FAILED(impl_->dev->CreateTexture2D(&desc, nullptr, &staging)) || staging == nullptr) {
        bb->Release();
        return false;
    }
    impl_->ctx->CopyResource(staging, bb);
    bb->Release();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    bool ok = false;
    if (SUCCEEDED(impl_->ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
        out_w = static_cast<int>(desc.Width);
        out_h = static_cast<int>(desc.Height);
        out_rgba.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h));
        const auto *src_bytes = static_cast<const std::uint8_t *>(mapped.pData);
        for (int y = 0; y < out_h; ++y) {
            std::memcpy(out_rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out_w),
                src_bytes + static_cast<std::size_t>(y) * mapped.RowPitch,
                static_cast<std::size_t>(out_w) * 4u);
        }
        impl_->ctx->Unmap(staging, 0);
        ok = true;
    }
    staging->Release();
    return ok;
#endif
}

} // namespace p2_psp::gpu
