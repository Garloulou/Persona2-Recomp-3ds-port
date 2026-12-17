#include "p2_3ds_gpu.hpp"

#if defined(__3DS__)

#include "p2_3ds_host.hpp"
#include "p2_3ds_vshader_shbin.hpp"
#include "p2_texture_decode.hpp"

#include <3ds.h>
#include <citro3d.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace p2_psp {
namespace {

constexpr std::uint32_t kVertsPerFrame = 8192u;
constexpr std::uint32_t kFrameSlots = 2u;
constexpr std::size_t kMaxCtrTextures = 128u;
constexpr std::size_t kTexBudgetBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMinVramHeadroomBytes = 256u * 1024u;
constexpr bool kDoubleAlphaAsAlpha = true;

// The input format of the display transfer must match the colour format of the render target.
[[nodiscard]] constexpr u32 display_transfer_flags(bool rgba8_target) noexcept {
    return GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |
        GX_TRANSFER_IN_FORMAT(rgba8_target ? GX_TRANSFER_FMT_RGBA8 : GX_TRANSFER_FMT_RGB565) |
        GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |
        GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);
}

struct CtrVertex {
    float x{};
    float y{};
    float z{};
    float u{};
    float v{};
    std::uint32_t abgr{};
};

static_assert(sizeof(CtrVertex) == 24u);

struct CachedCtrTex {
    C3D_Tex tex{};
    std::uint64_t content_key{};
    std::uint32_t last_upload_frame{UINT32_MAX};
    std::uint16_t orig_w{};
    std::uint16_t orig_h{};
    std::uint16_t hw_w{};
    std::uint16_t hw_h{};
    std::size_t byte_size{};
    std::uint64_t last_used{};
    std::uint8_t mag{0xFFu};
    std::uint8_t min{0xFFu};
    std::uint8_t ws{0xFFu};
    std::uint8_t wt{0xFFu};
    bool on_vram{};
    bool valid{};
};

struct MortonXY {
    std::uint8_t x;
    std::uint8_t y;
};

constexpr std::array<MortonXY, 64u> make_morton_inv_lut() noexcept {
    std::array<MortonXY, 64u> lut{};
    for (std::uint32_t y = 0; y < 8u; ++y) {
        for (std::uint32_t x = 0; x < 8u; ++x) {
            const std::uint32_t m = (x & 1u) | ((y & 1u) << 1u) | ((x & 2u) << 1u) |
                ((y & 2u) << 2u) | ((x & 4u) << 2u) | ((y & 4u) << 3u);
            lut[m] = {static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y)};
        }
    }
    return lut;
}

constexpr auto kMortonInv = make_morton_inv_lut();

[[nodiscard]] constexpr std::uint16_t next_pow2_min8(std::uint16_t v) noexcept {
    std::uint16_t p = 8u;
    while (p < v && p < 1024u) p <<= 1u;
    return p;
}

[[nodiscard]] inline GPU_TEXCOLOR pick_ctr_tex_format(const gpu::TextureState &tex) noexcept {
    if (tex.format == gpu::TextureFormat::Rgba5650) return GPU_RGB565;
    if (tex.format == gpu::TextureFormat::Rgba5551) return GPU_RGBA5551;
    if (tex.format == gpu::TextureFormat::Rgba4444) return GPU_RGBA4;
    if (tex.format == gpu::TextureFormat::Rgba8888 && !tex.alpha_from_texture &&
        static_cast<std::uint32_t>(tex.width) * tex.height >= 65536u) {
        return GPU_RGB565;
    }
    if (tex.format == gpu::TextureFormat::Clut4 || tex.format == gpu::TextureFormat::Clut8 ||
        tex.format == gpu::TextureFormat::Clut16) {
        if (tex.clut_format == 0u) return GPU_RGB565;
        if (tex.clut_format == 1u) return GPU_RGBA5551;
        if (tex.clut_format == 2u) return GPU_RGBA4;
    }
    return GPU_RGBA8;
}

[[nodiscard]] inline std::uint16_t pack_ctr_565(std::uint32_t abgr) noexcept {
    return static_cast<std::uint16_t>(((abgr & 0xF8u) << 8u) | ((abgr & 0xFC00u) >> 5u) | ((abgr >> 19u) & 0x1Fu));
}

[[nodiscard]] inline std::uint16_t pack_ctr_5551(std::uint32_t abgr) noexcept {
    return static_cast<std::uint16_t>(
        ((abgr & 0xF8u) << 8u) | ((abgr & 0xF800u) >> 5u) | ((abgr >> 18u) & 0x3Eu) | (abgr >> 31u));
}

[[nodiscard]] inline std::uint16_t pack_ctr_4444(std::uint32_t abgr) noexcept {
    return static_cast<std::uint16_t>(
        ((abgr & 0xF0u) << 8u) | ((abgr & 0xF000u) >> 4u) | ((abgr & 0xF00000u) >> 16u) | (abgr >> 28u));
}

[[nodiscard]] inline std::uint16_t conv_psp16_565(std::uint16_t p) noexcept {
    return static_cast<std::uint16_t>((p << 11u) | (p & 0x07E0u) | (p >> 11u));
}

[[nodiscard]] inline std::uint16_t conv_psp16_5551(std::uint16_t p) noexcept {
    return static_cast<std::uint16_t>(
        ((p & 0x001Fu) << 11u) | ((p & 0x03E0u) << 1u) | ((p & 0x7C00u) >> 9u) | (p >> 15u));
}

[[nodiscard]] inline std::uint16_t conv_psp16_4444(std::uint16_t p) noexcept {
    return static_cast<std::uint16_t>(
        ((p & 0x000Fu) << 12u) | ((p & 0x00F0u) << 4u) | ((p & 0x0F00u) >> 4u) | (p >> 12u));
}

[[nodiscard]] inline std::uint64_t make_shape_key(
    std::uint32_t address, std::uint16_t orig_w, std::uint16_t orig_h, GPU_TEXCOLOR ctr_fmt) noexcept {
    return (static_cast<std::uint64_t>(address & 0x1FFFFFFFu) << 28u) ^
        (static_cast<std::uint64_t>(orig_w) << 16u) ^
        (static_cast<std::uint64_t>(orig_h) << 4u) ^
        static_cast<std::uint64_t>(ctr_fmt);
}

[[nodiscard]] GPU_BLENDEQUATION map_blend_eq(std::uint32_t eq) noexcept {
    switch (eq) {
    case 1u: return GPU_BLEND_SUBTRACT;
    case 2u: return GPU_BLEND_REVERSE_SUBTRACT;
    case 3u: return GPU_BLEND_MIN;
    case 4u: return GPU_BLEND_MAX;
    case 0u:
    default: return GPU_BLEND_ADD;
    }
}

[[nodiscard]] GPU_BLENDFACTOR map_blend_factor(std::uint32_t mode, bool is_src) noexcept {
    switch (mode) {
    case 0u: return is_src ? GPU_DST_COLOR : GPU_SRC_COLOR;
    case 1u: return is_src ? GPU_ONE_MINUS_DST_COLOR : GPU_ONE_MINUS_SRC_COLOR;
    case 2u: return GPU_SRC_ALPHA;
    case 3u: return GPU_ONE_MINUS_SRC_ALPHA;
    case 4u: return GPU_DST_ALPHA;
    case 5u: return GPU_ONE_MINUS_DST_ALPHA;
    // PSP "double alpha" factors (2*a). PICA200 has no x2 factor, so the plain alpha factor is the closest match
    // (the previous ONE/ZERO mapping turned soft blends into opaque/invisible draws).
    // Set kDoubleAlphaAsAlpha to false to get the previous behaviour (6/8 -> ONE, 7/9 -> ZERO) for A/B testing.
    case 6u: return kDoubleAlphaAsAlpha ? GPU_SRC_ALPHA : GPU_ONE;
    case 7u: return kDoubleAlphaAsAlpha ? GPU_ONE_MINUS_SRC_ALPHA : GPU_ZERO;
    case 8u: return kDoubleAlphaAsAlpha ? GPU_DST_ALPHA : GPU_ONE;
    case 9u: return kDoubleAlphaAsAlpha ? GPU_ONE_MINUS_DST_ALPHA : GPU_ZERO;
    case 10u: return GPU_CONSTANT_COLOR;
    default: return is_src ? GPU_ONE : GPU_ZERO;
    }
}

[[nodiscard]] GPU_TESTFUNC map_test_func(std::uint32_t func) noexcept {
    return static_cast<GPU_TESTFUNC>(func <= 7u ? func : 1u);
}

} // namespace

