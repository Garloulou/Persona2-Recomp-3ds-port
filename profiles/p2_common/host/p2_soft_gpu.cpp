#include "p2_soft_gpu.hpp"
#include "p2_texture_decode.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace p2_psp {
namespace {

constexpr std::size_t kDepthStride = 512u;
constexpr std::size_t kDepthHeight = 272u;
#if defined(__3DS__)
constexpr std::size_t kMaxCachedTextures = 32u;
constexpr std::size_t kMaxCachedTextureBytes = 4u * 1024u * 1024u;
#else
constexpr std::size_t kMaxCachedTextures = 512u;
#endif

// BlendMode template specialization:
// 0 = blending disabled
// 1 = standard SRC_ALPHA / INV_SRC_ALPHA
// 2 = general blend equation
constexpr int kBlendNone = 0;
constexpr int kBlendStdAlpha = 1;
constexpr int kBlendGeneral = 2;

[[nodiscard]] inline std::uint32_t bytes_per_pixel(std::uint32_t format) noexcept {
    return format == 3u ? 4u : 2u;
}

[[nodiscard]] inline std::uint32_t div255(std::uint32_t v) noexcept {
    const std::uint32_t t = v + 128u;
    return (t + (t >> 8u)) >> 8u;
}

[[nodiscard]] inline std::uint8_t clamp_u8_f(float v) noexcept {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return static_cast<std::uint8_t>(v + 0.5f);
}

[[nodiscard]] inline std::uint32_t unpack_color_abgr(std::uint32_t format, std::uint32_t raw) noexcept {
    switch (format) {
    case 0u: { // 5650
        const std::uint32_t r = ((raw & 0x1Fu) * 255u) / 31u;
        const std::uint32_t g = (((raw >> 5u) & 0x3Fu) * 255u) / 63u;
        const std::uint32_t b = (((raw >> 11u) & 0x1Fu) * 255u) / 31u;
        return r | (g << 8u) | (b << 16u) | 0xFF000000u;
    }
    case 1u: { // 5551
        const std::uint32_t r = ((raw & 0x1Fu) * 255u) / 31u;
        const std::uint32_t g = (((raw >> 5u) & 0x1Fu) * 255u) / 31u;
        const std::uint32_t b = (((raw >> 10u) & 0x1Fu) * 255u) / 31u;
        const std::uint32_t a = (raw & 0x8000u) != 0u ? 255u : 0u;
        return r | (g << 8u) | (b << 16u) | (a << 24u);
    }
    case 2u: { // 4444
        const std::uint32_t r = (raw & 0x0Fu) * 17u;
        const std::uint32_t g = ((raw >> 4u) & 0x0Fu) * 17u;
        const std::uint32_t b = ((raw >> 8u) & 0x0Fu) * 17u;
        const std::uint32_t a = ((raw >> 12u) & 0x0Fu) * 17u;
        return r | (g << 8u) | (b << 16u) | (a << 24u);
    }
    case 3u: // 8888
    default:
        return raw;
    }
}

[[nodiscard]] inline std::uint32_t pack_color_abgr(std::uint32_t format, std::uint8_t r, std::uint8_t g, std::uint8_t b,
    std::uint8_t a) noexcept {
    switch (format) {
    case 0u:
        return static_cast<std::uint32_t>((r >> 3u) | ((g >> 2u) << 5u) | ((b >> 3u) << 11u));
    case 1u:
        return static_cast<std::uint32_t>((r >> 3u) | ((g >> 3u) << 5u) | ((b >> 3u) << 10u) | ((a >= 128u ? 1u : 0u) << 15u));
    case 2u:
        return static_cast<std::uint32_t>((r >> 4u) | ((g >> 4u) << 4u) | ((b >> 4u) << 8u) | ((a >> 4u) << 12u));
    case 3u:
    default:
        return static_cast<std::uint32_t>(r) | (static_cast<std::uint32_t>(g) << 8u) |
            (static_cast<std::uint32_t>(b) << 16u) | (static_cast<std::uint32_t>(a) << 24u);
    }
}

template <typename TargetSurfaceT>
[[nodiscard]] inline std::uint32_t read_target_pixel(const TargetSurfaceT &surf, int px, int py) noexcept {
    if (surf.fb_base != nullptr) {
        const std::size_t off = static_cast<std::size_t>(py) * surf.stride + static_cast<std::size_t>(px);
        if (surf.format == 3u) {
            std::uint32_t raw{};
            std::memcpy(&raw, surf.fb_base + off * 4u, 4u);
            return raw;
        }
        std::uint16_t raw16{};
        std::memcpy(&raw16, surf.fb_base + off * 2u, 2u);
        return unpack_color_abgr(surf.format, raw16);
    }
    const std::uint32_t addr = surf.target->color_address +
        (static_cast<std::uint32_t>(py) * surf.stride + static_cast<std::uint32_t>(px)) * surf.bpp;
    if (!surf.memory->contains(addr, surf.bpp)) return 0xFF000000u;
    const std::uint32_t raw = surf.bpp == 4u ? surf.memory->load32(addr) : surf.memory->load16(addr);
    return unpack_color_abgr(surf.format, raw);
}

template <typename TargetSurfaceT>
inline void write_target_packed(const TargetSurfaceT &surf, int px, int py, std::uint32_t packed) noexcept {
    if (surf.fb_base != nullptr) {
        const std::size_t off = static_cast<std::size_t>(py) * surf.stride + static_cast<std::size_t>(px);
        if (surf.bpp == 4u) {
            std::memcpy(surf.fb_base + off * 4u, &packed, 4u);
        } else {
            const auto p16 = static_cast<std::uint16_t>(packed);
            std::memcpy(surf.fb_base + off * 2u, &p16, 2u);
        }
        return;
    }
    const std::uint32_t addr = surf.target->color_address +
        (static_cast<std::uint32_t>(py) * surf.stride + static_cast<std::uint32_t>(px)) * surf.bpp;
    if (!surf.memory->contains(addr, surf.bpp)) return;
    if (surf.bpp == 4u)
        surf.memory->store32(addr, packed);
    else
        surf.memory->store16(addr, static_cast<std::uint16_t>(packed));
}

template <typename TargetSurfaceT>
inline void write_target_pixel(const TargetSurfaceT &surf, int px, int py,
    std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) noexcept {
    write_target_packed(surf, px, py, pack_color_abgr(surf.format, r, g, b, a));
}

[[nodiscard]] std::array<float, 4> mul_mat4_vec4(const std::array<float, 16> &m, const std::array<float, 4> &v) noexcept {
    return {
        m[0] * v[0] + m[4] * v[1] + m[8] * v[2] + m[12] * v[3],
        m[1] * v[0] + m[5] * v[1] + m[9] * v[2] + m[13] * v[3],
        m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14] * v[3],
        m[3] * v[0] + m[7] * v[1] + m[11] * v[2] + m[15] * v[3],
    };
}

[[nodiscard]] std::array<float, 16> mul_mat4(const std::array<float, 16> &a, const std::array<float, 16> &b) noexcept {
    std::array<float, 16> out{};
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            out[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1] +
                a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
        }
    }
    return out;
}

[[nodiscard]] inline bool depth_passes(std::uint32_t func, std::uint16_t z, std::uint16_t buf) noexcept {
    switch (func) {
    case 0u: return false;
    case 1u: return true;
    case 2u: return z == buf;
    case 3u: return z != buf;
    case 4u: return z < buf;
    case 5u: return z <= buf;
    case 6u: return z > buf;
    case 7u: return z >= buf;
    default: return true;
    }
}