struct CtrGpuBackend::Impl {
    bool initialized{};
    bool prof_enabled{};
    bool in_frame{};
    C3D_RenderTarget *target{};
    DVLB_s *dvlb{};
    shaderProgram_s program{};
    int uLoc_projection{-1};
    int uLoc_uv_scale_off{-1};
    C3D_Mtx ortho{};
    CtrVertex *vbo{};
    std::uint32_t verts_per_frame{kVertsPerFrame};
    std::uint32_t frame_slot{};
    std::uint32_t vbo_used{};
    std::uint64_t prof_draws{};
    std::uint64_t prof_skipped_target{};
    std::uint64_t prof_tex_lookups{};
    std::uint64_t prof_tex_misses{};
    std::uint64_t prof_hash_ticks{};
    std::uint64_t prof_dec_ticks{};
    std::uint64_t prof_morton_ticks{};
    std::uint64_t prof_draw_ticks{};
    std::uint64_t prof_present_ticks{};
    std::uint32_t prof_frames{};
    std::uint32_t last_skipped_addr{};
    alignas(4) std::array<u32, 256u> shbin_buf{};
    C3D_Tex white_tex{};
    bool white_tex_valid{};
    std::unordered_map<std::uint64_t, CachedCtrTex> textures;
    std::unordered_map<std::uint64_t, CachedCtrTex> dynamic_textures;
    std::unordered_map<std::uint64_t, std::uint16_t> addr_churn;
    std::uint64_t serial{};
    struct FrameTexMemo {
        std::uint32_t gen{};
        std::uint32_t address{};
        std::uint32_t clut_address{};
        std::uint16_t width{};
        std::uint16_t height{};
        std::uint16_t buffer_width{};
        std::uint16_t clut_mask{};
        gpu::TextureFormat format{};
        std::uint8_t swizzled{};
        std::uint8_t alpha_from_tex{};
        std::uint8_t clut_format{};
        std::uint8_t clut_shift{};
        std::uint8_t clut_offset{};
        std::uint64_t key{};
        CachedCtrTex *cached{};
    };
    static constexpr std::size_t kMemoBuckets = 64u;
    std::array<FrameTexMemo, kMemoBuckets * 2u> frame_tex_memo{};
    std::uint32_t memo_gen{1u};
    std::uint8_t memo_rr{};
    std::size_t total_tex_bytes{};
    std::vector<std::uint32_t> raw_rgba;
    std::uint8_t *staging_arena{};
    std::size_t staging_cap{};
    std::size_t staging_used{};
    std::vector<void *> pending_staging;
    bool logged_tex_fail{};
    CachedCtrTex mpeg_cached_tex{};
    std::uint16_t *mpeg_stage{};
    std::uint32_t mpeg_vram_addr{};
    // Cached 3D transform components to avoid recomputing view*proj*vp across consecutive meshes.
    bool mtx_cache_valid{};
    float last_vp_xs{}, last_vp_xo{}, last_vp_ys{}, last_vp_yo{}, last_vp_zs{}, last_vp_zo{};
    std::array<float, 16> last_proj{};
    std::array<float, 16> last_view{};
    std::array<float, 16> last_world{};
    std::array<float, 16> cached_vp_ortho{};
    std::array<float, 16> cached_pv{};
    C3D_Mtx cached_combined{};
    // State cache & triangle batching for consecutive identical-state 2D quads.
    bool state_valid{};
    std::uint8_t st_tev_stages{1u};
    std::uint32_t st_sx1{}, st_sy1{}, st_sx2{}, st_sy2{};
    bool st_through{};
    bool st_cull_en{};
    bool st_cull_cw{};
    const CachedCtrTex *st_tex{};
    std::uint8_t st_mag{}, st_min{}, st_ws{}, st_wt{};
    float st_su{}, st_sv{}, st_ou{}, st_ov{};
    bool st_clear{};
    std::uint8_t st_tfn{}, st_tcc{};
    std::uint32_t st_clear_flags{};
    bool st_dtest{}, st_dwrite{};
    std::uint8_t st_dfunc{};
    bool st_atest{};
    std::uint8_t st_afunc{};
    int st_aref{};
    bool st_blend{};
    std::uint8_t st_beq{}, st_bs{}, st_bd{};
    std::uint32_t st_bfix{};
    std::uint32_t batch_start{};
    std::uint32_t batch_count{};
    std::uint32_t fb_addr_a{0x04000000u};
    std::uint32_t fb_addr_b{0x04088000u};
    bool has_clear_cache{};
    std::uint32_t last_clear_fb{};
    std::uint32_t last_clear_flags{};
    std::uint32_t last_clear_color{};
    float last_clear_x0{}, last_clear_y0{}, last_clear_x1{}, last_clear_y1{};

    bool is_display_target(std::uint32_t addr) const noexcept {
        return addr == fb_addr_a || addr == fb_addr_b;
    }

    void flush_batch() {
        if (batch_count > 0u) {
            C3D_DrawArrays(GPU_TRIANGLES, static_cast<int>(batch_start), static_cast<int>(batch_count));
            batch_count = 0u;
        }
    }

    void setup_pipeline_state() {
        C3D_BindProgram(&program);
        C3D_AttrInfo *attr = C3D_GetAttrInfo();
        AttrInfo_Init(attr);
        AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 3);         // v0: position
        AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 2);         // v1: texcoord
        AttrInfo_AddLoader(attr, 2, GPU_UNSIGNED_BYTE, 4); // v2: abgr color

        C3D_BufInfo *buf = C3D_GetBufInfo();
        BufInfo_Init(buf);
        BufInfo_Add(buf, vbo, sizeof(CtrVertex), 3, 0x210);

        C3D_DepthMap(true, -1.0f, 0.0f);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_EarlyDepthTest(false, GPU_EARLYDEPTH_LEQUAL, 0);
        C3D_FragOpMode(GPU_FRAGOPMODE_GL);
        C3D_TexEnvInit(C3D_GetTexEnv(1));
        state_valid = false;
        st_tev_stages = 1u;
        batch_start = 0u;
        batch_count = 0u;
    }

    void free_pending_staging() {
        for (void *p : pending_staging) {
            if (p != nullptr) linearFree(p);
        }
        pending_staging.clear();
    }

    void ensure_frame() {
        if (in_frame) return;
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        free_pending_staging();
        staging_used = 0u;
        C3D_FrameDrawOn(target);
        setup_pipeline_state();
        vbo_used = 0u;
        in_frame = true;
    }

    void evict_oldest_texture() {
        if (textures.empty()) return;
        auto oldest = std::min_element(textures.begin(), textures.end(),
            [](const auto &a, const auto &b) { return a.second.last_used < b.second.last_used; });
        if (oldest == textures.end()) return;
        if (st_tex == &oldest->second) {
            flush_batch();
            st_tex = nullptr;
            state_valid = false;
        }
        if (oldest->second.byte_size <= total_tex_bytes) total_tex_bytes -= oldest->second.byte_size;
        if (oldest->second.valid) C3D_TexDelete(&oldest->second.tex);
        textures.erase(oldest);
        ++memo_gen;
    }

    void evict_textures_if_needed(std::size_t needed_bytes) {
        while (!textures.empty() &&
               (textures.size() >= kMaxCtrTextures ||
                total_tex_bytes + needed_bytes > kTexBudgetBytes ||
                vramSpaceFree() < needed_bytes + kMinVramHeadroomBytes)) {
            evict_oldest_texture();
        }
    }

    const CachedCtrTex *fetch_texture(const psprecomp::GuestMemory &memory, const gpu::TextureState &tex) {
        if (!tex.enabled || tex.width == 0u || tex.height == 0u || tex.address == 0u) return nullptr;
        ++prof_tex_lookups;
        if (mpeg_cached_tex.valid && mpeg_vram_addr != 0u &&
            (tex.address & 0x0FFFFFFFu) == mpeg_vram_addr &&
            tex.format == gpu::TextureFormat::Rgba8888 && tex.width >= 480u && tex.height >= 272u) {
            mpeg_cached_tex.orig_w = tex.width;
            mpeg_cached_tex.orig_h = tex.height;
            mpeg_cached_tex.last_used = ++serial;
            return &mpeg_cached_tex;
        }
        const std::uint8_t swiz = tex.swizzled ? 1u : 0u;
        const std::uint8_t tcc = tex.alpha_from_texture ? 1u : 0u;
        const auto match_memo = [&](const FrameTexMemo &m) noexcept -> bool {
            return m.gen == memo_gen && m.address == tex.address && m.clut_address == tex.clut_address &&
                m.width == tex.width && m.height == tex.height && m.buffer_width == tex.buffer_width &&
                m.format == tex.format && m.swizzled == swiz && m.alpha_from_tex == tcc &&
                m.clut_format == tex.clut_format && m.clut_shift == tex.clut_shift &&
                m.clut_mask == tex.clut_mask && m.clut_offset == tex.clut_offset;
        };
        const std::size_t bucket =
            ((tex.address >> 4u) ^ (tex.clut_address >> 3u) ^ (static_cast<std::uint32_t>(tex.format) << 4u)) &
            (kMemoBuckets - 1u);
        const std::size_t slot0 = bucket * 2u;
        const std::size_t slot1 = slot0 + 1u;
        std::uint64_t key = 0u;
        std::size_t memo_slot = slot0;
        if (match_memo(frame_tex_memo[slot0])) {
            if (frame_tex_memo[slot0].cached != nullptr) {
                frame_tex_memo[slot0].cached->last_used = ++serial;
                return frame_tex_memo[slot0].cached;
            }
            key = frame_tex_memo[slot0].key;
            memo_slot = slot0;
        } else if (match_memo(frame_tex_memo[slot1])) {
            if (frame_tex_memo[slot1].cached != nullptr) {
                frame_tex_memo[slot1].cached->last_used = ++serial;
                return frame_tex_memo[slot1].cached;
            }
            key = frame_tex_memo[slot1].key;
            memo_slot = slot1;
        } else {
            const GPU_TEXCOLOR ctr_fmt_tmp = pick_ctr_tex_format(tex);
            const u64 t0 = prof_enabled ? svcGetSystemTick() : 0u;
            key = gpu::texture_key(memory, tex);
            if (tex.format == gpu::TextureFormat::Rgba8888 && ctr_fmt_tmp == GPU_RGB565) key ^= 0x56508888ull;
            if (prof_enabled) prof_hash_ticks += (svcGetSystemTick() - t0);
            memo_slot = (frame_tex_memo[slot0].gen != memo_gen) ? slot0
                : (frame_tex_memo[slot1].gen != memo_gen) ? slot1
                : (slot0 + ((memo_rr ^= 1u) & 1u));
            frame_tex_memo[memo_slot] = FrameTexMemo{
                memo_gen, tex.address, tex.clut_address, tex.width, tex.height,
                static_cast<std::uint16_t>(tex.buffer_width),
                static_cast<std::uint16_t>(tex.clut_mask), tex.format,
                swiz, tcc,
                static_cast<std::uint8_t>(tex.clut_format),
                static_cast<std::uint8_t>(tex.clut_shift),
                static_cast<std::uint8_t>(tex.clut_offset), key, nullptr};
        }
        const GPU_TEXCOLOR ctr_fmt = pick_ctr_tex_format(tex);
        ++serial;
        if (auto it = textures.find(key); it != textures.end()) {
            it->second.last_used = serial;
            frame_tex_memo[memo_slot].cached = &it->second;
            return &it->second;
        }
        const std::uint16_t orig_w = tex.width;
        const std::uint16_t orig_h = tex.height;
        const std::uint16_t hw_w = next_pow2_min8(orig_w);
        const std::uint16_t hw_h = next_pow2_min8(orig_h);
        const std::uint64_t shape_key = make_shape_key(tex.address, orig_w, orig_h, ctr_fmt);
        const std::uint64_t dyn_key_active = (shape_key << 1u) | (frame_slot & 1u);
        if (auto dit = dynamic_textures.find(dyn_key_active); dit != dynamic_textures.end() &&
            dit->second.valid && dit->second.content_key == key &&
            dit->second.hw_w == hw_w && dit->second.hw_h == hw_h) {
            dit->second.last_used = serial;
            frame_tex_memo[memo_slot].cached = &dit->second;
            return &dit->second;
        }
        const std::uint64_t dyn_key_other = (shape_key << 1u) | ((frame_slot ^ 1u) & 1u);
        if (auto dit = dynamic_textures.find(dyn_key_other); dit != dynamic_textures.end() &&
            dit->second.valid && dit->second.content_key == key &&
            dit->second.hw_w == hw_w && dit->second.hw_h == hw_h) {
            dit->second.last_used = serial;
            frame_tex_memo[memo_slot].cached = &dit->second;
            return &dit->second;
        }
        ++prof_tex_misses;

        const std::uint32_t *direct_src32 = nullptr;
        const std::uint16_t *direct_src16 = nullptr;
        std::uint32_t src_stride = orig_w;
        if (!tex.swizzled) {
            src_stride = tex.buffer_width != 0u ? tex.buffer_width : orig_w;
            if (src_stride >= orig_w) {
                if (tex.format == gpu::TextureFormat::Rgba8888) {
                    const std::size_t need_bytes = static_cast<std::size_t>(src_stride) * orig_h * 4u;
                    if (memory.contains(tex.address, need_bytes)) {
                        direct_src32 = reinterpret_cast<const std::uint32_t *>(memory.raw_pointer(tex.address, need_bytes));
                    }
                } else if (tex.format == gpu::TextureFormat::Rgba5650 ||
                           tex.format == gpu::TextureFormat::Rgba5551 ||
                           tex.format == gpu::TextureFormat::Rgba4444) {
                    const std::size_t need_bytes = static_cast<std::size_t>(src_stride) * orig_h * 2u;
                    if (memory.contains(tex.address, need_bytes)) {
                        direct_src16 = reinterpret_cast<const std::uint16_t *>(memory.raw_pointer(tex.address, need_bytes));
                    }
                }
            }
        }
        const u64 t2 = prof_enabled ? svcGetSystemTick() : 0u;
        if (direct_src32 == nullptr && direct_src16 == nullptr) {
            if (!gpu::decode_texture(memory, tex, raw_rgba) || raw_rgba.empty()) return nullptr;
            src_stride = orig_w;
        }
        const u64 t3 = prof_enabled ? svcGetSystemTick() : 0u;
        if (prof_enabled) prof_dec_ticks += (t3 - t2);

        const std::size_t bpp = (ctr_fmt == GPU_RGBA8) ? 4u : 2u;
        const std::size_t tex_bytes = static_cast<std::size_t>(hw_w) * hw_h * bpp;

        std::uint16_t &churn = addr_churn[shape_key];
        if (churn < 0xFFFFu) ++churn;
        if (addr_churn.size() > 256u) addr_churn.clear();

        CachedCtrTex *reuse_dyn = nullptr;
        if (churn >= 2u) {
            auto dit = dynamic_textures.find(dyn_key_active);
            if (dit != dynamic_textures.end() && dit->second.valid &&
                dit->second.hw_w == hw_w && dit->second.hw_h == hw_h &&
                dit->second.tex.fmt == ctr_fmt && dit->second.last_upload_frame != prof_frames) {
                reuse_dyn = &dit->second;
            }
        }

        CachedCtrTex local_entry;
        CachedCtrTex *entry_ptr = reuse_dyn != nullptr ? reuse_dyn : &local_entry;
        bool on_vram = false;
        if (reuse_dyn != nullptr) {
            on_vram = reuse_dyn->on_vram;
            entry_ptr->last_used = serial;
            entry_ptr->content_key = key;
            entry_ptr->last_upload_frame = prof_frames;
        } else {
            evict_textures_if_needed(tex_bytes);

            local_entry.content_key = key;
            local_entry.last_upload_frame = prof_frames;
            local_entry.orig_w = orig_w;
            local_entry.orig_h = orig_h;
            local_entry.hw_w = hw_w;
            local_entry.hw_h = hw_h;
            local_entry.byte_size = tex_bytes;
            local_entry.last_used = serial;

            on_vram = vramSpaceFree() >= tex_bytes + kMinVramHeadroomBytes;
            bool ok = on_vram
                ? C3D_TexInitVRAM(&local_entry.tex, hw_w, hw_h, ctr_fmt)
                : C3D_TexInit(&local_entry.tex, hw_w, hw_h, ctr_fmt);
            while (!ok && on_vram && !textures.empty()) {
                // VRAM is split across two 3 MiB banks; evict oldest until a bank has a contiguous block.
                evict_oldest_texture();
                ok = C3D_TexInitVRAM(&local_entry.tex, hw_w, hw_h, ctr_fmt);
            }
            if (!ok && on_vram) {
                on_vram = false;
                ok = C3D_TexInit(&local_entry.tex, hw_w, hw_h, ctr_fmt);
            }
            if (!ok) {
                if (!logged_tex_fail) {
                    logged_tex_fail = true;
                    char msg[160];
                    std::snprintf(msg, sizeof(msg), "[3ds-gpu] TexInit failed (%ux%u psp_fmt=%d swiz=%u tcc=%u ctr_fmt=%d vram=%luK lin=%luK)",
                        orig_w, orig_h, static_cast<int>(tex.format), swiz, tcc, static_cast<int>(ctr_fmt),
                        static_cast<unsigned long>(vramSpaceFree() / 1024u),
                        static_cast<unsigned long>(linearSpaceFree() / 1024u));
                    ctr_host_log(msg);
                }
                return nullptr;
            }
            local_entry.on_vram = on_vram;
            local_entry.valid = true;
        }

        void *dst_raw = nullptr;
        bool staged_in_arena = false;
        const std::size_t aligned_bytes = (tex_bytes + 15u) & ~std::size_t{15u};
        if (!on_vram) {
            dst_raw = entry_ptr->tex.data;
        } else if (staging_arena != nullptr && aligned_bytes <= staging_cap) {
            if (in_frame && staging_used + aligned_bytes > staging_cap) {
                flush_batch();
                if (vbo != nullptr && vbo_used > 0u) {
                    GSPGPU_FlushDataCache(vbo + frame_slot * verts_per_frame, vbo_used * sizeof(CtrVertex));
                }
                C3D_FrameEnd(0);
                frame_slot = (frame_slot + 1u) % kFrameSlots;
                in_frame = false;
                ensure_frame();
            }
            if (staging_used + aligned_bytes <= staging_cap) {
                dst_raw = staging_arena + staging_used;
                staging_used += aligned_bytes;
                staged_in_arena = true;
            }
        } else {
            dst_raw = linearAlloc(tex_bytes);
            if (dst_raw == nullptr && in_frame && !pending_staging.empty()) {
                flush_batch();
                if (vbo != nullptr && vbo_used > 0u) {
                    GSPGPU_FlushDataCache(vbo + frame_slot * verts_per_frame, vbo_used * sizeof(CtrVertex));
                }
                C3D_FrameEnd(0);
                frame_slot = (frame_slot + 1u) % kFrameSlots;
                in_frame = false;
                ensure_frame();
                dst_raw = linearAlloc(tex_bytes);
            }
        }
        if (dst_raw == nullptr) {
            if (!logged_tex_fail) {
                logged_tex_fail = true;
                char msg[128];
                std::snprintf(msg, sizeof(msg), "[3ds-gpu] staging failed (%luK lin=%luK arena=%lu/%luK)",
                    static_cast<unsigned long>(tex_bytes / 1024u),
                    static_cast<unsigned long>(linearSpaceFree() / 1024u),
                    static_cast<unsigned long>(staging_used / 1024u),
                    static_cast<unsigned long>(staging_cap / 1024u));
                ctr_host_log(msg);
            }
            if (reuse_dyn == nullptr) C3D_TexDelete(&local_entry.tex);
            return nullptr;
        }

        const std::uint32_t tiles_x = hw_w >> 3u;
        const std::uint32_t tiles_y = hw_h >> 3u;
        const auto tile_pack = [&](const auto *src_base, auto pack_fn, auto *out_ptr) {
            constexpr std::array<std::pair<std::uint8_t, std::uint8_t>, 16u> kQuadOrder = {{
                {0u, 0u}, {2u, 0u}, {0u, 2u}, {2u, 2u},
                {4u, 0u}, {6u, 0u}, {4u, 2u}, {6u, 2u},
                {0u, 4u}, {2u, 4u}, {0u, 6u}, {2u, 6u},
                {4u, 4u}, {6u, 4u}, {4u, 6u}, {6u, 6u},
            }};
            for (std::uint32_t ty = 0; ty < tiles_y; ++ty) {
                const std::uint32_t ry_min = hw_h - 8u - (ty << 3u);
                if (ry_min > orig_h) {
                    std::memset(out_ptr, 0, static_cast<std::size_t>(tiles_x) * 64u * sizeof(*out_ptr));
                    out_ptr += static_cast<std::size_t>(tiles_x) * 64u;
                    continue;
                }
                decltype(src_base) row_ptrs[8];
                for (std::uint32_t ly = 0; ly < 8u; ++ly) {
                    const std::uint32_t ry = hw_h - 1u - ((ty << 3u) + ly);
                    const std::uint32_t psp_y = (ry < orig_h) ? ry : (orig_h - 1u);
                    row_ptrs[ly] = src_base + static_cast<std::size_t>(psp_y) * src_stride;
                }
                for (std::uint32_t tx = 0; tx < tiles_x; ++tx) {
                    const std::uint32_t x0 = tx << 3u;
                    if (x0 > orig_w) {
                        std::memset(out_ptr, 0, 64u * sizeof(*out_ptr));
                        out_ptr += 64u;
                    } else if (x0 + 8u <= orig_w) {
                        for (const auto [qx, qy] : kQuadOrder) {
                            const auto *r0 = row_ptrs[qy] + x0 + qx;
                            const auto *r1 = row_ptrs[qy + 1u] + x0 + qx;
                            out_ptr[0] = pack_fn(r0[0]);
                            out_ptr[1] = pack_fn(r0[1]);
                            out_ptr[2] = pack_fn(r1[0]);
                            out_ptr[3] = pack_fn(r1[1]);
                            out_ptr += 4u;
                        }
                    } else {
                        for (std::uint32_t m = 0; m < 64u; ++m) {
                            const auto [lx, ly] = kMortonInv[m];
                            const std::uint32_t sx = (x0 + lx < orig_w) ? (x0 + lx) : (orig_w - 1u);
                            *out_ptr++ = pack_fn(row_ptrs[ly][sx]);
                        }
                    }
                }
            }
        };

        if (direct_src16 != nullptr) {
            if (ctr_fmt == GPU_RGB565) {
                tile_pack(direct_src16, conv_psp16_565, static_cast<std::uint16_t *>(dst_raw));
            } else if (ctr_fmt == GPU_RGBA5551) {
                tile_pack(direct_src16, conv_psp16_5551, static_cast<std::uint16_t *>(dst_raw));
            } else {
                tile_pack(direct_src16, conv_psp16_4444, static_cast<std::uint16_t *>(dst_raw));
            }
        } else {
            const std::uint32_t *src_pixels = direct_src32 != nullptr ? direct_src32 : raw_rgba.data();
            if (ctr_fmt == GPU_RGB565) {
                tile_pack(src_pixels, pack_ctr_565, static_cast<std::uint16_t *>(dst_raw));
            } else if (ctr_fmt == GPU_RGBA5551) {
                tile_pack(src_pixels, pack_ctr_5551, static_cast<std::uint16_t *>(dst_raw));
            } else if (ctr_fmt == GPU_RGBA4) {
                tile_pack(src_pixels, pack_ctr_4444, static_cast<std::uint16_t *>(dst_raw));
            } else {
                tile_pack(src_pixels, [](std::uint32_t px) noexcept { return __builtin_bswap32(px); },
                    static_cast<std::uint32_t *>(dst_raw));
            }
        }

        if (on_vram) {
            GSPGPU_FlushDataCache(dst_raw, static_cast<u32>(tex_bytes));
            C3D_TexUpload(&entry_ptr->tex, dst_raw);
            if (!staged_in_arena) {
                if (in_frame) {
                    pending_staging.push_back(dst_raw);
                } else {
                    linearFree(dst_raw);
                }
            }
        } else {
            GSPGPU_FlushDataCache(entry_ptr->tex.data, static_cast<u32>(tex_bytes));
        }
        C3D_TexFlush(&entry_ptr->tex);
        if (raw_rgba.capacity() > 65536u) std::vector<std::uint32_t>().swap(raw_rgba);
        if (prof_enabled) prof_morton_ticks += (svcGetSystemTick() - t3);

        CachedCtrTex *inserted = nullptr;
        if (reuse_dyn != nullptr) {
            inserted = reuse_dyn;
        } else if (churn >= 2u && dynamic_textures.size() < 32u) {
            auto old_it = dynamic_textures.find(dyn_key_active);
            if (old_it != dynamic_textures.end()) {
                // Pending batched draws may still reference the texture about to be replaced.
                if (st_tex == &old_it->second) {
                    flush_batch();
                    st_tex = nullptr;
                    state_valid = false;
                }
                if (old_it->second.byte_size <= total_tex_bytes) total_tex_bytes -= old_it->second.byte_size;
                if (old_it->second.valid) C3D_TexDelete(&old_it->second.tex);
                old_it->second = local_entry;
                inserted = &old_it->second;
            } else {
                inserted = &dynamic_textures.emplace(dyn_key_active, local_entry).first->second;
            }
            total_tex_bytes += tex_bytes;
        } else {
            total_tex_bytes += tex_bytes;
            inserted = &textures.emplace(key, local_entry).first->second;
        }
        frame_tex_memo[memo_slot].cached = inserted;
        return inserted;
    }

    CtrVertex *reserve_vbo(std::uint32_t count, std::uint32_t &out_base) {
        if (count == 0u || vbo == nullptr) return nullptr;
        if (vbo_used + count > verts_per_frame) {
            flush_batch();
            GSPGPU_FlushDataCache(vbo + frame_slot * verts_per_frame, vbo_used * sizeof(CtrVertex));
            C3D_FrameEnd(0);
            frame_slot = (frame_slot + 1u) % kFrameSlots;
            in_frame = false;
            ensure_frame();
            if (count > verts_per_frame) return nullptr;
        }
        out_base = frame_slot * verts_per_frame + vbo_used;
        vbo_used += count;
        return vbo + out_base;
    }

    // Splits the frame *before* any GPU state is emitted, so a split can never drop the state of the draw
    // that triggered it (setup_pipeline_state() invalidates the cached state on the new frame).
    void ensure_vbo_room(std::uint32_t count) {
        if (vbo == nullptr || count == 0u || count > verts_per_frame) return;
        if (vbo_used + count <= verts_per_frame) return;
        flush_batch();
        if (vbo_used > 0u) {
            GSPGPU_FlushDataCache(vbo + frame_slot * verts_per_frame, vbo_used * sizeof(CtrVertex));
        }
        C3D_FrameEnd(0);
        frame_slot = (frame_slot + 1u) % kFrameSlots;
        in_frame = false;
        ensure_frame();
    }

    void submit_vbo(GPU_Primitive_t prim, std::uint32_t base, std::uint32_t count) {
        if (prim == GPU_TRIANGLES) {
            if (batch_count == 0u) {
                batch_start = base;
                batch_count = count;
            } else if (batch_start + batch_count == base) {
                batch_count += count;
            } else {
                flush_batch();
                batch_start = base;
                batch_count = count;
            }
        } else {
            flush_batch();
            C3D_DrawArrays(prim, static_cast<int>(base), static_cast<int>(count));
        }
    }
};