[[nodiscard]] inline bool alpha_passes(std::uint32_t func, std::uint32_t alpha, std::uint32_t ref, std::uint32_t mask) noexcept {
    const std::uint32_t a = alpha & mask;
    const std::uint32_t r = ref & mask;
    switch (func) {
    case 0u: return true;
    case 1u: return false;
    case 2u: return a == r;
    case 3u: return a != r;
    case 4u: return a < r;
    case 5u: return a <= r;
    case 6u: return a > r;
    case 7u: return a >= r;
    default: return true;
    }
}

[[nodiscard]] inline int tex_coord_int(float norm_coord, int size, bool is_pot, int mask, std::uint32_t wrap_mode) noexcept {
    const float scaled = norm_coord * static_cast<float>(size);
    if (wrap_mode == 1u) {
        if (scaled <= 0.0f) return 0;
        if (scaled >= static_cast<float>(size)) return size - 1;
        return std::min(static_cast<int>(scaled), size - 1);
    }
    int ix = static_cast<int>(scaled);
    if (static_cast<float>(ix) > scaled) --ix;
    if (is_pot) return ix & mask;
    ix %= size;
    if (ix < 0) ix += size;
    return ix;
}

inline void blend_abgr_general(const gpu::BlendState &blend, std::uint32_t sr, std::uint32_t sg, std::uint32_t sb,
    std::uint32_t sa, std::uint32_t dst_abgr, std::uint8_t &out_r, std::uint8_t &out_g, std::uint8_t &out_b,
    std::uint8_t &out_a) noexcept {
    const std::uint32_t dr = dst_abgr & 0xFFu;
    const std::uint32_t dg = (dst_abgr >> 8u) & 0xFFu;
    const std::uint32_t db = (dst_abgr >> 16u) & 0xFFu;
    const std::uint32_t da = (dst_abgr >> 24u) & 0xFFu;
    out_a = static_cast<std::uint8_t>(da);

    if (blend.equation == 0u && blend.source_factor == 2u && (blend.destination_factor == 6u || blend.destination_factor == 8u)) {
        out_r = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, dr + div255(sr * sa)));
        out_g = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, dg + div255(sg * sa)));
        out_b = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, db + div255(sb * sa)));
        return;
    }

    const auto factor = [&](std::uint32_t mode, bool is_src, std::uint32_t &fr, std::uint32_t &fg, std::uint32_t &fb) {
        switch (mode) {
        case 0u:
            if (is_src) { fr = dr; fg = dg; fb = db; }
            else { fr = sr; fg = sg; fb = sb; }
            break;
        case 1u:
            if (is_src) { fr = 255u - dr; fg = 255u - dg; fb = 255u - db; }
            else { fr = 255u - sr; fg = 255u - sg; fb = 255u - sb; }
            break;
        case 2u: fr = fg = fb = sa; break;
        case 3u: fr = fg = fb = 255u - sa; break;
        case 4u: fr = fg = fb = da; break;
        case 5u: fr = fg = fb = 255u - da; break;
        case 6u:
        case 7u:
        case 8u:
        case 9u:
            fr = fg = fb = (mode & 1u) ? 0u : 255u;
            break;
        case 10u: {
            const std::uint32_t fixed = is_src ? blend.fixed_source : blend.fixed_destination;
            fr = fixed & 0xFFu;
            fg = (fixed >> 8u) & 0xFFu;
            fb = (fixed >> 16u) & 0xFFu;
            break;
        }
        default:
            fr = fg = fb = is_src ? 255u : 0u;
            break;
        }
    };

    std::uint32_t sfr{}, sfg{}, sfb{}, dfr_o{}, dfg_o{}, dfb_o{};
    factor(blend.source_factor, true, sfr, sfg, sfb);
    factor(blend.destination_factor, false, dfr_o, dfg_o, dfb_o);

    switch (blend.equation) {
    case 1u:
        out_r = static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(div255(sr * sfr)) - static_cast<std::int32_t>(div255(dr * dfr_o)), 0, 255));
        out_g = static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(div255(sg * sfg)) - static_cast<std::int32_t>(div255(dg * dfg_o)), 0, 255));
        out_b = static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(div255(sb * sfb)) - static_cast<std::int32_t>(div255(db * dfb_o)), 0, 255));
        break;
    case 2u:
        out_r = static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(div255(dr * dfr_o)) - static_cast<std::int32_t>(div255(sr * sfr)), 0, 255));
        out_g = static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(div255(dg * dfg_o)) - static_cast<std::int32_t>(div255(sg * sfg)), 0, 255));
        out_b = static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(div255(db * dfb_o)) - static_cast<std::int32_t>(div255(sb * sfb)), 0, 255));
        break;
    case 3u:
        out_r = static_cast<std::uint8_t>(std::min(sr, dr));
        out_g = static_cast<std::uint8_t>(std::min(sg, dg));
        out_b = static_cast<std::uint8_t>(std::min(sb, db));
        break;
    case 4u:
        out_r = static_cast<std::uint8_t>(std::max(sr, dr));
        out_g = static_cast<std::uint8_t>(std::max(sg, dg));
        out_b = static_cast<std::uint8_t>(std::max(sb, db));
        break;
    case 0u:
    default:
        out_r = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, div255(sr * sfr + dr * dfr_o)));
        out_g = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, div255(sg * sfg + dg * dfg_o)));
        out_b = static_cast<std::uint8_t>(std::min<std::uint32_t>(255u, div255(sb * sfb + db * dfb_o)));
        break;
    }
}