CtrGpuBackend *g_ctr_backend = nullptr;

CtrGpuBackend::~CtrGpuBackend() {
    shutdown();
}

bool CtrGpuBackend::active() const noexcept {
    return impl_ != nullptr && impl_->initialized;
}

bool CtrGpuBackend::initialize() {
    shutdown();
    auto *impl = new Impl();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE) && !C3D_Init(0x20000u)) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "[3ds-gpu] C3D_Init failed (lin_free=%luK)",
            static_cast<unsigned long>(linearSpaceFree() / 1024u));
        ctr_host_log(msg);
        delete impl;
        return false;
    }
    bool target_rgba8 = true;
    impl->target = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH16);
    if (impl->target == nullptr) {
        target_rgba8 = false;
        impl->target = C3D_RenderTargetCreate(240, 400, GPU_RB_RGB565, GPU_RB_DEPTH16);
    }
    if (impl->target == nullptr) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "[3ds-gpu] RenderTarget failed (vram_free=%luK)",
            static_cast<unsigned long>(vramSpaceFree() / 1024u));
        ctr_host_log(msg);
        C3D_Fini();
        delete impl;
        return false;
    }
    C3D_RenderTargetSetOutput(impl->target, GFX_TOP, GFX_LEFT, display_transfer_flags(target_rgba8));

    if (p2_3ds_vshader_shbin_size > sizeof(impl->shbin_buf)) {
        ctr_host_log("[3ds-gpu] vshader buffer too small");
        C3D_RenderTargetDelete(impl->target);
        C3D_Fini();
        delete impl;
        return false;
    }
    std::memcpy(impl->shbin_buf.data(), p2_3ds_vshader_shbin, p2_3ds_vshader_shbin_size);
    impl->dvlb = DVLB_ParseFile(impl->shbin_buf.data(), static_cast<u32>(p2_3ds_vshader_shbin_size));
    if (impl->dvlb == nullptr) {
        ctr_host_log("[3ds-gpu] DVLB_ParseFile failed");
        C3D_RenderTargetDelete(impl->target);
        C3D_Fini();
        delete impl;
        return false;
    }
    shaderProgramInit(&impl->program);
    shaderProgramSetVsh(&impl->program, &impl->dvlb->DVLE[0]);
    impl->uLoc_projection = shaderInstanceGetUniformLocation(impl->program.vertexShader, "projection");
    impl->uLoc_uv_scale_off = shaderInstanceGetUniformLocation(impl->program.vertexShader, "uvScaleOff");

    for (std::uint32_t cap : std::array<std::uint32_t, 3>{kVertsPerFrame, 4096u, 2048u}) {
        impl->vbo = static_cast<CtrVertex *>(linearAlloc(sizeof(CtrVertex) * cap * kFrameSlots));
        if (impl->vbo != nullptr) {
            impl->verts_per_frame = cap;
            break;
        }
    }
    if (impl->vbo == nullptr) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "[3ds-gpu] VBO linearAlloc failed (lin_free=%luK)",
            static_cast<unsigned long>(linearSpaceFree() / 1024u));
        ctr_host_log(msg);
        shaderProgramFree(&impl->program);
        DVLB_Free(impl->dvlb);
        C3D_RenderTargetDelete(impl->target);
        C3D_Fini();
        delete impl;
        return false;
    }

    // On Old 3DS the linear heap is only ~3.1 MiB (framebuffers, command buffer, VBO and audio already use most
    // of it): never let the staging arena take more than half of what is left.
    const std::size_t lin_budget = static_cast<std::size_t>(linearSpaceFree()) / 2u;
    for (std::size_t cap : std::array<std::size_t, 4>{1024u * 1024u, 768u * 1024u, 512u * 1024u, 256u * 1024u}) {
        if (cap > lin_budget && cap != 256u * 1024u) continue;
        impl->staging_arena = static_cast<std::uint8_t *>(linearAlloc(cap));
        if (impl->staging_arena != nullptr) {
            impl->staging_cap = cap;
            break;
        }
    }

    if (C3D_TexInitVRAM(&impl->white_tex, 8, 8, GPU_RGBA8)) {
        if (auto *st = static_cast<std::uint32_t *>(linearAlloc(64u * 4u))) {
            impl->white_tex_valid = true;
            std::fill_n(st, 64u, 0xFFFFFFFFu);
            GSPGPU_FlushDataCache(st, 64u * 4u);
            C3D_TexUpload(&impl->white_tex, st);
            C3D_TexFlush(&impl->white_tex);
            linearFree(st);
        } else {
            C3D_TexDelete(&impl->white_tex);
        }
    }

    Mtx_OrthoTilt(&impl->ortho, 0.0f, 480.0f, 272.0f, 0.0f, 0.0f, 65535.0f, true);
    impl->ortho.r[2].x = 0.0f;
    impl->ortho.r[2].y = 0.0f;
    impl->ortho.r[2].z = -1.0f / 65535.0f;
    impl->ortho.r[2].w = 0.0f;

    C3D_FrameBegin(0);
    C3D_RenderTargetClear(impl->target, C3D_CLEAR_ALL, 0x000000FFu, 0u);
    C3D_FrameEnd(0);

    if (std::FILE *t = std::fopen("sdmc:/3ds/p2is/verify_on", "rb")) {
        std::fclose(t);
        impl->prof_enabled = true;
    }
    impl->initialized = true;
    impl_ = impl;
    g_ctr_backend = this;
    return true;
}

void CtrGpuBackend::shutdown() {
    if (impl_ == nullptr) return;
    if (g_ctr_backend == this) g_ctr_backend = nullptr;
    if (impl_->in_frame) {
        if (impl_->vbo != nullptr && impl_->vbo_used > 0u) {
            GSPGPU_FlushDataCache(impl_->vbo + impl_->frame_slot * impl_->verts_per_frame,
                impl_->vbo_used * sizeof(CtrVertex));
        }
        C3D_FrameEnd(0);
        impl_->in_frame = false;
    }
    for (auto &[k, t] : impl_->textures) {
        (void)k;
        if (t.valid) C3D_TexDelete(&t.tex);
    }
    impl_->textures.clear();
    for (auto &[k, t] : impl_->dynamic_textures) {
        (void)k;
        if (t.valid) C3D_TexDelete(&t.tex);
    }
    impl_->dynamic_textures.clear();
    if (impl_->white_tex_valid) C3D_TexDelete(&impl_->white_tex);
    if (impl_->mpeg_cached_tex.valid) C3D_TexDelete(&impl_->mpeg_cached_tex.tex);
    if (impl_->mpeg_stage != nullptr) {
        linearFree(impl_->mpeg_stage);
        impl_->mpeg_stage = nullptr;
    }
    impl_->free_pending_staging();
    if (impl_->staging_arena != nullptr) {
        linearFree(impl_->staging_arena);
        impl_->staging_arena = nullptr;
    }
    if (impl_->vbo != nullptr) linearFree(impl_->vbo);
    shaderProgramFree(&impl_->program);
    if (impl_->dvlb != nullptr) DVLB_Free(impl_->dvlb);
    if (impl_->target != nullptr) C3D_RenderTargetDelete(impl_->target);
    if (impl_->initialized) C3D_Fini();
    delete impl_;
    impl_ = nullptr;
}