template <bool HasTex, bool Through, bool DepthTest, int BlendMode, typename TargetSurfaceT>
inline void shade_pixel_t(const TargetSurfaceT &surf, const gpu::DrawCall &call, int px, int py, std::uint16_t z16,
    const std::uint32_t *tex_pixels, int tex_w, int tex_h, bool pot_w, bool pot_h, float tex_inv_w, float tex_inv_h,
    float u, float v, std::uint32_t sr, std::uint32_t sg, std::uint32_t sb, std::uint32_t sa) noexcept {
    const std::size_t z_idx = static_cast<std::size_t>(py) * kDepthStride + static_cast<std::size_t>(px);
    if constexpr (DepthTest) {
        if (!depth_passes(call.depth.function, z16, surf.depth[z_idx])) return;
    }

    std::uint32_t out_r = sr;
    std::uint32_t out_g = sg;
    std::uint32_t out_b = sb;
    std::uint32_t out_a = sa;

    if constexpr (HasTex) {
        const float nu = Through ? (u * tex_inv_w) : (u * call.texture.scale_u + call.texture.offset_u);
        const float nv = Through ? (v * tex_inv_h) : (v * call.texture.scale_v + call.texture.offset_v);
        const int tx = tex_coord_int(nu, tex_w, pot_w, tex_w - 1, call.texture.wrap_s);
        const int ty = tex_coord_int(nv, tex_h, pot_h, tex_h - 1, call.texture.wrap_t);
        const std::uint32_t texel = tex_pixels[static_cast<std::size_t>(ty) * static_cast<std::size_t>(tex_w) + static_cast<std::size_t>(tx)];
        const std::uint32_t ta = call.texture.alpha_from_texture ? ((texel >> 24u) & 0xFFu) : 255u;

        if (call.texture.alpha_from_texture) {
            if (call.texture.function == 0u || call.texture.function == 2u) {
                out_a = (out_a == 255u) ? ta : div255(out_a * ta);
            } else if (call.texture.function != 1u) {
                out_a = ta;
            }
        }

        if (call.alpha_test.enabled && !alpha_passes(call.alpha_test.function, out_a, call.alpha_test.reference, call.alpha_test.mask)) {
            return;
        }
        if (call.depth.write_enabled) surf.depth[z_idx] = z16;
        if constexpr (BlendMode == kBlendStdAlpha) {
            if (out_a == 0u) return;
        }

        const std::uint32_t tr = texel & 0xFFu;
        const std::uint32_t tg = (texel >> 8u) & 0xFFu;
        const std::uint32_t tb = (texel >> 16u) & 0xFFu;
        switch (call.texture.function) {
        case 0u:
            out_r = (out_r == 255u) ? tr : div255(out_r * tr);
            out_g = (out_g == 255u) ? tg : div255(out_g * tg);
            out_b = (out_b == 255u) ? tb : div255(out_b * tb);
            break;
        case 1u: {
            const std::uint32_t inv_ta = 255u - ta;
            out_r = div255(out_r * inv_ta + tr * ta);
            out_g = div255(out_g * inv_ta + tg * ta);
            out_b = div255(out_b * inv_ta + tb * ta);
            break;
        }
        case 2u:
            out_r = div255(out_r * (255u - tr)) + tr;
            out_g = div255(out_g * (255u - tg)) + tg;
            out_b = div255(out_b * (255u - tb)) + tb;
            break;
        default:
            out_r = tr;
            out_g = tg;
            out_b = tb;
            break;
        }
    } else {
        if (call.alpha_test.enabled && !alpha_passes(call.alpha_test.function, out_a, call.alpha_test.reference, call.alpha_test.mask)) {
            return;
        }
        if (call.depth.write_enabled) surf.depth[z_idx] = z16;
        if constexpr (BlendMode == kBlendStdAlpha) {
            if (out_a == 0u) return;
        }
    }

    if constexpr (BlendMode == kBlendNone) {
        write_target_pixel(surf, px, py, static_cast<std::uint8_t>(out_r), static_cast<std::uint8_t>(out_g),
            static_cast<std::uint8_t>(out_b), static_cast<std::uint8_t>(out_a));
    } else if constexpr (BlendMode == kBlendStdAlpha) {
        if (out_a == 255u && surf.format != 3u) {
            write_target_pixel(surf, px, py, static_cast<std::uint8_t>(out_r), static_cast<std::uint8_t>(out_g),
                static_cast<std::uint8_t>(out_b), 255u);
            return;
        }
        const std::uint32_t dst = read_target_pixel(surf, px, py);
        if (out_a == 255u) {
            write_target_pixel(surf, px, py, static_cast<std::uint8_t>(out_r), static_cast<std::uint8_t>(out_g),
                static_cast<std::uint8_t>(out_b), static_cast<std::uint8_t>(dst >> 24u));
            return;
        }
        const std::uint32_t inv_a = 255u - out_a;
        const auto wr = static_cast<std::uint8_t>(div255(out_r * out_a + (dst & 0xFFu) * inv_a));
        const auto wg = static_cast<std::uint8_t>(div255(out_g * out_a + ((dst >> 8u) & 0xFFu) * inv_a));
        const auto wb = static_cast<std::uint8_t>(div255(out_b * out_a + ((dst >> 16u) & 0xFFu) * inv_a));
        write_target_pixel(surf, px, py, wr, wg, wb, static_cast<std::uint8_t>(dst >> 24u));
    } else {
        const std::uint32_t dst = read_target_pixel(surf, px, py);
        std::uint8_t wr{}, wg{}, wb{}, wa{};
        blend_abgr_general(call.blend, out_r, out_g, out_b, out_a, dst, wr, wg, wb, wa);
        write_target_pixel(surf, px, py, wr, wg, wb, wa);
    }
}

[[nodiscard]] inline int classify_blend_mode(const gpu::DrawCall &call) noexcept {
    if (call.clear_mode) return kBlendGeneral;
    if (!call.blend.enabled) return kBlendNone;
    if (call.blend.equation == 0u && call.blend.source_factor == 2u && call.blend.destination_factor == 3u) {
        return kBlendStdAlpha;
    }
    return kBlendGeneral;
}

} // namespace

SoftwareGpu::SoftwareGpu() = default;

void SoftwareGpu::set_rasterize(bool enabled) {
    rasterize_ = enabled;
    if (!enabled) {
        std::vector<std::uint16_t>().swap(depth_buffer_);
        std::vector<ScreenVertex>().swap(screen_verts_);
        textures_.clear();
    }
}

void SoftwareGpu::attach(psprecomp::GuestMemory &memory, bool rasterize) {
    set_rasterize(rasterize);
    ge_.set_transfer_sink([this, &memory](const gpu::BlockTransfer &transfer) { apply_transfer(memory, transfer); });
    ge_.set_draw_sink([this, &memory](const gpu::DrawCall &call) {
        if (rasterize_) apply_draw(memory, call);
    });
}

void SoftwareGpu::apply_transfer(psprecomp::GuestMemory &memory, const gpu::BlockTransfer &transfer) {
    if (transfer.width == 0u || transfer.height == 0u || transfer.bytes_per_pixel == 0u) return;
    const std::uint32_t bpp = transfer.bytes_per_pixel;
    for (std::uint32_t y = 0; y < transfer.height; ++y) {
        const std::uint32_t src_addr = transfer.source +
            ((transfer.source_y + y) * transfer.source_stride + transfer.source_x) * bpp;
        const std::uint32_t dst_addr = transfer.destination +
            ((transfer.destination_y + y) * transfer.destination_stride + transfer.destination_x) * bpp;
        const std::size_t row_bytes = static_cast<std::size_t>(transfer.width) * bpp;
        if (!memory.contains(src_addr, row_bytes) || !memory.contains(dst_addr, row_bytes)) continue;
        const std::uint8_t *src = memory.raw_pointer(src_addr, row_bytes);
        std::uint8_t *dst = memory.raw_pointer(dst_addr, row_bytes);
        if (src != nullptr && dst != nullptr) {
            std::memmove(dst, src, row_bytes);
        } else {
            for (std::uint32_t i = 0; i < row_bytes; ++i) memory.store8(dst_addr + i, memory.load8(src_addr + i));
        }
    }
}

const SoftwareGpu::CachedTexture *SoftwareGpu::fetch_texture(
    const psprecomp::GuestMemory &memory, const gpu::TextureState &tex) {
    if (!tex.enabled || tex.width == 0u || tex.height == 0u || tex.address == 0u) return nullptr;
    const std::uint64_t key = gpu::texture_key(memory, tex);
    ++serial_;
    if (auto found = textures_.find(key); found != textures_.end()) {
        found->second.last_used = serial_;
        return &found->second;
    }
    CachedTexture entry;
    entry.width = tex.width;
    entry.height = tex.height;
    if (!gpu::decode_texture(memory, tex, entry.pixels)) return nullptr;
#if defined(__3DS__)
    const auto cache_bytes = [&]() {
        std::size_t sum = 0u;
        for (const auto &[k, v] : textures_) sum += v.pixels.size() * sizeof(std::uint32_t);
        return sum;
    };
    const std::size_t entry_bytes = entry.pixels.size() * sizeof(std::uint32_t);
    while (!textures_.empty() &&
           (textures_.size() >= kMaxCachedTextures || cache_bytes() + entry_bytes > kMaxCachedTextureBytes)) {
        auto oldest = std::min_element(textures_.begin(), textures_.end(),
            [](const auto &a, const auto &b) { return a.second.last_used < b.second.last_used; });
        if (oldest != textures_.end()) textures_.erase(oldest);
        else break;
    }
#else
    if (textures_.size() >= kMaxCachedTextures) {
        auto oldest = std::min_element(textures_.begin(), textures_.end(),
            [](const auto &a, const auto &b) { return a.second.last_used < b.second.last_used; });
        if (oldest != textures_.end()) textures_.erase(oldest);
    }
#endif
    entry.last_used = serial_;
    return &textures_.emplace(key, std::move(entry)).first->second;
}