void CtrGpuBackend::apply_transfer(psprecomp::GuestMemory &memory, const gpu::BlockTransfer &transfer) {
    if (impl_ != nullptr && !impl_->is_display_target(transfer.destination & 0x1FFFFFFFu)) {
        ++impl_->memo_gen;
        if (impl_->mpeg_vram_addr != 0u &&
            (transfer.destination & 0x0FFFFFFFu) == impl_->mpeg_vram_addr) {
            impl_->mpeg_vram_addr = 0u;
        }
    }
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

void CtrGpuBackend::apply_draw(psprecomp::GuestMemory &memory, const gpu::DrawCall &call) {
    if (impl_ == nullptr || !impl_->initialized || call.vertices.empty() || call.target.color_address == 0u) return;
    if (!impl_->is_display_target(call.target.color_address)) {
        ++impl_->prof_skipped_target;
        impl_->last_skipped_addr = call.target.color_address;
        return;
    }
    const u64 td0 = impl_->prof_enabled ? svcGetSystemTick() : 0u;
    ++impl_->prof_draws;

    impl_->ensure_frame();

    // Deduplicate identical consecutive full-screen/rect clears on the same target.
    if (call.clear_mode && call.primitive == gpu::PrimitiveType::Sprites && call.vertices.size() == 2u) {
        const auto &v0 = call.vertices[0];
        const auto &v1 = call.vertices[1];
        if (impl_->has_clear_cache && impl_->last_clear_fb == call.target.color_address &&
            impl_->last_clear_flags == call.clear_flags && impl_->last_clear_color == v1.color &&
            impl_->last_clear_x0 == v0.position[0] && impl_->last_clear_y0 == v0.position[1] &&
            impl_->last_clear_x1 == v1.position[0] && impl_->last_clear_y1 == v1.position[1]) {
            return;
        }
        impl_->has_clear_cache = true;
        impl_->last_clear_fb = call.target.color_address;
        impl_->last_clear_flags = call.clear_flags;
        impl_->last_clear_color = v1.color;
        impl_->last_clear_x0 = v0.position[0];
        impl_->last_clear_y0 = v0.position[1];
        impl_->last_clear_x1 = v1.position[0];
        impl_->last_clear_y1 = v1.position[1];
    } else {
        impl_->has_clear_cache = false;
    }

    // Scissor setup.
    const std::uint32_t sx1 = call.viewport.scissor_x1;
    const std::uint32_t sy1 = call.viewport.scissor_y1;
    const std::uint32_t sx2 = std::min<std::uint32_t>(call.viewport.scissor_x2, 479u);
    const std::uint32_t sy2 = std::min<std::uint32_t>(call.viewport.scissor_y2, 271u);
    if (sx2 < sx1 || sy2 < sy1) return;

    const CachedCtrTex *tex = (!call.clear_mode && call.texture.enabled) ? impl_->fetch_texture(memory, call.texture) : nullptr;
    {
        const std::size_t n = call.indices.empty() ? call.vertices.size() : call.indices.size();
        std::size_t need = 0u;
        switch (call.primitive) {
        case gpu::PrimitiveType::Triangles: need = (n / 3u) * 3u; break;
        case gpu::PrimitiveType::TriangleStrip:
        case gpu::PrimitiveType::TriangleFan: need = (n >= 3u && n <= 18u) ? (n - 2u) * 3u : n; break;
        case gpu::PrimitiveType::Sprites:
        case gpu::PrimitiveType::Lines: need = (n / 2u) * 6u; break;
        case gpu::PrimitiveType::LineStrip: need = n >= 2u ? (n - 1u) * 6u : 0u; break;
        default: break;
        }
        impl_->ensure_vbo_room(static_cast<std::uint32_t>(need));
    }
    const std::uint8_t want_mag = (tex != nullptr && call.texture.mag_filter) ? 1u : 0u;
    const std::uint8_t want_min = (tex != nullptr && (call.texture.min_filter & 1u)) ? 1u : 0u;
    const std::uint8_t want_ws = (tex != nullptr && (call.texture.wrap_s == 1u || tex->orig_w != tex->hw_w)) ? 1u : 0u;
    const std::uint8_t want_wt = (tex != nullptr && (call.texture.wrap_t == 1u || tex->orig_h != tex->hw_h)) ? 1u : 0u;

    float want_su = 1.0f, want_sv = 1.0f, want_ou = 0.0f, want_ov = 0.0f;
    if (call.through && tex != nullptr) {
        want_su = 1.0f / static_cast<float>(tex->hw_w);
        want_sv = 1.0f / static_cast<float>(tex->hw_h);
    } else if (!call.through) {
        const float rx = (tex != nullptr && tex->orig_w != tex->hw_w)
            ? (static_cast<float>(tex->orig_w) / static_cast<float>(tex->hw_w)) : 1.0f;
        const float ry = (tex != nullptr && tex->orig_h != tex->hw_h)
            ? (static_cast<float>(tex->orig_h) / static_cast<float>(tex->hw_h)) : 1.0f;
        want_su = call.texture.scale_u * rx;
        want_sv = call.texture.scale_v * ry;
        want_ou = call.texture.offset_u * rx;
        want_ov = call.texture.offset_v * ry;
    }

    const std::uint8_t want_tfn = static_cast<std::uint8_t>(call.texture.function);
    const std::uint8_t want_tcc = call.texture.alpha_from_texture ? 1u : 0u;
    const int want_aref = static_cast<int>(call.alpha_test.reference & call.alpha_test.mask);
    const std::uint32_t want_bfix = (!call.clear_mode && call.blend.enabled &&
        (call.blend.source_factor == 10u || call.blend.destination_factor == 10u))
        ? ((call.blend.source_factor == 10u) ? call.blend.fixed_source : call.blend.fixed_destination)
        : 0u;

    const bool vp_same = !call.through && impl_->mtx_cache_valid &&
        impl_->last_vp_xs == call.viewport.x_scale && impl_->last_vp_xo == call.viewport.x_offset - call.viewport.offset_x &&
        impl_->last_vp_ys == call.viewport.y_scale && impl_->last_vp_yo == call.viewport.y_offset - call.viewport.offset_y &&
        impl_->last_vp_zs == call.viewport.z_scale && impl_->last_vp_zo == call.viewport.z_offset;
    const bool pv_same = !call.through && impl_->mtx_cache_valid &&
        impl_->last_proj == call.projection && impl_->last_view == call.view;
    const bool world_same = !call.through && impl_->mtx_cache_valid && impl_->last_world == call.world;
    const bool proj3d_same = vp_same && pv_same && world_same;

    const bool scissor_changed = !impl_->state_valid ||
        impl_->st_sx1 != sx1 || impl_->st_sy1 != sy1 || impl_->st_sx2 != sx2 || impl_->st_sy2 != sy2;
    const bool mtx_changed = !impl_->state_valid ||
        (call.through != impl_->st_through) ||
        (!call.through && (!proj3d_same || impl_->st_cull_en != call.culling_enabled || impl_->st_cull_cw != call.cull_clockwise));
    const bool tex_changed = !impl_->state_valid || impl_->st_tex != tex ||
        (tex != nullptr && (impl_->st_mag != want_mag || impl_->st_min != want_min ||
            impl_->st_ws != want_ws || impl_->st_wt != want_wt));
    const bool uv_changed = !impl_->state_valid || impl_->st_su != want_su || impl_->st_sv != want_sv ||
        impl_->st_ou != want_ou || impl_->st_ov != want_ov;
    const bool env_changed = !impl_->state_valid || impl_->st_clear != call.clear_mode ||
        (impl_->st_tex == nullptr) != (tex == nullptr) ||
        (!call.clear_mode && tex != nullptr && (impl_->st_tfn != want_tfn || impl_->st_tcc != want_tcc));
    const bool frag_changed = !impl_->state_valid || impl_->st_clear != call.clear_mode ||
        (call.clear_mode ? (impl_->st_clear_flags != call.clear_flags)
            : (impl_->st_dtest != call.depth.test_enabled || impl_->st_dwrite != call.depth.write_enabled ||
               impl_->st_dfunc != call.depth.function || impl_->st_atest != call.alpha_test.enabled ||
               impl_->st_afunc != call.alpha_test.function || impl_->st_aref != want_aref ||
               impl_->st_blend != call.blend.enabled ||
               (call.blend.enabled && (impl_->st_beq != call.blend.equation ||
                   impl_->st_bs != call.blend.source_factor || impl_->st_bd != call.blend.destination_factor ||
                   impl_->st_bfix != want_bfix))));

    if (scissor_changed || mtx_changed || tex_changed || uv_changed || env_changed || frag_changed) {
        impl_->flush_batch();
    }

    if (scissor_changed) {
        if (sx1 == 0u && sy1 == 0u && sx2 >= 479u && sy2 >= 271u) {
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        } else {
            const u32 left = static_cast<u32>(std::clamp<int>(static_cast<int>(std::floor((272.0f - (sy2 + 1u)) * 240.0f / 272.0f)), 0, 240));
            const u32 right = static_cast<u32>(std::clamp<int>(static_cast<int>(std::ceil((272.0f - sy1) * 240.0f / 272.0f)), 0, 240));
            const u32 top = static_cast<u32>(std::clamp<int>(static_cast<int>(std::floor(sx1 * 400.0f / 480.0f)), 0, 400));
            const u32 bot = static_cast<u32>(std::clamp<int>(static_cast<int>(std::ceil((sx2 + 1u) * 400.0f / 480.0f)), 0, 400));
            C3D_SetScissor(GPU_SCISSOR_NORMAL, left, top, right, bot);
        }
        impl_->st_sx1 = sx1; impl_->st_sy1 = sy1; impl_->st_sx2 = sx2; impl_->st_sy2 = sy2;
    }

    auto mul4 = [](const std::array<float, 16> &a, const std::array<float, 16> &b) {
        std::array<float, 16> out{};
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                out[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0] + a[1 * 4 + r] * b[c * 4 + 1] +
                    a[2 * 4 + r] * b[c * 4 + 2] + a[3 * 4 + r] * b[c * 4 + 3];
            }
        }
        return out;
    };

    if (mtx_changed) {
        if (call.through) {
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, impl_->uLoc_projection, &impl_->ortho);
            C3D_CullFace(GPU_CULL_NONE);
        } else {
            if (!vp_same) {
                impl_->last_vp_xs = call.viewport.x_scale;
                impl_->last_vp_xo = call.viewport.x_offset - call.viewport.offset_x;
                impl_->last_vp_ys = call.viewport.y_scale;
                impl_->last_vp_yo = call.viewport.y_offset - call.viewport.offset_y;
                impl_->last_vp_zs = call.viewport.z_scale;
                impl_->last_vp_zo = call.viewport.z_offset;
                C3D_Mtx vp_mtx{};
                vp_mtx.r[0] = FVec4_New(impl_->last_vp_xs, 0.0f, 0.0f, impl_->last_vp_xo);
                vp_mtx.r[1] = FVec4_New(0.0f, impl_->last_vp_ys, 0.0f, impl_->last_vp_yo);
                vp_mtx.r[2] = FVec4_New(0.0f, 0.0f, impl_->last_vp_zs, impl_->last_vp_zo);
                vp_mtx.r[3] = FVec4_New(0.0f, 0.0f, 0.0f, 1.0f);
                C3D_Mtx vp_ortho_mtx{};
                Mtx_Multiply(&vp_ortho_mtx, &impl_->ortho, &vp_mtx);
                for (int r = 0; r < 4; ++r) {
                    impl_->cached_vp_ortho[0 * 4 + r] = vp_ortho_mtx.r[r].x;
                    impl_->cached_vp_ortho[1 * 4 + r] = vp_ortho_mtx.r[r].y;
                    impl_->cached_vp_ortho[2 * 4 + r] = vp_ortho_mtx.r[r].z;
                    impl_->cached_vp_ortho[3 * 4 + r] = vp_ortho_mtx.r[r].w;
                }
            }
            if (!pv_same) {
                impl_->last_proj = call.projection;
                impl_->last_view = call.view;
                impl_->cached_pv = mul4(call.projection, call.view);
            }
            if (!proj3d_same) {
                impl_->last_world = call.world;
                const std::array<float, 16> mvp = mul4(impl_->cached_pv, call.world);
                const std::array<float, 16> clip = mul4(impl_->cached_vp_ortho, mvp);
                for (int r = 0; r < 4; ++r) {
                    impl_->cached_combined.r[r] = FVec4_New(
                        clip[0 * 4 + r], clip[1 * 4 + r], clip[2 * 4 + r], clip[3 * 4 + r]);
                }
                impl_->mtx_cache_valid = true;
            }
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, impl_->uLoc_projection, &impl_->cached_combined);
            if (call.culling_enabled) {
                C3D_CullFace(call.cull_clockwise ? GPU_CULL_FRONT_CCW : GPU_CULL_BACK_CCW);
            } else {
                C3D_CullFace(GPU_CULL_NONE);
            }
        }
        impl_->st_through = call.through;
        impl_->st_cull_en = call.culling_enabled;
        impl_->st_cull_cw = call.cull_clockwise;
    }

    if (tex_changed) {
        if (tex != nullptr && tex->valid) {
            CachedCtrTex *mtex = const_cast<CachedCtrTex *>(tex);
            if (mtex->mag != want_mag || mtex->min != want_min) {
                C3D_TexSetFilter(&mtex->tex,
                    want_mag ? GPU_LINEAR : GPU_NEAREST,
                    want_min ? GPU_LINEAR : GPU_NEAREST);
                mtex->mag = want_mag;
                mtex->min = want_min;
            }
            if (mtex->ws != want_ws || mtex->wt != want_wt) {
                C3D_TexSetWrap(&mtex->tex,
                    want_ws ? GPU_CLAMP_TO_EDGE : GPU_REPEAT,
                    want_wt ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
                mtex->ws = want_ws;
                mtex->wt = want_wt;
            }
            C3D_TexBind(0, &mtex->tex);
        } else if (impl_->white_tex_valid) {
            C3D_TexBind(0, &impl_->white_tex);
        }
        impl_->st_tex = tex;
        impl_->st_mag = want_mag; impl_->st_min = want_min;
        impl_->st_ws = want_ws; impl_->st_wt = want_wt;
    }

    if (uv_changed) {
        C3D_FVUnifSet(GPU_VERTEX_SHADER, impl_->uLoc_uv_scale_off, want_su, want_sv, want_ou, want_ov);
        impl_->st_su = want_su; impl_->st_sv = want_sv; impl_->st_ou = want_ou; impl_->st_ov = want_ov;
    }

    if (env_changed) {
        C3D_TexEnv *env = C3D_GetTexEnv(0);
        C3D_TexEnvInit(env);
        std::uint8_t stages = 1u;
        if (call.clear_mode || tex == nullptr) {
            C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
            C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
        } else {
            const bool tcc = call.texture.alpha_from_texture;
            switch (call.texture.function) {
            case 1u:
                if (tcc) {
                    C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_TEXTURE0);
                    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
                    C3D_TexEnvFunc(env, C3D_RGB, GPU_INTERPOLATE);
                } else {
                    C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
                }
                C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
                break;
            case 2u: {
                // PSP GE BLEND: out.rgb = primary.rgb * (1 - tex0.rgb) + tex0.rgb
                C3D_TexEnvSrc(env, C3D_RGB, GPU_PRIMARY_COLOR, GPU_TEXTURE0, GPU_PRIMARY_COLOR);
                C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR);
                C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
                if (tcc) {
                    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
                } else {
                    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
                }
                C3D_TexEnv *env1 = C3D_GetTexEnv(1);
                C3D_TexEnvInit(env1);
                C3D_TexEnvSrc(env1, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE0, GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env1, C3D_RGB, GPU_ADD);
                C3D_TexEnvSrc(env1, C3D_Alpha, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PREVIOUS);
                C3D_TexEnvFunc(env1, C3D_Alpha, GPU_REPLACE);
                stages = 2u;
                break;
            }
            case 3u:
                C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
                C3D_TexEnvSrc(env, C3D_Alpha, tcc ? GPU_TEXTURE0 : GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
                break;
            case 4u:
                // PSP GE ADD: rgb = primary.rgb + tex.rgb, alpha = primary.a (* tex.a when TCC).
                C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env, C3D_RGB, GPU_ADD);
                if (tcc) {
                    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
                } else {
                    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
                }
                break;
            case 0u:
            default:
                C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
                if (tcc) {
                    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
                } else {
                    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
                    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
                }
                break;
            }
        }
        if (stages == 1u && impl_->st_tev_stages != 1u) {
            C3D_TexEnvInit(C3D_GetTexEnv(1));
        }
        impl_->st_tev_stages = stages;
        impl_->st_tfn = want_tfn;
        impl_->st_tcc = want_tcc;
    }

    if (frag_changed) {
        if (call.clear_mode) {
            const u32 mask =
                (((call.clear_flags & 1u) != 0u) ? (GPU_WRITE_RED | GPU_WRITE_GREEN | GPU_WRITE_BLUE) : 0u) |
                (((call.clear_flags & 2u) != 0u) ? GPU_WRITE_ALPHA : 0u) |
                (((call.clear_flags & 4u) != 0u) ? GPU_WRITE_DEPTH : 0u);
            C3D_DepthTest(true, GPU_ALWAYS, static_cast<GPU_WRITEMASK>(mask));
            C3D_AlphaTest(false, GPU_ALWAYS, 0);
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        } else {
            const u32 mask = GPU_WRITE_COLOR | (call.depth.write_enabled ? GPU_WRITE_DEPTH : 0u);
            C3D_DepthTest(call.depth.test_enabled, map_test_func(call.depth.function), static_cast<GPU_WRITEMASK>(mask));
            C3D_AlphaTest(call.alpha_test.enabled, map_test_func(call.alpha_test.function), want_aref);
            if (call.blend.enabled) {
                if (call.blend.source_factor == 10u || call.blend.destination_factor == 10u) {
                    C3D_BlendingColor(want_bfix | 0xFF000000u);
                }
                C3D_AlphaBlend(map_blend_eq(call.blend.equation), GPU_BLEND_ADD,
                    map_blend_factor(call.blend.source_factor, true),
                    map_blend_factor(call.blend.destination_factor, false),
                    GPU_ZERO, GPU_ONE);
            } else {
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
            }
        }
        impl_->st_clear = call.clear_mode;
        impl_->st_clear_flags = call.clear_flags;
        impl_->st_dtest = call.depth.test_enabled;
        impl_->st_dwrite = call.depth.write_enabled;
        impl_->st_dfunc = static_cast<std::uint8_t>(call.depth.function);
        impl_->st_atest = call.alpha_test.enabled;
        impl_->st_afunc = static_cast<std::uint8_t>(call.alpha_test.function);
        impl_->st_aref = want_aref;
        impl_->st_blend = call.blend.enabled;
        impl_->st_beq = static_cast<std::uint8_t>(call.blend.equation);
        impl_->st_bs = static_cast<std::uint8_t>(call.blend.source_factor);
        impl_->st_bd = static_cast<std::uint8_t>(call.blend.destination_factor);
        impl_->st_bfix = want_bfix;
    }
    impl_->state_valid = true;

    const bool use_vtx_col = (call.has_vertex_color || call.clear_mode);
    const std::size_t count = call.indices.empty() ? call.vertices.size() : call.indices.size();
    const bool indexed = !call.indices.empty();
    const auto *const idx_data = call.indices.data();
    const gpu::Vertex *const vtx_data = call.vertices.data();
    const std::size_t vtx_last = call.vertices.size() - 1u;
    const std::uint32_t mat_col = call.material_color;
    const auto make_vert = [&](std::size_t idx) -> CtrVertex {
        const std::size_t vi = indexed ? static_cast<std::size_t>(idx_data[idx]) : idx;
        const gpu::Vertex &s = vtx_data[vi < vtx_last ? vi : vtx_last];
        const std::uint32_t col = use_vtx_col ? s.color : mat_col;
        return CtrVertex{s.position[0], s.position[1], s.position[2], s.texcoord[0], s.texcoord[1], col};
    };

    switch (call.primitive) {
    case gpu::PrimitiveType::Triangles: {
        const std::uint32_t tri_verts = static_cast<std::uint32_t>((count / 3u) * 3u);
        std::uint32_t base = 0u;
        if (CtrVertex *dst = impl_->reserve_vbo(tri_verts, base)) {
            for (std::uint32_t i = 0; i < tri_verts; ++i) {
                dst[i] = make_vert(i);
            }
            impl_->submit_vbo(GPU_TRIANGLES, base, tri_verts);
        }
        break;
    }
    case gpu::PrimitiveType::TriangleStrip: {
        if (count >= 3u && count <= 18u) {
            const std::uint32_t n_tris = static_cast<std::uint32_t>(count - 2u);
            const std::uint32_t out_verts = n_tris * 3u;
            std::uint32_t base = 0u;
            if (CtrVertex *dst = impl_->reserve_vbo(out_verts, base)) {
                CtrVertex v0 = make_vert(0u);
                CtrVertex v1 = make_vert(1u);
                for (std::uint32_t i = 0; i < n_tris; ++i) {
                    const CtrVertex v2 = make_vert(i + 2u);
                    if ((i & 1u) == 0u) {
                        dst[0] = v0; dst[1] = v1; dst[2] = v2;
                    } else {
                        dst[0] = v1; dst[1] = v0; dst[2] = v2;
                    }
                    dst += 3;
                    v0 = v1;
                    v1 = v2;
                }
                impl_->submit_vbo(GPU_TRIANGLES, base, out_verts);
            }
        } else {
            const std::uint32_t n_verts = static_cast<std::uint32_t>(count);
            std::uint32_t base = 0u;
            if (CtrVertex *dst = impl_->reserve_vbo(n_verts, base)) {
                for (std::uint32_t i = 0; i < n_verts; ++i) {
                    dst[i] = make_vert(i);
                }
                impl_->submit_vbo(GPU_TRIANGLE_STRIP, base, n_verts);
            }
        }
        break;
    }
    case gpu::PrimitiveType::TriangleFan: {
        if (count >= 3u && count <= 18u) {
            const std::uint32_t n_tris = static_cast<std::uint32_t>(count - 2u);
            const std::uint32_t out_verts = n_tris * 3u;
            std::uint32_t base = 0u;
            if (CtrVertex *dst = impl_->reserve_vbo(out_verts, base)) {
                const CtrVertex v0 = make_vert(0u);
                CtrVertex prev = make_vert(1u);
                for (std::uint32_t i = 0; i < n_tris; ++i) {
                    const CtrVertex cur = make_vert(i + 2u);
                    dst[0] = v0; dst[1] = prev; dst[2] = cur;
                    dst += 3;
                    prev = cur;
                }
                impl_->submit_vbo(GPU_TRIANGLES, base, out_verts);
            }
        } else {
            const std::uint32_t n_verts = static_cast<std::uint32_t>(count);
            std::uint32_t base = 0u;
            if (CtrVertex *dst = impl_->reserve_vbo(n_verts, base)) {
                for (std::uint32_t i = 0; i < n_verts; ++i) {
                    dst[i] = make_vert(i);
                }
                impl_->submit_vbo(GPU_TRIANGLE_FAN, base, n_verts);
            }
        }
        break;
    }
    case gpu::PrimitiveType::Sprites: {
        const std::uint32_t num_quads = static_cast<std::uint32_t>(count / 2u);
        const std::uint32_t total_verts = num_quads * 6u;
        std::uint32_t base = 0u;
        if (CtrVertex *dst = impl_->reserve_vbo(total_verts, base)) {
            for (std::size_t i = 0; i + 1u < count; i += 2u) {
                const CtrVertex a = make_vert(i);
                const CtrVertex b = make_vert(i + 1u);
                const CtrVertex tl{a.x, a.y, b.z, a.u, a.v, b.abgr};
                const CtrVertex tr{b.x, a.y, b.z, b.u, a.v, b.abgr};
                const CtrVertex bl{a.x, b.y, b.z, a.u, b.v, b.abgr};
                const CtrVertex br{b.x, b.y, b.z, b.u, b.v, b.abgr};
                dst[0] = tl; dst[1] = tr; dst[2] = bl;
                dst[3] = tr; dst[4] = br; dst[5] = bl;
                dst += 6;
            }
            impl_->submit_vbo(GPU_TRIANGLES, base, total_verts);
        }
        break;
    }
    case gpu::PrimitiveType::Lines:
    case gpu::PrimitiveType::LineStrip: {
        if (count < 2u) break;
        const std::size_t step = (call.primitive == gpu::PrimitiveType::Lines) ? 2u : 1u;
        const std::uint32_t num_segs = (call.primitive == gpu::PrimitiveType::Lines)
            ? static_cast<std::uint32_t>(count / 2u)
            : static_cast<std::uint32_t>(count - 1u);
        const std::uint32_t total_verts = num_segs * 6u;
        std::uint32_t base = 0u;
        if (CtrVertex *dst = impl_->reserve_vbo(total_verts, base)) {
            for (std::size_t i = 0; i + 1u < count; i += step) {
                const CtrVertex a = make_vert(i);
                const CtrVertex b = make_vert(i + 1u);
                const float dx = b.x - a.x;
                const float dy = b.y - a.y;
                const float len = std::sqrt(dx * dx + dy * dy);
                const float nx = len > 1e-4f ? (-dy / len) * 0.6f : 0.6f;
                const float ny = len > 1e-4f ? (dx / len) * 0.6f : 0.0f;
                const CtrVertex p0{a.x - nx, a.y - ny, a.z, a.u, a.v, a.abgr};
                const CtrVertex p1{a.x + nx, a.y + ny, a.z, a.u, a.v, a.abgr};
                const CtrVertex p2{b.x - nx, b.y - ny, b.z, b.u, b.v, b.abgr};
                const CtrVertex p3{b.x + nx, b.y + ny, b.z, b.u, b.v, b.abgr};
                dst[0] = p0; dst[1] = p1; dst[2] = p2;
                dst[3] = p1; dst[4] = p3; dst[5] = p2;
                dst += 6;
            }
            impl_->submit_vbo(GPU_TRIANGLES, base, total_verts);
        }
        break;
    }
    default:
        break;
    }
    if (impl_->prof_enabled) impl_->prof_draw_ticks += (svcGetSystemTick() - td0);
}

void CtrGpuBackend::present(std::uint32_t fb_addr) {
    if (impl_ == nullptr || !impl_->initialized) return;
    if (fb_addr != 0u && !impl_->is_display_target(fb_addr)) {
        // Track alternating display framebuffers if different from default 0x04000000 / 0x04088000.
        impl_->fb_addr_b = fb_addr;
    }
    const u64 tp0 = impl_->prof_enabled ? svcGetSystemTick() : 0u;
    ++impl_->memo_gen;
    // A new frame must never skip its first clear (colour and depth would be stale).
    impl_->has_clear_cache = false;
    if (impl_->in_frame) {
        impl_->flush_batch();
        if (impl_->vbo != nullptr && impl_->vbo_used > 0u) {
            GSPGPU_FlushDataCache(impl_->vbo + impl_->frame_slot * impl_->verts_per_frame,
                impl_->vbo_used * sizeof(CtrVertex));
        }
        C3D_FrameEnd(0);
        impl_->frame_slot = (impl_->frame_slot + 1u) % kFrameSlots;
        impl_->in_frame = false;
    }
    if (impl_->prof_enabled) impl_->prof_present_ticks += (svcGetSystemTick() - tp0);
#if defined(P2_3DS_PROFILE)
    constexpr std::uint32_t kProfLogFrames = UINT32_MAX;
#else
    constexpr std::uint32_t kProfLogFrames = 1800u;
#endif
    if ((++impl_->prof_frames % 60u) == 0u && impl_->prof_frames <= kProfLogFrames && impl_->prof_enabled) {
        constexpr double kTicksPerMs = 268111.856; // SYSCLOCK_ARM11 / 1000
        char buf[256];
        std::snprintf(buf, sizeof(buf),
            "[gpu-prof] f=%lu draws=%llu skip=%llu(0x%08lX) tex=%llu miss=%llu hash=%.1fms dec=%.1fms mort=%.1fms draw=%.1fms pres=%.1fms",
            static_cast<unsigned long>(impl_->prof_frames),
            static_cast<unsigned long long>(impl_->prof_draws),
            static_cast<unsigned long long>(impl_->prof_skipped_target),
            static_cast<unsigned long>(impl_->last_skipped_addr),
            static_cast<unsigned long long>(impl_->prof_tex_lookups),
            static_cast<unsigned long long>(impl_->prof_tex_misses),
            impl_->prof_hash_ticks / kTicksPerMs,
            impl_->prof_dec_ticks / kTicksPerMs,
            impl_->prof_morton_ticks / kTicksPerMs,
            impl_->prof_draw_ticks / kTicksPerMs,
            impl_->prof_present_ticks / kTicksPerMs);
        ctr_host_log(buf);
        impl_->prof_draws = 0u;
        impl_->prof_skipped_target = 0u;
        impl_->prof_tex_lookups = 0u;
        impl_->prof_tex_misses = 0u;
        impl_->prof_hash_ticks = 0u;
        impl_->prof_dec_ticks = 0u;
        impl_->prof_morton_ticks = 0u;
        impl_->prof_draw_ticks = 0u;
        impl_->prof_present_ticks = 0u;
    }
}