template <bool HasTex, bool Through, bool DepthTest, int BlendMode>
void SoftwareGpu::raster_sprite_t(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
    const ScreenVertex &a, const ScreenVertex &b) {
    const int sx1 = static_cast<int>(call.viewport.scissor_x1);
    const int sy1 = static_cast<int>(call.viewport.scissor_y1);
    const int sx2 = std::min<int>(static_cast<int>(call.viewport.scissor_x2), static_cast<int>(kPspWidth) - 1);
    const int sy2 = std::min<int>(static_cast<int>(call.viewport.scissor_y2), static_cast<int>(kPspHeight) - 1);

    const float fx0 = std::min(a.x, b.x);
    const float fx1 = std::max(a.x, b.x);
    const float fy0 = std::min(a.y, b.y);
    const float fy1 = std::max(a.y, b.y);
    const int x0 = std::max(sx1, static_cast<int>(std::ceil(fx0 - 0.5f)));
    const int x1 = std::min(sx2, static_cast<int>(std::floor(fx1 - 0.5f)));
    const int y0 = std::max(sy1, static_cast<int>(std::ceil(fy0 - 0.5f)));
    const int y1 = std::min(sy2, static_cast<int>(std::floor(fy1 - 0.5f)));
    if (x0 > x1 || y0 > y1) return;

    const auto z16 = static_cast<std::uint16_t>(std::clamp(b.z, 0.0f, 65535.0f));
    const std::uint32_t sr = clamp_u8_f(b.color[0]);
    const std::uint32_t sg = clamp_u8_f(b.color[1]);
    const std::uint32_t sb = clamp_u8_f(b.color[2]);
    const std::uint32_t sa = clamp_u8_f(b.color[3]);

    const std::uint32_t *tex_pixels = HasTex ? tex->pixels.data() : nullptr;
    const int tex_w = HasTex ? static_cast<int>(tex->width) : 0;
    const int tex_h = HasTex ? static_cast<int>(tex->height) : 0;
    const bool pot_w = HasTex && (tex_w & (tex_w - 1)) == 0;
    const bool pot_h = HasTex && (tex_h & (tex_h - 1)) == 0;
    const float tex_inv_w = HasTex ? (1.0f / static_cast<float>(tex_w)) : 0.0f;
    const float tex_inv_h = HasTex ? (1.0f / static_cast<float>(tex_h)) : 0.0f;

    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float inv_dx = std::abs(dx) > 1e-5f ? (1.0f / dx) : 0.0f;
    const float inv_dy = std::abs(dy) > 1e-5f ? (1.0f / dy) : 0.0f;
    const float du_dx = (b.u - a.u) * inv_dx;
    const float dv_dy = (b.v - a.v) * inv_dy;
    const float u_start = a.u + (static_cast<float>(x0) + 0.5f - a.x) * du_dx;
    float v = a.v + (static_cast<float>(y0) + 0.5f - a.y) * dv_dy;

    if constexpr (HasTex && Through && !DepthTest && (BlendMode == kBlendStdAlpha || BlendMode == kBlendNone)) {
        if (surf.fb_base != nullptr && surf.format == 3u && !call.alpha_test.enabled &&
            call.texture.function == 0u &&
            std::abs(u_start) < 16384.0f && std::abs(du_dx) < 128.0f) {
            const int u_fp0 = static_cast<int>(std::floor(u_start * 65536.0f + 0.5f));
            const int du_fp = static_cast<int>(std::floor(du_dx * 65536.0f + 0.5f));
            const int mask_w = tex_w - 1;
            const bool copy_1to1 = (du_fp == 65536) && u_fp0 >= 0 && ((u_fp0 >> 16) + (x1 - x0)) < tex_w;
            const bool tcc = call.texture.alpha_from_texture;
            const bool write_z = call.depth.write_enabled;
            const bool white_vtx = (sr == 255u && sg == 255u && sb == 255u && sa == 255u);
            const bool black_vtx = (sr == 0u && sg == 0u && sb == 0u && sa == 255u);
            const auto plot_fast_px = [&](std::uint32_t *fb_row, std::uint16_t *z_row, int px, std::uint32_t texel) noexcept {
                std::uint32_t out_r{}, out_g{}, out_b{}, out_a{};
                if (white_vtx) {
                    out_r = texel & 0xFFu;
                    out_g = (texel >> 8u) & 0xFFu;
                    out_b = (texel >> 16u) & 0xFFu;
                    out_a = tcc ? (texel >> 24u) : 255u;
                } else if (black_vtx) {
                    out_r = out_g = out_b = 0u;
                    out_a = tcc ? (texel >> 24u) : 255u;
                } else {
                    const std::uint32_t tr = texel & 0xFFu;
                    const std::uint32_t tg = (texel >> 8u) & 0xFFu;
                    const std::uint32_t tb = (texel >> 16u) & 0xFFu;
                    const std::uint32_t ta = tcc ? (texel >> 24u) : 255u;
                    out_r = (sr == 255u) ? tr : div255(sr * tr);
                    out_g = (sg == 255u) ? tg : div255(sg * tg);
                    out_b = (sb == 255u) ? tb : div255(sb * tb);
                    out_a = tcc ? ((sa == 255u) ? ta : div255(sa * ta)) : sa;
                }
                if constexpr (BlendMode == kBlendNone) {
                    if (write_z) z_row[px] = z16;
                    fb_row[px] = out_r | (out_g << 8u) | (out_b << 16u) | (out_a << 24u);
                } else {
                    if (out_a == 0u) return;
                    if (write_z) z_row[px] = z16;
                    if (out_a == 255u) {
                        fb_row[px] = out_r | (out_g << 8u) | (out_b << 16u) | (fb_row[px] & 0xFF000000u);
                        return;
                    }
                    const std::uint32_t dst = fb_row[px];
                    const std::uint32_t inv_a = 255u - out_a;
                    const std::uint32_t wr = div255(out_r * out_a + (dst & 0xFFu) * inv_a);
                    const std::uint32_t wg = div255(out_g * out_a + ((dst >> 8u) & 0xFFu) * inv_a);
                    const std::uint32_t wb = div255(out_b * out_a + ((dst >> 16u) & 0xFFu) * inv_a);
                    fb_row[px] = wr | (wg << 8u) | (wb << 16u) | (dst & 0xFF000000u);
                }
            };
            for (int py = y0; py <= y1; ++py) {
                const int ty = tex_coord_int(v * tex_inv_h, tex_h, pot_h, tex_h - 1, call.texture.wrap_t);
                const std::uint32_t *tex_row = tex_pixels + static_cast<std::size_t>(ty) * static_cast<std::size_t>(tex_w);
                auto *fb_row = reinterpret_cast<std::uint32_t *>(
                    surf.fb_base + static_cast<std::size_t>(py) * surf.stride * 4u);
                std::uint16_t *z_row = surf.depth + static_cast<std::size_t>(py) * kDepthStride;
                if (copy_1to1) {
                    const std::uint32_t *src_row = tex_row + (u_fp0 >> 16) - x0;
                    for (int px = x0; px <= x1; ++px) plot_fast_px(fb_row, z_row, px, src_row[px]);
                } else {
                    int u_fp = u_fp0;
                    for (int px = x0; px <= x1; ++px) {
                        int tx = u_fp >> 16;
                        u_fp += du_fp;
                        if (call.texture.wrap_s == 1u) {
                            tx = tx < 0 ? 0 : (tx >= tex_w ? mask_w : tx);
                        } else if (pot_w) {
                            tx &= mask_w;
                        } else {
                            tx %= tex_w;
                            if (tx < 0) tx += tex_w;
                        }
                        plot_fast_px(fb_row, z_row, px, tex_row[tx]);
                    }
                }
                v += dv_dy;
            }
            return;
        }
    }

    for (int py = y0; py <= y1; ++py) {
        float u = u_start;
        for (int px = x0; px <= x1; ++px) {
            shade_pixel_t<HasTex, Through, DepthTest, BlendMode>(
                surf, call, px, py, z16, tex_pixels, tex_w, tex_h, pot_w, pot_h,
                tex_inv_w, tex_inv_h, u, v, sr, sg, sb, sa);
            u += du_dx;
        }
        v += dv_dy;
    }
}