bool ctr_gpu_upload_mpeg_yuv(std::uint32_t vram_addr, int width, int height,
    const std::uint8_t *y, int y_stride, const std::uint8_t *u, const std::uint8_t *v, int uv_stride) {
    auto *impl = (g_ctr_backend != nullptr) ? g_ctr_backend->impl_ : nullptr;
    if (impl == nullptr || !impl->initialized || vram_addr == 0u ||
        y == nullptr || u == nullptr || v == nullptr ||
        width <= 0 || height <= 0 || width > 512 || height > 512 || (width & 7) != 0 || (height & 7) != 0) {
        return false;
    }

    auto &m = impl->mpeg_cached_tex;
    if (!m.valid) {
        constexpr std::size_t kMpegTexBytes = 512u * 512u * 2u;
        if (!C3D_TexInit(&m.tex, 512, 512, GPU_RGB565)) {
            return false;
        }
        std::memset(m.tex.data, 0, kMpegTexBytes);
        C3D_TexSetFilter(&m.tex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&m.tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        m.hw_w = 512u;
        m.hw_h = 512u;
        m.byte_size = kMpegTexBytes;
        m.on_vram = false;
        m.valid = true;
    }

    if (impl->in_frame && impl->st_tex == &m) {
        impl->flush_batch();
    }

    static constexpr auto kYTab = []() constexpr noexcept {
        std::array<int, 256u> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = 298 * (i - 16);
        return t;
    }();
    static constexpr auto kCrTab = []() constexpr noexcept {
        std::array<int, 256u> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = 409 * (i - 128) + 128;
        return t;
    }();
    static constexpr auto kCgUTab = []() constexpr noexcept {
        std::array<int, 256u> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = -100 * (i - 128) + 128;
        return t;
    }();
    static constexpr auto kCgVTab = []() constexpr noexcept {
        std::array<int, 256u> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = -208 * (i - 128);
        return t;
    }();
    static constexpr auto kCbTab = []() constexpr noexcept {
        std::array<int, 256u> t{};
        for (int i = 0; i < 256; ++i) t[static_cast<std::size_t>(i)] = 516 * (i - 128) + 128;
        return t;
    }();
    static constexpr auto kR5Lut = []() constexpr noexcept {
        std::array<std::uint16_t, 1024u> lut{};
        for (int i = 0; i < 1024; ++i) {
            const int c = std::clamp(i - 384, 0, 255);
            lut[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>((c & 0xF8) << 8);
        }
        return lut;
    }();
    static constexpr auto kG6Lut = []() constexpr noexcept {
        std::array<std::uint16_t, 1024u> lut{};
        for (int i = 0; i < 1024; ++i) {
            const int c = std::clamp(i - 384, 0, 255);
            lut[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>((c & 0xFC) << 3);
        }
        return lut;
    }();
    static constexpr auto kB5Lut = []() constexpr noexcept {
        std::array<std::uint16_t, 1024u> lut{};
        for (int i = 0; i < 1024; ++i) {
            const int c = std::clamp(i - 384, 0, 255);
            lut[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(c >> 3);
        }
        return lut;
    }();
    static constexpr std::array<std::pair<std::uint8_t, std::uint8_t>, 16u> kQuadOrder = {{
        {0u, 0u}, {2u, 0u}, {0u, 2u}, {2u, 2u},
        {4u, 0u}, {6u, 0u}, {4u, 2u}, {6u, 2u},
        {0u, 4u}, {2u, 4u}, {0u, 6u}, {2u, 6u},
        {4u, 4u}, {6u, 4u}, {4u, 6u}, {6u, 6u},
    }};

    std::uint16_t *const dst_base = m.on_vram ? impl->mpeg_stage : static_cast<std::uint16_t *>(m.tex.data);
    const int ty_begin = (512 - height) >> 3;
    const int active_tx = width >> 3;
    for (int ty = ty_begin; ty < 64; ++ty) {
        const int tile_ry = 511 - (ty << 3);
        std::uint16_t *const row_out = dst_base + (static_cast<std::size_t>(ty) << 12u);
        for (int tx = 0; tx < active_tx; ++tx) {
            const int x0 = tx << 3;
            const int cx0 = x0 >> 1;
            const std::uint8_t *y_ptrs[8];
            for (int ly = 0; ly < 8; ++ly) {
                y_ptrs[ly] = y + static_cast<std::size_t>(tile_ry - ly) * static_cast<std::size_t>(y_stride) + x0;
            }
            const std::uint8_t *u_ptrs[4];
            const std::uint8_t *v_ptrs[4];
            for (int qy = 0; qy < 4; ++qy) {
                const int cy = (tile_ry - (qy << 1)) >> 1;
                const std::size_t off = static_cast<std::size_t>(cy) * static_cast<std::size_t>(uv_stride) + cx0;
                u_ptrs[qy] = u + off;
                v_ptrs[qy] = v + off;
            }
            std::uint32_t *out32 = reinterpret_cast<std::uint32_t *>(row_out + (static_cast<std::size_t>(tx) << 6u));
            for (const auto [qx, qy] : kQuadOrder) {
                const std::uint8_t u8 = u_ptrs[qy >> 1u][qx >> 1u];
                const std::uint8_t v8 = v_ptrs[qy >> 1u][qx >> 1u];
                const int r_chr = kCrTab[v8];
                const int g_chr = kCgUTab[u8] + kCgVTab[v8];
                const int b_chr = kCbTab[u8];
                const std::uint8_t *yr0 = y_ptrs[qy] + qx;
                const std::uint8_t *yr1 = y_ptrs[qy + 1u] + qx;
                const int c00 = kYTab[yr0[0]];
                const int c01 = kYTab[yr0[1]];
                const int c10 = kYTab[yr1[0]];
                const int c11 = kYTab[yr1[1]];
                const std::uint32_t p0 = static_cast<std::uint32_t>(
                    kR5Lut[((c00 + r_chr) >> 8) + 384] | kG6Lut[((c00 + g_chr) >> 8) + 384] | kB5Lut[((c00 + b_chr) >> 8) + 384]);
                const std::uint32_t p1 = static_cast<std::uint32_t>(
                    kR5Lut[((c01 + r_chr) >> 8) + 384] | kG6Lut[((c01 + g_chr) >> 8) + 384] | kB5Lut[((c01 + b_chr) >> 8) + 384]);
                const std::uint32_t p2 = static_cast<std::uint32_t>(
                    kR5Lut[((c10 + r_chr) >> 8) + 384] | kG6Lut[((c10 + g_chr) >> 8) + 384] | kB5Lut[((c10 + b_chr) >> 8) + 384]);
                const std::uint32_t p3 = static_cast<std::uint32_t>(
                    kR5Lut[((c11 + r_chr) >> 8) + 384] | kG6Lut[((c11 + g_chr) >> 8) + 384] | kB5Lut[((c11 + b_chr) >> 8) + 384]);
                out32[0] = p0 | (p1 << 16u);
                out32[1] = p2 | (p3 << 16u);
                out32 += 2;
            }
        }
    }

    const std::size_t flush_off = static_cast<std::size_t>(ty_begin) << 12u;
    const std::size_t flush_bytes = static_cast<std::size_t>(64 - ty_begin) * 4096u * sizeof(std::uint16_t);
    GSPGPU_FlushDataCache(dst_base + flush_off, static_cast<u32>(flush_bytes));
    if (m.on_vram) {
        C3D_TexUpload(&m.tex, impl->mpeg_stage);
    }
    C3D_TexFlush(&m.tex);
    impl->mpeg_vram_addr = vram_addr & 0x0FFFFFFFu;
    m.last_upload_frame = impl->prof_frames;
    return true;
}

void ctr_gpu_clear_mpeg_tex() {
    if (g_ctr_backend != nullptr && g_ctr_backend->impl_ != nullptr) {
        g_ctr_backend->impl_->mpeg_vram_addr = 0u;
    }
}

} // namespace p2_psp

#else

namespace p2_psp {
struct CtrGpuBackend::Impl {};
CtrGpuBackend::~CtrGpuBackend() = default;
bool CtrGpuBackend::active() const noexcept { return false; }
bool CtrGpuBackend::initialize() { return false; }
void CtrGpuBackend::shutdown() {}
void CtrGpuBackend::apply_transfer(psprecomp::GuestMemory &, const gpu::BlockTransfer &) {}
void CtrGpuBackend::apply_draw(psprecomp::GuestMemory &, const gpu::DrawCall &) {}
void CtrGpuBackend::present(std::uint32_t) {}
bool ctr_gpu_upload_mpeg_yuv(std::uint32_t, int, int, const std::uint8_t *, int, const std::uint8_t *,
    const std::uint8_t *, int) {
    return false;
}
void ctr_gpu_clear_mpeg_tex() {}
} // namespace p2_psp

#endif