void SoftwareGpu::raster_sprite(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
    const ScreenVertex &a, const ScreenVertex &b) {
    if (call.clear_mode) {
        const int sx1 = static_cast<int>(call.viewport.scissor_x1);
        const int sy1 = static_cast<int>(call.viewport.scissor_y1);
        const int sx2 = std::min<int>(static_cast<int>(call.viewport.scissor_x2), static_cast<int>(kPspWidth) - 1);
        const int sy2 = std::min<int>(static_cast<int>(call.viewport.scissor_y2), static_cast<int>(kPspHeight) - 1);
        const int x0 = std::max(sx1, static_cast<int>(std::ceil(std::min(a.x, b.x) - 0.5f)));
        const int x1 = std::min(sx2, static_cast<int>(std::floor(std::max(a.x, b.x) - 0.5f)));
        const int y0 = std::max(sy1, static_cast<int>(std::ceil(std::min(a.y, b.y) - 0.5f)));
        const int y1 = std::min(sy2, static_cast<int>(std::floor(std::max(a.y, b.y) - 0.5f)));
        if (x0 > x1 || y0 > y1) return;
        const auto z16 = static_cast<std::uint16_t>(std::clamp(b.z, 0.0f, 65535.0f));
        const std::uint32_t packed = pack_color_abgr(surf.format, clamp_u8_f(b.color[0]), clamp_u8_f(b.color[1]),
            clamp_u8_f(b.color[2]), clamp_u8_f(b.color[3]));
        const bool write_z = (call.clear_flags & 4u) != 0u;
        const bool write_c = (call.clear_flags & 3u) != 0u;
        for (int py = y0; py <= y1; ++py) {
            if (write_z) {
                std::fill(surf.depth + static_cast<std::size_t>(py) * kDepthStride + x0,
                    surf.depth + static_cast<std::size_t>(py) * kDepthStride + x1 + 1, z16);
            }
            if (write_c) {
                if (surf.fb_base != nullptr && surf.format == 3u) {
                    auto *row32 = reinterpret_cast<std::uint32_t *>(
                        surf.fb_base + (static_cast<std::size_t>(py) * surf.stride + static_cast<std::size_t>(x0)) * 4u);
                    if (packed == 0u) {
                        std::memset(row32, 0, static_cast<std::size_t>(x1 - x0 + 1) * 4u);
                    } else {
                        std::fill(row32, row32 + (x1 - x0 + 1), packed);
                    }
                } else {
                    for (int px = x0; px <= x1; ++px) write_target_packed(surf, px, py, packed);
                }
            }
        }
        return;
    }

    const bool has_tex = (tex != nullptr && !tex->pixels.empty());
    const bool through = call.through;
    const bool depth_t = call.depth.test_enabled;
    const int bm = classify_blend_mode(call);
    const int key = (has_tex ? 1 : 0) | ((through ? 1 : 0) << 1) | ((depth_t ? 1 : 0) << 2) | (bm << 3);
    switch (key) {
#define CASE_S(HT, TH, DT, BM) \
    case ((HT ? 1 : 0) | ((TH ? 1 : 0) << 1) | ((DT ? 1 : 0) << 2) | (BM << 3)): \
        raster_sprite_t<HT, TH, DT, BM>(surf, call, tex, a, b); break;
    CASE_S(false, false, false, 0) CASE_S(true, false, false, 0)
    CASE_S(false, true,  false, 0) CASE_S(true, true,  false, 0)
    CASE_S(false, false, true,  0) CASE_S(true, false, true,  0)
    CASE_S(false, true,  true,  0) CASE_S(true, true,  true,  0)
    CASE_S(false, false, false, 1) CASE_S(true, false, false, 1)
    CASE_S(false, true,  false, 1) CASE_S(true, true,  false, 1)
    CASE_S(false, false, true,  1) CASE_S(true, false, true,  1)
    CASE_S(false, true,  true,  1) CASE_S(true, true,  true,  1)
    CASE_S(false, false, false, 2) CASE_S(true, false, false, 2)
    CASE_S(false, true,  false, 2) CASE_S(true, true,  false, 2)
    CASE_S(false, false, true,  2) CASE_S(true, false, true,  2)
    CASE_S(false, true,  true,  2) CASE_S(true, true,  true,  2)
#undef CASE_S
    default:
        break;
    }
}

template <bool HasTex, bool Through, bool DepthTest, int BlendMode>
void SoftwareGpu::raster_triangle_t(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
    const ScreenVertex &a, const ScreenVertex &b, const ScreenVertex &c) {
    const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (std::abs(area) < 1e-4f) return;
    if (call.culling_enabled && !Through) {
        if ((call.cull_clockwise && area < 0.0f) || (!call.cull_clockwise && area > 0.0f)) return;
    }

    const int sx1 = static_cast<int>(call.viewport.scissor_x1);
    const int sy1 = static_cast<int>(call.viewport.scissor_y1);
    const int sx2 = std::min<int>(static_cast<int>(call.viewport.scissor_x2), static_cast<int>(kPspWidth) - 1);
    const int sy2 = std::min<int>(static_cast<int>(call.viewport.scissor_y2), static_cast<int>(kPspHeight) - 1);
    const int min_x = std::max(sx1, static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))));
    const int max_x = std::min(sx2, static_cast<int>(std::ceil(std::max({a.x, b.x, c.x}))));
    const int min_y = std::max(sy1, static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))));
    const int max_y = std::min(sy2, static_cast<int>(std::ceil(std::max({a.y, b.y, c.y}))));
    if (min_x > max_x || min_y > max_y) return;

    const std::uint32_t *tex_pixels = HasTex ? tex->pixels.data() : nullptr;
    const int tex_w = HasTex ? static_cast<int>(tex->width) : 0;
    const int tex_h = HasTex ? static_cast<int>(tex->height) : 0;
    const bool pot_w = HasTex && (tex_w & (tex_w - 1)) == 0;
    const bool pot_h = HasTex && (tex_h & (tex_h - 1)) == 0;
    const float tex_inv_w = HasTex ? (1.0f / static_cast<float>(tex_w)) : 0.0f;
    const float tex_inv_h = HasTex ? (1.0f / static_cast<float>(tex_h)) : 0.0f;

    const float sign = area > 0.0f ? 1.0f : -1.0f;
    const float inv_abs_area = 1.0f / std::abs(area);
    const float de0_dx = -(c.y - b.y) * sign;
    const float de0_dy = (c.x - b.x) * sign;
    const float de1_dx = -(a.y - c.y) * sign;
    const float de1_dy = (a.x - c.x) * sign;
    const float de2_dx = -(b.y - a.y) * sign;
    const float de2_dy = (b.x - a.x) * sign;

    const float start_x = static_cast<float>(min_x) + 0.5f;
    const float start_y = static_cast<float>(min_y) + 0.5f;
    float e0_row = ((c.x - b.x) * (start_y - b.y) - (c.y - b.y) * (start_x - b.x)) * sign;
    float e1_row = ((a.x - c.x) * (start_y - c.y) - (a.y - c.y) * (start_x - c.x)) * sign;
    float e2_row = ((b.x - a.x) * (start_y - a.y) - (b.y - a.y) * (start_x - a.x)) * sign;

    const bool affine_uv = Through ||
        (std::abs(a.inv_w - b.inv_w) <= 1e-6f && std::abs(a.inv_w - c.inv_w) <= 1e-6f);
    const float a_uw = a.u * a.inv_w, b_uw = b.u * b.inv_w, c_uw = c.u * c.inv_w;
    const float a_vw = a.v * a.inv_w, b_vw = b.v * b.inv_w, c_vw = c.v * c.inv_w;

    for (int py = min_y; py <= max_y; ++py) {
        float e0 = e0_row;
        float e1 = e1_row;
        float e2 = e2_row;
        bool inside = false;
        for (int px = min_x; px <= max_x; ++px) {
            if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f) {
                inside = true;
                const float w0 = e0 * inv_abs_area;
                const float w1 = e1 * inv_abs_area;
                const float w2 = e2 * inv_abs_area;
                const float z = w0 * a.z + w1 * b.z + w2 * c.z;
                const auto z16 = static_cast<std::uint16_t>(std::clamp(z, 0.0f, 65535.0f));
                if constexpr (DepthTest) {
                    const std::size_t z_idx = static_cast<std::size_t>(py) * kDepthStride + static_cast<std::size_t>(px);
                    if (!depth_passes(call.depth.function, z16, surf.depth[z_idx])) {
                        e0 += de0_dx; e1 += de1_dx; e2 += de2_dx;
                        continue;
                    }
                }
                float u{}, v{};
                if constexpr (HasTex) {
                    if (affine_uv) {
                        u = w0 * a.u + w1 * b.u + w2 * c.u;
                        v = w0 * a.v + w1 * b.v + w2 * c.v;
                    } else {
                        const float iw = w0 * a.inv_w + w1 * b.inv_w + w2 * c.inv_w;
                        const float w = iw > 1e-7f ? (1.0f / iw) : 1.0f;
                        u = (w0 * a_uw + w1 * b_uw + w2 * c_uw) * w;
                        v = (w0 * a_vw + w1 * b_vw + w2 * c_vw) * w;
                    }
                }
                const std::uint32_t r = clamp_u8_f(w0 * a.color[0] + w1 * b.color[0] + w2 * c.color[0]);
                const std::uint32_t g = clamp_u8_f(w0 * a.color[1] + w1 * b.color[1] + w2 * c.color[1]);
                const std::uint32_t bl = clamp_u8_f(w0 * a.color[2] + w1 * b.color[2] + w2 * c.color[2]);
                const std::uint32_t al = clamp_u8_f(w0 * a.color[3] + w1 * b.color[3] + w2 * c.color[3]);
                shade_pixel_t<HasTex, Through, false, BlendMode>(
                    surf, call, px, py, z16, tex_pixels, tex_w, tex_h, pot_w, pot_h,
                    tex_inv_w, tex_inv_h, u, v, r, g, bl, al);
            } else if (inside) {
                break;
            }
            e0 += de0_dx;
            e1 += de1_dx;
            e2 += de2_dx;
        }
        e0_row += de0_dy;
        e1_row += de1_dy;
        e2_row += de2_dy;
    }
}

void SoftwareGpu::raster_triangle(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
    const ScreenVertex &a, const ScreenVertex &b, const ScreenVertex &c) {
    if (call.clear_mode) {
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::abs(area) < 1e-4f) return;
        const int sx1 = static_cast<int>(call.viewport.scissor_x1);
        const int sy1 = static_cast<int>(call.viewport.scissor_y1);
        const int sx2 = std::min<int>(static_cast<int>(call.viewport.scissor_x2), static_cast<int>(kPspWidth) - 1);
        const int sy2 = std::min<int>(static_cast<int>(call.viewport.scissor_y2), static_cast<int>(kPspHeight) - 1);
        const int min_x = std::max(sx1, static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))));
        const int max_x = std::min(sx2, static_cast<int>(std::ceil(std::max({a.x, b.x, c.x}))));
        const int min_y = std::max(sy1, static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))));
        const int max_y = std::min(sy2, static_cast<int>(std::ceil(std::max({a.y, b.y, c.y}))));
        if (min_x > max_x || min_y > max_y) return;
        const float sign = area > 0.0f ? 1.0f : -1.0f;
        const float de0_dx = -(c.y - b.y) * sign, de0_dy = (c.x - b.x) * sign;
        const float de1_dx = -(a.y - c.y) * sign, de1_dy = (a.x - c.x) * sign;
        const float de2_dx = -(b.y - a.y) * sign, de2_dy = (b.x - a.x) * sign;
        const float start_x = static_cast<float>(min_x) + 0.5f, start_y = static_cast<float>(min_y) + 0.5f;
        float e0_row = ((c.x - b.x) * (start_y - b.y) - (c.y - b.y) * (start_x - b.x)) * sign;
        float e1_row = ((a.x - c.x) * (start_y - c.y) - (a.y - c.y) * (start_x - c.x)) * sign;
        float e2_row = ((b.x - a.x) * (start_y - a.y) - (b.y - a.y) * (start_x - a.x)) * sign;
        const auto z16 = static_cast<std::uint16_t>(std::clamp(a.z, 0.0f, 65535.0f));
        const std::uint32_t packed = pack_color_abgr(surf.format, clamp_u8_f(a.color[0]), clamp_u8_f(a.color[1]),
            clamp_u8_f(a.color[2]), clamp_u8_f(a.color[3]));
        const bool write_z = (call.clear_flags & 4u) != 0u;
        const bool write_c = (call.clear_flags & 3u) != 0u;
        for (int py = min_y; py <= max_y; ++py) {
            float e0 = e0_row, e1 = e1_row, e2 = e2_row;
            bool inside = false;
            for (int px = min_x; px <= max_x; ++px) {
                if (e0 >= 0.0f && e1 >= 0.0f && e2 >= 0.0f) {
                    inside = true;
                    if (write_z) surf.depth[static_cast<std::size_t>(py) * kDepthStride + static_cast<std::size_t>(px)] = z16;
                    if (write_c) write_target_packed(surf, px, py, packed);
                } else if (inside) {
                    break;
                }
                e0 += de0_dx; e1 += de1_dx; e2 += de2_dx;
            }
            e0_row += de0_dy; e1_row += de1_dy; e2_row += de2_dy;
        }
        return;
    }

    const bool has_tex = (tex != nullptr && !tex->pixels.empty());
    const bool through = call.through;
    const bool depth_t = call.depth.test_enabled;
    const int bm = classify_blend_mode(call);
    const int key = (has_tex ? 1 : 0) | ((through ? 1 : 0) << 1) | ((depth_t ? 1 : 0) << 2) | (bm << 3);
    switch (key) {
#define CASE_T(HT, TH, DT, BM) \
    case ((HT ? 1 : 0) | ((TH ? 1 : 0) << 1) | ((DT ? 1 : 0) << 2) | (BM << 3)): \
        raster_triangle_t<HT, TH, DT, BM>(surf, call, tex, a, b, c); break;
    CASE_T(false, false, false, 0) CASE_T(true, false, false, 0)
    CASE_T(false, true,  false, 0) CASE_T(true, true,  false, 0)
    CASE_T(false, false, true,  0) CASE_T(true, false, true,  0)
    CASE_T(false, true,  true,  0) CASE_T(true, true,  true,  0)
    CASE_T(false, false, false, 1) CASE_T(true, false, false, 1)
    CASE_T(false, true,  false, 1) CASE_T(true, true,  false, 1)
    CASE_T(false, false, true,  1) CASE_T(true, false, true,  1)
    CASE_T(false, true,  true,  1) CASE_T(true, true,  true,  1)
    CASE_T(false, false, false, 2) CASE_T(true, false, false, 2)
    CASE_T(false, true,  false, 2) CASE_T(true, true,  false, 2)
    CASE_T(false, false, true,  2) CASE_T(true, false, true,  2)
    CASE_T(false, true,  true,  2) CASE_T(true, true,  true,  2)
#undef CASE_T
    default:
        break;
    }
}

void SoftwareGpu::raster_line(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
    const ScreenVertex &a, const ScreenVertex &b) {
    const int sx1 = static_cast<int>(call.viewport.scissor_x1);
    const int sy1 = static_cast<int>(call.viewport.scissor_y1);
    const int sx2 = std::min<int>(static_cast<int>(call.viewport.scissor_x2), static_cast<int>(kPspWidth) - 1);
    const int sy2 = std::min<int>(static_cast<int>(call.viewport.scissor_y2), static_cast<int>(kPspHeight) - 1);
    if (sx2 < sx1 || sy2 < sy1) return;

    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const int steps = std::max(1, static_cast<int>(std::ceil(std::max(std::abs(dx), std::abs(dy)))));
    if (steps > 4096) return;

    const std::uint32_t *tex_pixels = (tex != nullptr && !tex->pixels.empty()) ? tex->pixels.data() : nullptr;
    const int tex_w = tex != nullptr ? static_cast<int>(tex->width) : 0;
    const int tex_h = tex != nullptr ? static_cast<int>(tex->height) : 0;
    const bool pot_w = tex_w > 0 && (tex_w & (tex_w - 1)) == 0;
    const bool pot_h = tex_h > 0 && (tex_h & (tex_h - 1)) == 0;
    const float tex_inv_w = tex_w > 0 ? (1.0f / static_cast<float>(tex_w)) : 0.0f;
    const float tex_inv_h = tex_h > 0 ? (1.0f / static_cast<float>(tex_h)) : 0.0f;

    for (int i = 0; i <= steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        const int px = static_cast<int>(std::lround(a.x + dx * t));
        const int py = static_cast<int>(std::lround(a.y + dy * t));
        if (px < sx1 || px > sx2 || py < sy1 || py > sy2) continue;

        const float iw = (1.0f - t) * a.inv_w + t * b.inv_w;
        const float w = iw > 1e-7f ? (1.0f / iw) : 1.0f;
        const float z = (1.0f - t) * a.z + t * b.z;
        const auto z16 = static_cast<std::uint16_t>(std::clamp(z, 0.0f, 65535.0f));
        const float u = ((1.0f - t) * a.u * a.inv_w + t * b.u * b.inv_w) * w;
        const float v = ((1.0f - t) * a.v * a.inv_w + t * b.v * b.inv_w) * w;
        const std::uint32_t r = clamp_u8_f((1.0f - t) * a.color[0] + t * b.color[0]);
        const std::uint32_t g = clamp_u8_f((1.0f - t) * a.color[1] + t * b.color[1]);
        const std::uint32_t bl = clamp_u8_f((1.0f - t) * a.color[2] + t * b.color[2]);
        const std::uint32_t al = clamp_u8_f((1.0f - t) * a.color[3] + t * b.color[3]);
        const std::size_t z_idx = static_cast<std::size_t>(py) * kDepthStride + static_cast<std::size_t>(px);
        if (call.clear_mode) {
            if ((call.clear_flags & 4u) != 0u) surf.depth[z_idx] = z16;
            if ((call.clear_flags & 3u) != 0u) {
                write_target_pixel(surf, px, py, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                    static_cast<std::uint8_t>(bl), static_cast<std::uint8_t>(al));
            }
            continue;
        }
        if (tex_pixels != nullptr) {
            shade_pixel_t<true, false, true, kBlendGeneral>(
                surf, call, px, py, z16, tex_pixels, tex_w, tex_h, pot_w, pot_h,
                tex_inv_w, tex_inv_h, u, v, r, g, bl, al);
        } else {
            shade_pixel_t<false, false, true, kBlendGeneral>(
                surf, call, px, py, z16, nullptr, 0, 0, false, false, 0.0f, 0.0f, u, v, r, g, bl, al);
        }
    }
}

void SoftwareGpu::apply_draw(psprecomp::GuestMemory &memory, const gpu::DrawCall &call) {
    if (call.vertices.empty() || call.target.color_address == 0u) return;

    static const bool perf = std::getenv("P2_PERF") != nullptr;
    using Clock = std::chrono::steady_clock;
    const auto t0 = perf ? Clock::now() : Clock::time_point{};

    const CachedTexture *tex = (!call.clear_mode && call.texture.enabled) ? fetch_texture(memory, call.texture) : nullptr;
    const auto t1 = perf ? Clock::now() : Clock::time_point{};
    const std::array<float, 16> mvp = call.through
        ? std::array<float, 16>{}
        : mul_mat4(call.projection, mul_mat4(call.view, call.world));

    screen_verts_.resize(call.vertices.size());
    for (std::size_t i = 0; i < call.vertices.size(); ++i) {
        const gpu::Vertex &src = call.vertices[i];
        ScreenVertex &dst = screen_verts_[i];
        if (call.through) {
            dst.x = src.position[0];
            dst.y = src.position[1];
            dst.z = src.position[2];
            dst.inv_w = 1.0f;
        } else {
            const auto clip = mul_mat4_vec4(mvp, {src.position[0], src.position[1], src.position[2], 1.0f});
            const float w = std::abs(clip[3]) > 1e-6f ? clip[3] : (clip[3] < 0.0f ? -1e-6f : 1e-6f);
            dst.inv_w = 1.0f / w;
            const float nx = clip[0] * dst.inv_w;
            const float ny = clip[1] * dst.inv_w;
            const float nz = clip[2] * dst.inv_w;
            dst.x = nx * call.viewport.x_scale + (call.viewport.x_offset - call.viewport.offset_x);
            dst.y = ny * call.viewport.y_scale + (call.viewport.y_offset - call.viewport.offset_y);
            dst.z = nz * call.viewport.z_scale + call.viewport.z_offset;
        }
        dst.u = src.texcoord[0];
        dst.v = src.texcoord[1];
        const std::uint32_t color_word = (call.has_vertex_color || call.clear_mode) ? src.color : call.material_color;
        dst.color = {
            static_cast<float>(color_word & 0xFFu),
            static_cast<float>((color_word >> 8u) & 0xFFu),
            static_cast<float>((color_word >> 16u) & 0xFFu),
            static_cast<float>((color_word >> 24u) & 0xFFu),
        };
    }

    if (depth_buffer_.size() < kDepthStride * kDepthHeight) {
        depth_buffer_.assign(kDepthStride * kDepthHeight, 0xFFFFu);
    }

    TargetSurface surf;
    surf.memory = &memory;
    surf.target = &call.target;
    surf.depth = depth_buffer_.data();
    surf.stride = call.target.color_stride != 0u ? call.target.color_stride : 512u;
    surf.format = call.target.color_format;
    surf.bpp = bytes_per_pixel(surf.format);
    const std::size_t sx2 = std::min<std::size_t>(call.viewport.scissor_x2, kPspWidth - 1u);
    const std::size_t sy2 = std::min<std::size_t>(call.viewport.scissor_y2, kPspHeight - 1u);
    if (surf.stride <= 2048u) {
        const std::size_t span_bytes = (sy2 * surf.stride + sx2 + 1u) * surf.bpp;
        if (memory.contains(call.target.color_address, span_bytes)) {
            surf.fb_base = memory.raw_pointer(call.target.color_address, span_bytes);
        }
    }

    const std::size_t count = call.indices.empty() ? screen_verts_.size() : call.indices.size();
    const auto vtx = [&](std::size_t idx) -> const ScreenVertex & {
        const std::size_t vi = call.indices.empty() ? idx : call.indices[idx];
        return screen_verts_[std::min(vi, screen_verts_.size() - 1u)];
    };

    switch (call.primitive) {
    case gpu::PrimitiveType::Points:
        for (std::size_t i = 0; i < count; ++i) raster_line(surf, call, tex, vtx(i), vtx(i));
        break;
    case gpu::PrimitiveType::Lines:
        for (std::size_t i = 0; i + 1u < count; i += 2u) raster_line(surf, call, tex, vtx(i), vtx(i + 1u));
        break;
    case gpu::PrimitiveType::LineStrip:
        for (std::size_t i = 0; i + 1u < count; ++i) raster_line(surf, call, tex, vtx(i), vtx(i + 1u));
        break;
    case gpu::PrimitiveType::Sprites:
        for (std::size_t i = 0; i + 1u < count; i += 2u) raster_sprite(surf, call, tex, vtx(i), vtx(i + 1u));
        break;
    case gpu::PrimitiveType::Triangles:
        for (std::size_t i = 0; i + 2u < count; i += 3u) raster_triangle(surf, call, tex, vtx(i), vtx(i + 1u), vtx(i + 2u));
        break;
    case gpu::PrimitiveType::TriangleStrip:
        if (count == 4u && call.indices.empty() && call.through && !call.clear_mode) {
            const auto &q0 = vtx(0u), &q1 = vtx(1u), &q2 = vtx(2u), &q3 = vtx(3u);
            const auto eq = [](float p, float q) noexcept { return std::abs(p - q) <= 1e-4f; };
            bool uniform = eq(q0.z, q1.z) && eq(q0.z, q2.z) && eq(q0.z, q3.z);
            for (int c = 0; c < 4 && uniform; ++c) {
                uniform = eq(q0.color[c], q1.color[c]) && eq(q0.color[c], q2.color[c]) && eq(q0.color[c], q3.color[c]);
            }
            const bool row_strip = uniform &&
                eq(q0.x, q2.x) && eq(q1.x, q3.x) && eq(q0.y, q1.y) && eq(q2.y, q3.y) &&
                eq(q0.u, q2.u) && eq(q1.u, q3.u) && eq(q0.v, q1.v) && eq(q2.v, q3.v);
            const bool col_strip = uniform &&
                eq(q0.x, q1.x) && eq(q2.x, q3.x) && eq(q0.y, q2.y) && eq(q1.y, q3.y) &&
                eq(q0.u, q1.u) && eq(q2.u, q3.u) && eq(q0.v, q2.v) && eq(q1.v, q3.v);
            if (row_strip || col_strip) {
                raster_sprite(surf, call, tex, q0, q3);
                break;
            }
        }
        for (std::size_t i = 0; i + 2u < count; ++i) {
            if ((i & 1u) != 0u)
                raster_triangle(surf, call, tex, vtx(i + 1u), vtx(i), vtx(i + 2u));
            else
                raster_triangle(surf, call, tex, vtx(i), vtx(i + 1u), vtx(i + 2u));
        }
        break;
    case gpu::PrimitiveType::TriangleFan:
        for (std::size_t i = 1u; i + 1u < count; ++i) raster_triangle(surf, call, tex, vtx(0u), vtx(i), vtx(i + 1u));
        break;
    default:
        break;
    }

    if (perf) {
        const auto t2 = Clock::now();
        static std::uint64_t draws = 0, tex_us = 0, rast_us = 0;
        ++draws;
        tex_us += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        rast_us += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
        if ((draws % 5000u) == 0u) {
            std::cout << "[gpu-perf] draws=" << draws << " tex_ms=" << (tex_us / 1000.0)
                      << " rast_ms=" << (rast_us / 1000.0) << " tex_cache=" << textures_.size() << "\n";
        }
    }
}

void SoftwareGpu::extract_framebuffer_rgba(const psprecomp::GuestMemory &memory, std::uint32_t address,
    std::uint32_t stride, std::uint32_t format, std::vector<std::uint32_t> &out_pixels) const {
    out_pixels.resize(static_cast<std::size_t>(kPspWidth) * kPspHeight);
    if (address == 0u) {
        std::fill(out_pixels.begin(), out_pixels.end(), 0xFF000000u);
        return;
    }
    const std::uint32_t bpp = bytes_per_pixel(format);
    const std::uint32_t row_stride = stride != 0u ? stride : 512u;
    for (std::uint32_t y = 0; y < kPspHeight; ++y) {
        const std::uint32_t row_addr = address + y * row_stride * bpp;
        const std::uint8_t *row_ptr = memory.contains(row_addr, kPspWidth * bpp) ? memory.raw_pointer(row_addr, kPspWidth * bpp) : nullptr;
        std::uint32_t *dst_row = out_pixels.data() + static_cast<std::size_t>(y) * kPspWidth;
        if (row_ptr != nullptr && format == 3u) {
            for (std::uint32_t x = 0; x < kPspWidth; ++x) {
                std::uint32_t raw{};
                std::memcpy(&raw, row_ptr + x * 4u, 4u);
                dst_row[x] = raw | 0xFF000000u;
            }
            continue;
        }
        for (std::uint32_t x = 0; x < kPspWidth; ++x) {
            std::uint32_t raw = 0u;
            if (row_ptr != nullptr) {
                std::uint16_t raw16{};
                std::memcpy(&raw16, row_ptr + x * 2u, 2u);
                raw = raw16;
            } else if (memory.contains(row_addr + x * bpp, bpp)) {
                raw = bpp == 4u ? memory.load32(row_addr + x * 4u) : memory.load16(row_addr + x * 2u);
            }
            dst_row[x] = unpack_color_abgr(format, raw) | 0xFF000000u;
        }
    }
}

} // namespace p2_psp
