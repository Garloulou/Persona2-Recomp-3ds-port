#include "p2_sdl_gpu.hpp"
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
#include <span>
#include <unordered_map>

#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
#include <stdint.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>
#include "p2_ge_vert_spv.hpp"
#include "p2_ge_frag_spv.hpp"
#include "p2_post_vert_spv.hpp"
#include "p2_post_frag_spv.hpp"
#include "p2_ui_vert_spv.hpp"
#include "p2_ui_frag_spv.hpp"
#if defined(P2_HAS_D3D12_GPU)
#include "p2_ge_vert_dxil.hpp"
#include "p2_ge_frag_dxil.hpp"
#include "p2_post_vert_dxil.hpp"
#include "p2_post_frag_dxil.hpp"
#include "p2_ui_vert_dxil.hpp"
#include "p2_ui_frag_dxil.hpp"
#endif
#endif

namespace p2_psp::gpu {
namespace {

constexpr std::uint32_t kNativeW = 480u;
constexpr std::uint32_t kNativeH = 272u;
constexpr std::size_t kMaxTextures = 768u;

#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)

constexpr std::array<std::array<std::uint8_t, 8>, 95> kFont8x8{{
    {{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}}, {{0x18,0x18,0x18,0x18,0x18,0x00,0x18,0x00}},
    {{0x6C,0x6C,0x24,0x00,0x00,0x00,0x00,0x00}}, {{0x24,0x7E,0x24,0x24,0x7E,0x24,0x00,0x00}},
    {{0x18,0x3E,0x58,0x3C,0x1A,0x7C,0x18,0x00}}, {{0x62,0x64,0x08,0x10,0x26,0x46,0x00,0x00}},
    {{0x30,0x48,0x30,0x5A,0x44,0x3A,0x00,0x00}}, {{0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}},
    {{0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}}, {{0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}},
    {{0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}}, {{0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}},
    {{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}}, {{0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}},
    {{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}}, {{0x02,0x04,0x08,0x10,0x20,0x40,0x00,0x00}},
    {{0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}}, {{0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}},
    {{0x3C,0x66,0x06,0x1C,0x30,0x60,0x7E,0x00}}, {{0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}},
    {{0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}}, {{0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}},
    {{0x3C,0x60,0x7C,0x66,0x66,0x66,0x3C,0x00}}, {{0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}},
    {{0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}}, {{0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}},
    {{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}}, {{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}},
    {{0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}}, {{0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}},
    {{0x30,0x18,0x0C,0x06,0x0C,0x18,0x30,0x00}}, {{0x3C,0x66,0x06,0x0C,0x18,0x00,0x18,0x00}},
    {{0x3C,0x66,0x6E,0x6A,0x6E,0x60,0x3C,0x00}}, {{0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}},
    {{0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}}, {{0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}},
    {{0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}}, {{0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}},
    {{0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}}, {{0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}},
    {{0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}}, {{0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}},
    {{0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}}, {{0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}},
    {{0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}}, {{0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00}},
    {{0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}}, {{0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}},
    {{0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}}, {{0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}},
    {{0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}}, {{0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}},
    {{0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}}, {{0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}},
    {{0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}}, {{0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00}},
    {{0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}}, {{0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}},
    {{0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}}, {{0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}},
    {{0x40,0x20,0x10,0x08,0x04,0x02,0x00,0x00}}, {{0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}},
    {{0x18,0x3C,0x66,0x00,0x00,0x00,0x00,0x00}}, {{0x00,0x00,0x00,0x00,0x00,0x00,0x7E,0x00}},
    {{0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}}, {{0x00,0x00,0x3C,0x06,0x3E,0x66,0x3E,0x00}},
    {{0x60,0x60,0x7C,0x66,0x66,0x66,0x7C,0x00}}, {{0x00,0x00,0x3C,0x66,0x60,0x66,0x3C,0x00}},
    {{0x06,0x06,0x3E,0x66,0x66,0x66,0x3E,0x00}}, {{0x00,0x00,0x3C,0x66,0x7E,0x60,0x3C,0x00}},
    {{0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}}, {{0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x3C}},
    {{0x60,0x60,0x7C,0x66,0x66,0x66,0x66,0x00}}, {{0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}},
    {{0x0C,0x00,0x1C,0x0C,0x0C,0x6C,0x38,0x00}}, {{0x60,0x60,0x66,0x6C,0x78,0x6C,0x66,0x00}},
    {{0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}}, {{0x00,0x00,0x66,0x7F,0x6B,0x63,0x63,0x00}},
    {{0x00,0x00,0x7C,0x66,0x66,0x66,0x66,0x00}}, {{0x00,0x00,0x3C,0x66,0x66,0x66,0x3C,0x00}},
    {{0x00,0x00,0x7C,0x66,0x66,0x7C,0x60,0x60}}, {{0x00,0x00,0x3E,0x66,0x66,0x3E,0x06,0x06}},
    {{0x00,0x00,0x7C,0x66,0x60,0x60,0x60,0x00}}, {{0x00,0x00,0x3E,0x60,0x3C,0x06,0x7C,0x00}},
    {{0x30,0x30,0x7C,0x30,0x30,0x30,0x1C,0x00}}, {{0x00,0x00,0x66,0x66,0x66,0x66,0x3E,0x00}},
    {{0x00,0x00,0x66,0x66,0x66,0x3C,0x18,0x00}}, {{0x00,0x00,0x63,0x63,0x6B,0x7F,0x36,0x00}},
    {{0x00,0x00,0x66,0x3C,0x18,0x3C,0x66,0x00}}, {{0x00,0x00,0x66,0x66,0x66,0x3E,0x06,0x3C}},
    {{0x00,0x00,0x7E,0x0C,0x18,0x30,0x7E,0x00}}, {{0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}},
    {{0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}}, {{0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}},
    {{0x00,0x32,0x4C,0x00,0x00,0x00,0x00,0x00}},
}};

struct SdlGeVertex {
    float x, y, z, w;
    float u, v;
    std::uint32_t col;
};

struct SdlPostVertex {
    float x, y, u, v;
};

struct SdlUiVertex {
    float x, y, u, v;
    std::uint32_t col;
};

struct SdlGeConstants {
    std::uint32_t flags0[4]{};
    std::uint32_t flags1[4]{};
    float tex_xform[4]{1.0f, 1.0f, 0.0f, 0.0f};
};

struct SdlPostConstants {
    float src_info[4]{};
    float out_info[4]{};
    float fsr_info[4]{};
};

struct CachedVkTexture {
    SDL_GPUTexture *tex{};
    int orig_w{};
    int orig_h{};
    int gpu_w{};
    int gpu_h{};
    std::uint64_t pack_id{};
    std::uint64_t last_used{};
};

struct VkRenderTarget {
    SDL_GPUTexture *color{};
    SDL_GPUTexture *depth{};
    int w{};
    int h{};
    bool drawn_this_frame{false};
};

struct QueuedGeDraw {
    std::uint32_t target_addr{};
    std::uint32_t vertex_offset{};
    std::uint32_t vertex_count{};
    SDL_GPUPrimitiveType topo{SDL_GPU_PRIMITIVETYPE_TRIANGLELIST};
    SDL_GPUCullMode cull{SDL_GPU_CULLMODE_NONE};
    SDL_GPUFrontFace front_face{SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE};
    SDL_GPUCompareOp depth_func{SDL_GPU_COMPAREOP_GREATER_OR_EQUAL};
    bool depth_test{};
    bool depth_write{};
    bool blend_enabled{};
    std::uint32_t src_factor{};
    std::uint32_t dst_factor{};
    std::uint32_t blend_eq{};
    SDL_FColor blend_const{1.0f, 1.0f, 1.0f, 1.0f};
    SDL_Rect scissor{};
    SDL_GPUTexture *tex{};
    bool use_linear{};
    bool clamp_uv{};
    SdlGeConstants ubo{};
};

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

SDL_GPUCompareOp map_vk_depth_func(std::uint32_t fn) noexcept {
    switch (fn) {
    case 0u: return SDL_GPU_COMPAREOP_NEVER;
    case 1u: return SDL_GPU_COMPAREOP_ALWAYS;
    case 2u: return SDL_GPU_COMPAREOP_EQUAL;
    case 3u: return SDL_GPU_COMPAREOP_NOT_EQUAL;
    case 4u: return SDL_GPU_COMPAREOP_LESS;
    case 5u: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
    case 6u: return SDL_GPU_COMPAREOP_GREATER;
    case 7u: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
    default: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
    }
}

SDL_GPUBlendFactor map_vk_blend_factor(std::uint32_t factor, bool is_src) noexcept {
    switch (factor) {
    case 0u: return is_src ? SDL_GPU_BLENDFACTOR_DST_COLOR : SDL_GPU_BLENDFACTOR_SRC_COLOR;
    case 1u: return is_src ? SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR : SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
    case 2u: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    case 3u: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    case 4u: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
    case 5u: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
    case 6u:
    case 8u: return SDL_GPU_BLENDFACTOR_ONE;
    case 7u:
    case 9u: return SDL_GPU_BLENDFACTOR_ZERO;
    case 10u: return SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
    default: return is_src ? SDL_GPU_BLENDFACTOR_ONE : SDL_GPU_BLENDFACTOR_ZERO;
    }
}

SDL_GPUBlendOp map_vk_blend_op(std::uint32_t eq) noexcept {
    switch (eq) {
    case 1u: return SDL_GPU_BLENDOP_SUBTRACT;
    case 2u: return SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
    case 3u: return SDL_GPU_BLENDOP_MIN;
    case 4u: return SDL_GPU_BLENDOP_MAX;
    case 0u:
    default: return SDL_GPU_BLENDOP_ADD;
    }
}

#endif

} // namespace

struct SdlGpuBackend::Impl {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    SDL_Window *window{};
    SDL_GPUDevice *dev{};
    SDL_GPUTextureFormat swap_format{SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM};

    SDL_GPUShader *ge_vs{};
    SDL_GPUShader *ge_ps{};
    SDL_GPUShader *post_vs{};
    SDL_GPUShader *post_ps{};
    SDL_GPUShader *ui_vs{};
    SDL_GPUShader *ui_ps{};

    SDL_GPUGraphicsPipeline *post_pipeline{};
    SDL_GPUGraphicsPipeline *ui_pipeline{};
    std::unordered_map<std::uint64_t, SDL_GPUGraphicsPipeline *> ge_pipelines;

    SDL_GPUSampler *samp_nearest_wrap{};
    SDL_GPUSampler *samp_nearest_clamp{};
    SDL_GPUSampler *samp_linear_wrap{};
    SDL_GPUSampler *samp_linear_clamp{};

    SDL_GPUTexture *white_tex{};
    SDL_GPUTexture *font_tex{};
    SDL_GPUTexture *edram_tex{};
    SDL_GPUTexture *prev_scene_tex{};
    SDL_GPUTexture *present_offscreen{};
    int prev_scene_w{};
    int prev_scene_h{};
    int present_offscreen_w{};
    int present_offscreen_h{};

    SDL_GPUTexture *active_scene_tex{};
    int active_scene_w{static_cast<int>(kNativeW)};
    int active_scene_h{static_cast<int>(kNativeH)};
    bool have_prev_scene{false};

    SDL_GPUBuffer *ge_vb{};
    std::uint32_t ge_vb_bytes{};
    SDL_GPUBuffer *post_vb{};
    SDL_GPUBuffer *ui_vb{};
    std::uint32_t ui_vb_bytes{};

    SDL_GPUTransferBuffer *ge_xfer{};
    std::uint32_t ge_xfer_bytes{};
    SDL_GPUTransferBuffer *tex_xfer{};
    std::uint32_t tex_xfer_bytes{};
    SDL_GPUTransferBuffer *post_xfer{};
    SDL_GPUTransferBuffer *ui_xfer{};
    std::uint32_t ui_xfer_bytes{};
    bool supports_mailbox{false};
    bool supports_immediate{false};
    SDL_GPUPresentMode cur_present_mode{SDL_GPU_PRESENTMODE_VSYNC};

    [[nodiscard]] SDL_GPUPresentMode pick_present_mode(bool allow_vsync, bool want_vsync) const noexcept {
        const bool is_fullscreen = (window != nullptr) && ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0);
        if (allow_vsync && want_vsync) {
            if (supports_mailbox) return SDL_GPU_PRESENTMODE_MAILBOX;
            if (!is_fullscreen && supports_immediate) return SDL_GPU_PRESENTMODE_IMMEDIATE;
            return SDL_GPU_PRESENTMODE_VSYNC;
        }
        if (supports_immediate) return SDL_GPU_PRESENTMODE_IMMEDIATE;
        if (supports_mailbox) return SDL_GPU_PRESENTMODE_MAILBOX;
        return SDL_GPU_PRESENTMODE_VSYNC;
    }

    std::unordered_map<std::uint64_t, CachedVkTexture> textures;
    std::unordered_map<std::uint32_t, CachedVkTexture> dynamic_textures;
    std::unordered_map<std::uint32_t, std::pair<std::uint64_t, int>> tex_churn;
    std::unordered_map<std::uint32_t, VkRenderTarget> targets;
    std::vector<SdlGeVertex> queued_verts;
    std::vector<QueuedGeDraw> queued_draws;
    std::vector<SdlUiVertex> ui_verts;
    std::vector<std::uint32_t> xbrz_scratch;

    SDL_GPUCommandBuffer *frame_cmd{};
    SDL_GPUTexture *frame_swap_tex{};
    Uint32 frame_swap_w{};
    Uint32 frame_swap_h{};

    float ui_logical_w{454.0f};
    float ui_logical_h{278.0f};
    std::uint64_t draw_serial{};

    void submit_draws_using(SDL_GPUTexture *texture) {
        // SDL only retains a GPU texture after its draw has been recorded.
        // The guest queue still holds raw handles until then.
        if (texture != nullptr && std::any_of(queued_draws.begin(), queued_draws.end(),
                [texture](const QueuedGeDraw &draw) { return draw.tex == texture; })) {
            flush_queued_ge_draws();
        }
    }

    bool update_rgba_texture(SDL_GPUTexture *tex, const void *rgba, int w, int h) {
        if (tex == nullptr || rgba == nullptr || w <= 0 || h <= 0) return false;
        const std::uint32_t byte_len = static_cast<std::uint32_t>(w) * static_cast<std::uint32_t>(h) * 4u;
        if (tex_xfer == nullptr || tex_xfer_bytes < byte_len) {
            if (tex_xfer != nullptr) SDL_ReleaseGPUTransferBuffer(dev, tex_xfer);
            SDL_GPUTransferBufferCreateInfo tb{};
            tb.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            tb.size = std::max(byte_len, 4u * 1024u * 1024u);
            tex_xfer = SDL_CreateGPUTransferBuffer(dev, &tb);
            tex_xfer_bytes = tb.size;
        }
        if (tex_xfer == nullptr) return false;
        if (void *dst = SDL_MapGPUTransferBuffer(dev, tex_xfer, true)) {
            std::memcpy(dst, rgba, byte_len);
            SDL_UnmapGPUTransferBuffer(dev, tex_xfer);
            SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
            if (cb != nullptr) {
                SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
                SDL_GPUTextureTransferInfo src{};
                src.transfer_buffer = tex_xfer;
                src.offset = 0u;
                src.pixels_per_row = static_cast<Uint32>(w);
                src.rows_per_layer = static_cast<Uint32>(h);
                SDL_GPUTextureRegion dst_reg{};
                dst_reg.texture = tex;
                dst_reg.w = static_cast<Uint32>(w);
                dst_reg.h = static_cast<Uint32>(h);
                dst_reg.d = 1u;
                SDL_UploadToGPUTexture(cp, &src, &dst_reg, true);
                SDL_EndGPUCopyPass(cp);
                SDL_SubmitGPUCommandBuffer(cb);
                return true;
            }
        }
        return false;
    }

    SDL_GPUTexture *upload_rgba_texture(const void *rgba, int w, int h, bool target_cap = false) {
        if (rgba == nullptr || w <= 0 || h <= 0) return nullptr;
        SDL_GPUTextureCreateInfo tci{};
        tci.type = SDL_GPU_TEXTURETYPE_2D;
        tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (target_cap ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0u);
        tci.width = static_cast<Uint32>(w);
        tci.height = static_cast<Uint32>(h);
        tci.layer_count_or_depth = 1u;
        tci.num_levels = 1u;
        tci.sample_count = SDL_GPU_SAMPLECOUNT_1;
        SDL_GPUTexture *tex = SDL_CreateGPUTexture(dev, &tci);
        if (tex == nullptr) return nullptr;
        (void)update_rgba_texture(tex, rgba, w, h);
        return tex;
    }

    VkRenderTarget *get_or_create_target(std::uint32_t addr, int scale) {
        const std::uint32_t norm = addr & 0x1FFFFFFFu;
        const int req_w = static_cast<int>(kNativeW) * std::clamp(scale, 1, 4);
        const int req_h = static_cast<int>(kNativeH) * std::clamp(scale, 1, 4);
        auto &rt = targets[norm];
        if (rt.color != nullptr && rt.w == req_w && rt.h == req_h) return &rt;

        if (rt.color != nullptr) {
            flush_queued_ge_draws();
            if (active_scene_tex == rt.color) {
                active_scene_tex = nullptr;
                have_prev_scene = false;
            }
            SDL_ReleaseGPUTexture(dev, rt.color);
        }
        if (rt.depth != nullptr) SDL_ReleaseGPUTexture(dev, rt.depth);
        rt = VkRenderTarget{};

        SDL_GPUTextureCreateInfo ci{};
        ci.type = SDL_GPU_TEXTURETYPE_2D;
        ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ci.width = static_cast<Uint32>(req_w);
        ci.height = static_cast<Uint32>(req_h);
        ci.layer_count_or_depth = 1u;
        ci.num_levels = 1u;
        ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
        rt.color = SDL_CreateGPUTexture(dev, &ci);

        ci.format = SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
        ci.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        rt.depth = SDL_CreateGPUTexture(dev, &ci);
        if (rt.color == nullptr || rt.depth == nullptr) {
            if (rt.color != nullptr) SDL_ReleaseGPUTexture(dev, rt.color);
            if (rt.depth != nullptr) SDL_ReleaseGPUTexture(dev, rt.depth);
            rt = VkRenderTarget{};
            return nullptr;
        }
        rt.w = req_w;
        rt.h = req_h;
        return &rt;
    }

    SDL_GPUGraphicsPipeline *get_ge_pipeline(const QueuedGeDraw &d) {
        const std::uint64_t key =
            (static_cast<std::uint64_t>(d.topo) & 0x7ull) |
            ((static_cast<std::uint64_t>(d.cull) & 0x3ull) << 3u) |
            ((static_cast<std::uint64_t>(d.front_face) & 0x1ull) << 5u) |
            ((static_cast<std::uint64_t>(d.depth_func) & 0x7ull) << 6u) |
            ((d.depth_test ? 1ull : 0ull) << 9u) |
            ((d.depth_write ? 1ull : 0ull) << 10u) |
            ((d.blend_enabled ? 1ull : 0ull) << 11u) |
            ((static_cast<std::uint64_t>(d.src_factor) & 0xFull) << 12u) |
            ((static_cast<std::uint64_t>(d.dst_factor) & 0xFull) << 16u) |
            ((static_cast<std::uint64_t>(d.blend_eq) & 0x7ull) << 20u);

        if (auto it = ge_pipelines.find(key); it != ge_pipelines.end()) return it->second;

        SDL_GPUVertexBufferDescription vb_desc{};
        vb_desc.slot = 0;
        vb_desc.pitch = sizeof(SdlGeVertex);
        vb_desc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

        SDL_GPUVertexAttribute attrs[3]{};
        attrs[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, static_cast<Uint32>(offsetof(SdlGeVertex, x))};
        attrs[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(SdlGeVertex, u))};
        attrs[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, static_cast<Uint32>(offsetof(SdlGeVertex, col))};

        SDL_GPUColorTargetDescription ct{};
        ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ct.blend_state.enable_blend = d.blend_enabled;
        if (d.blend_enabled) {
            ct.blend_state.src_color_blendfactor = map_vk_blend_factor(d.src_factor, true);
            ct.blend_state.dst_color_blendfactor = map_vk_blend_factor(d.dst_factor, false);
            ct.blend_state.color_blend_op = map_vk_blend_op(d.blend_eq);
            ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        }

        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = ge_vs;
        pi.fragment_shader = ge_ps;
        pi.vertex_input_state.vertex_buffer_descriptions = &vb_desc;
        pi.vertex_input_state.num_vertex_buffers = 1;
        pi.vertex_input_state.vertex_attributes = attrs;
        pi.vertex_input_state.num_vertex_attributes = 3;
        pi.primitive_type = d.topo;
        pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
#if defined(P2_ANDROID_APP)
        pi.rasterizer_state.enable_depth_clip = true;
#endif
        pi.rasterizer_state.cull_mode = d.cull;
        pi.rasterizer_state.front_face = d.front_face;
#if !defined(P2_ANDROID_APP)
        pi.rasterizer_state.enable_depth_clip = false;
#endif
        pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        pi.depth_stencil_state.enable_depth_test = d.depth_test || d.depth_write;
        pi.depth_stencil_state.enable_depth_write = d.depth_write;
        pi.depth_stencil_state.compare_op = d.depth_test ? d.depth_func : SDL_GPU_COMPAREOP_ALWAYS;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        pi.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT;
        pi.target_info.has_depth_stencil_target = true;

        SDL_GPUGraphicsPipeline *pipe = SDL_CreateGPUGraphicsPipeline(dev, &pi);
        ge_pipelines.emplace(key, pipe);
        return pipe;
    }

    const CachedVkTexture *fetch_texture(const psprecomp::GuestMemory &memory, const TextureState &tex,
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
            if (dit != dynamic_textures.end()) submit_draws_using(dit->second.tex);
            if (dit != dynamic_textures.end() && dit->second.tex != nullptr &&
                dit->second.gpu_w == static_cast<int>(tex.width) && dit->second.gpu_h == static_cast<int>(tex.height)) {
                if (update_rgba_texture(dit->second.tex, raw_rgba.data(), tex.width, tex.height)) {
                    dit->second.pack_id = base_key;
                    dit->second.last_used = draw_serial;
                    return &dit->second;
                }
            }
            if (dit != dynamic_textures.end()) {
                if (dit->second.tex != nullptr) SDL_ReleaseGPUTexture(dev, dit->second.tex);
                dynamic_textures.erase(dit);
            }
            SDL_GPUTexture *dyn_t = upload_rgba_texture(raw_rgba.data(), tex.width, tex.height);
            if (dyn_t == nullptr) return nullptr;
            CachedVkTexture entry{dyn_t, tex.width, tex.height, tex.width, tex.height, base_key, draw_serial};
            return &dynamic_textures.emplace(norm_addr, entry).first->second;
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

        if (textures.size() >= kMaxTextures) {
            auto oldest = std::min_element(textures.begin(), textures.end(),
                [](const auto &a, const auto &b) { return a.second.last_used < b.second.last_used; });
            if (oldest != textures.end()) {
                submit_draws_using(oldest->second.tex);
                if (oldest->second.tex != nullptr) SDL_ReleaseGPUTexture(dev, oldest->second.tex);
                textures.erase(oldest);
            }
        }

        SDL_GPUTexture *gpu_t = upload_rgba_texture(upload_ptr, upload_w, upload_h);
        if (gpu_t == nullptr) return nullptr;
        CachedVkTexture entry{gpu_t, tex.width, tex.height, upload_w, upload_h, pack_id, draw_serial};
        return &textures.emplace(cache_key, entry).first->second;
    }

    void destroy_textures() {
        for (auto &[k, t] : textures) {
            (void)k;
            if (t.tex != nullptr) SDL_ReleaseGPUTexture(dev, t.tex);
        }
        textures.clear();
        for (auto &[a, t] : dynamic_textures) {
            (void)a;
            if (t.tex != nullptr) SDL_ReleaseGPUTexture(dev, t.tex);
        }
        dynamic_textures.clear();
        tex_churn.clear();
    }

    void flush_queued_ge_draws() {
        if (queued_draws.empty() || queued_verts.empty()) {
            queued_draws.clear();
            queued_verts.clear();
            return;
        }
        const std::uint32_t vb_bytes = static_cast<std::uint32_t>(queued_verts.size() * sizeof(SdlGeVertex));
        if (ge_vb == nullptr || ge_vb_bytes < vb_bytes) {
            if (ge_vb != nullptr) SDL_ReleaseGPUBuffer(dev, ge_vb);
            SDL_GPUBufferCreateInfo bi{};
            bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            bi.size = std::max(vb_bytes, 4u * 1024u * 1024u);
            ge_vb = SDL_CreateGPUBuffer(dev, &bi);
            ge_vb_bytes = bi.size;
        }
        if (ge_xfer == nullptr || ge_xfer_bytes < vb_bytes) {
            if (ge_xfer != nullptr) SDL_ReleaseGPUTransferBuffer(dev, ge_xfer);
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = std::max(vb_bytes, 4u * 1024u * 1024u);
            ge_xfer = SDL_CreateGPUTransferBuffer(dev, &ti);
            ge_xfer_bytes = ti.size;
        }
        if (void *dst = SDL_MapGPUTransferBuffer(dev, ge_xfer, true)) {
            std::memcpy(dst, queued_verts.data(), vb_bytes);
            SDL_UnmapGPUTransferBuffer(dev, ge_xfer);
        }

        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        if (cb != nullptr) {
            SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
            SDL_GPUTransferBufferLocation src{ge_xfer, 0u};
            SDL_GPUBufferRegion reg{ge_vb, 0u, vb_bytes};
            SDL_UploadToGPUBuffer(cp, &src, &reg, true);
            SDL_EndGPUCopyPass(cp);

            std::size_t idx = 0u;
            while (idx < queued_draws.size()) {
                const std::uint32_t target_addr = queued_draws[idx].target_addr;
                auto it = targets.find(target_addr);
                if (it == targets.end() || it->second.color == nullptr) {
                    ++idx;
                    continue;
                }
                VkRenderTarget &rt = it->second;
                SDL_GPUColorTargetInfo ci{};
                ci.texture = rt.color;
                ci.load_op = rt.drawn_this_frame ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
                ci.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
                ci.store_op = SDL_GPU_STOREOP_STORE;

                SDL_GPUDepthStencilTargetInfo di{};
                di.texture = rt.depth;
                di.load_op = rt.drawn_this_frame ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
                di.clear_depth = 1.0f;
                di.store_op = SDL_GPU_STOREOP_STORE;
                di.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
                di.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

                rt.drawn_this_frame = true;
                SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &ci, 1u, &di);
                SDL_GPUViewport vp{0.0f, 0.0f, static_cast<float>(rt.w), static_cast<float>(rt.h), 0.0f, 1.0f};
                SDL_SetGPUViewport(rp, &vp);
                SDL_GPUBufferBinding vbb{ge_vb, 0u};
                SDL_BindGPUVertexBuffers(rp, 0u, &vbb, 1u);

                while (idx < queued_draws.size() && queued_draws[idx].target_addr == target_addr) {
                    const QueuedGeDraw &d = queued_draws[idx++];
                    SDL_GPUGraphicsPipeline *pipe = get_ge_pipeline(d);
                    if (pipe == nullptr) continue;
                    SDL_BindGPUGraphicsPipeline(rp, pipe);
                    SDL_SetGPUScissor(rp, &d.scissor);
                    SDL_SetGPUBlendConstants(rp, d.blend_const);
                    SDL_PushGPUVertexUniformData(cb, 0u, &d.ubo, sizeof(d.ubo));
                    SDL_PushGPUFragmentUniformData(cb, 0u, &d.ubo, sizeof(d.ubo));
                    SDL_GPUSampler *samp = d.use_linear
                        ? (d.clamp_uv ? samp_linear_clamp : samp_linear_wrap)
                        : (d.clamp_uv ? samp_nearest_clamp : samp_nearest_wrap);
                    SDL_GPUTextureSamplerBinding tb{d.tex != nullptr ? d.tex : white_tex, samp};
                    SDL_BindGPUFragmentSamplers(rp, 0u, &tb, 1u);
                    SDL_DrawGPUPrimitives(rp, d.vertex_count, 1u, d.vertex_offset, 0u);
                }
                SDL_EndGPURenderPass(rp);
            }
            SDL_SubmitGPUCommandBuffer(cb);
        }
        queued_draws.clear();
        queued_verts.clear();
    }
#endif
};

SdlGpuBackend::SdlGpuBackend() : impl_(new Impl()) {}

SdlGpuBackend::~SdlGpuBackend() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool SdlGpuBackend::active() const noexcept {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    return impl_ != nullptr && impl_->dev != nullptr;
#else
    return false;
#endif
}

bool SdlGpuBackend::initialize(SDL_Window *window, const std::string &game_title, const HwGpuSettings &settings,
    SdlGpuDriver driver) {
    shutdown();
    settings_ = settings;
    settings_.internal_scale = std::clamp(settings_.internal_scale, 1, 4);
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)window;
    (void)game_title;
    (void)driver;
    return false;
#else
    if (window == nullptr) return false;
    const bool d3d12 = driver == SdlGpuDriver::Direct3D12;
#if !defined(P2_HAS_D3D12_GPU)
    if (d3d12) return false;
#endif
    const char *driver_name = d3d12 ? "direct3d12" : "vulkan";
    const auto shader_format = d3d12 ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
#if defined(P2_ANDROID_APP)
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, driver_name);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false);
    SDL_GPUDevice *dev = SDL_CreateGPUDeviceWithProperties(props);
    SDL_DestroyProperties(props);
#else
    SDL_GPUDevice *dev = SDL_CreateGPUDevice(shader_format, false, driver_name);
#endif
    if (dev == nullptr) {
        std::cerr << "[" << driver_name << "] SDL_CreateGPUDevice failed: " << SDL_GetError() << '\n';
#if defined(P2_ANDROID_APP)
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "%s SDL_CreateGPUDevice failed: %s", driver_name, SDL_GetError());
#endif
        return false;
    }
    if (!SDL_ClaimWindowForGPUDevice(dev, window)) {
        std::cerr << "[" << driver_name << "] SDL_ClaimWindowForGPUDevice failed: " << SDL_GetError() << '\n';
#if defined(P2_ANDROID_APP)
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "%s SDL_ClaimWindowForGPUDevice failed: %s", driver_name, SDL_GetError());
#endif
        SDL_DestroyGPUDevice(dev);
        return false;
    }
    SDL_SetGPUSwapchainParameters(dev, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
        settings_.vsync ? SDL_GPU_PRESENTMODE_VSYNC : SDL_GPU_PRESENTMODE_IMMEDIATE);

    impl_->dev = dev;
    impl_->window = window;
    impl_->swap_format = SDL_GetGPUSwapchainTextureFormat(dev, window);
    int w = 960, h = 544;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    out_w_ = std::max(w, 1);
    out_h_ = std::max(h, 1);

    std::array<std::span<const std::byte>, 6> shaders{
        std::as_bytes(std::span{kGeVertSpv}), std::as_bytes(std::span{kGeFragSpv}),
        std::as_bytes(std::span{kPostVertSpv}), std::as_bytes(std::span{kPostFragSpv}),
        std::as_bytes(std::span{kUiVertSpv}), std::as_bytes(std::span{kUiFragSpv}),
    };
#if defined(P2_HAS_D3D12_GPU)
    if (d3d12) {
        shaders = {
            std::as_bytes(std::span{kGeVertDxil}), std::as_bytes(std::span{kGeFragDxil}),
            std::as_bytes(std::span{kPostVertDxil}), std::as_bytes(std::span{kPostFragDxil}),
            std::as_bytes(std::span{kUiVertDxil}), std::as_bytes(std::span{kUiFragDxil}),
        };
    }
#endif
    const auto make_shader = [&](std::span<const std::byte> code, SDL_GPUShaderStage stage,
                                 Uint32 samplers, Uint32 ubos) {
        SDL_GPUShaderCreateInfo sci{};
        sci.code = reinterpret_cast<const Uint8 *>(code.data());
        sci.code_size = code.size();
        sci.entrypoint = "main";
        sci.format = shader_format;
        sci.stage = stage;
        sci.num_samplers = samplers;
        sci.num_uniform_buffers = ubos;
        return SDL_CreateGPUShader(dev, &sci);
    };

    impl_->ge_vs = make_shader(shaders[0], SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    impl_->ge_ps = make_shader(shaders[1], SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    impl_->post_vs = make_shader(shaders[2], SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    impl_->post_ps = make_shader(shaders[3], SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
    impl_->ui_vs = make_shader(shaders[4], SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    impl_->ui_ps = make_shader(shaders[5], SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);

    if (!impl_->ge_vs || !impl_->ge_ps || !impl_->post_vs || !impl_->post_ps || !impl_->ui_vs || !impl_->ui_ps) {
        std::cerr << "[" << driver_name << "] Shader creation failed: " << SDL_GetError() << '\n';
#if defined(P2_ANDROID_APP)
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "%s Shader creation failed: %s", driver_name, SDL_GetError());
#endif
        shutdown();
        return false;
    }

    // Post-process pipeline (RGBA8 offscreen target so capture_backbuffer_rgba & swapchain blit always work cleanly).
    {
        SDL_GPUVertexBufferDescription vbd{0, sizeof(SdlPostVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
        SDL_GPUVertexAttribute attrs[2] = {
            {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(SdlPostVertex, x))},
            {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(SdlPostVertex, u))},
        };
        SDL_GPUColorTargetDescription ct{};
        ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = impl_->post_vs;
        pi.fragment_shader = impl_->post_ps;
        pi.vertex_input_state = {&vbd, 1, attrs, 2};
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
#if defined(P2_ANDROID_APP)
        pi.rasterizer_state.enable_depth_clip = true;
#endif
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        impl_->post_pipeline = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }

    // Overlay pipeline (alpha blended over RGBA8 offscreen target).
    {
        SDL_GPUVertexBufferDescription vbd{0, sizeof(SdlUiVertex), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0};
        SDL_GPUVertexAttribute attrs[3] = {
            {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(SdlUiVertex, x))},
            {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, static_cast<Uint32>(offsetof(SdlUiVertex, u))},
            {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, static_cast<Uint32>(offsetof(SdlUiVertex, col))},
        };
        SDL_GPUColorTargetDescription ct{};
        ct.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ct.blend_state.enable_blend = true;
        ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo pi{};
        pi.vertex_shader = impl_->ui_vs;
        pi.fragment_shader = impl_->ui_ps;
        pi.vertex_input_state = {&vbd, 1, attrs, 3};
        pi.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pi.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
#if defined(P2_ANDROID_APP)
        pi.rasterizer_state.enable_depth_clip = true;
#endif
        pi.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pi.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        pi.target_info.color_target_descriptions = &ct;
        pi.target_info.num_color_targets = 1;
        impl_->ui_pipeline = SDL_CreateGPUGraphicsPipeline(dev, &pi);
    }

    const auto make_sampler = [&](SDL_GPUFilter f, SDL_GPUSamplerAddressMode addr) {
        SDL_GPUSamplerCreateInfo sci{};
        sci.min_filter = f;
        sci.mag_filter = f;
        sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        sci.address_mode_u = addr;
        sci.address_mode_v = addr;
        sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        return SDL_CreateGPUSampler(dev, &sci);
    };
    impl_->samp_nearest_wrap = make_sampler(SDL_GPU_FILTER_NEAREST, SDL_GPU_SAMPLERADDRESSMODE_REPEAT);
    impl_->samp_nearest_clamp = make_sampler(SDL_GPU_FILTER_NEAREST, SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE);
    impl_->samp_linear_wrap = make_sampler(SDL_GPU_FILTER_LINEAR, SDL_GPU_SAMPLERADDRESSMODE_REPEAT);
    impl_->samp_linear_clamp = make_sampler(SDL_GPU_FILTER_LINEAR, SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE);

    const std::uint32_t white_px = 0xFFFFFFFFu;
    impl_->white_tex = impl_->upload_rgba_texture(&white_px, 1, 1);

    std::array<std::uint32_t, 128 * 64> atlas{};
    for (int ch = 0; ch < 95; ++ch) {
        const int gx = (ch % 16) * 8;
        const int gy = (ch / 16) * 8;
        for (int row = 0; row < 8; ++row) {
            const std::uint8_t bits = kFont8x8[static_cast<std::size_t>(ch)][static_cast<std::size_t>(row)];
            for (int col = 0; col < 8; ++col) {
                const std::uint8_t c = ((bits >> (7 - col)) & 1u) ? 255u : 0u;
                atlas[static_cast<std::size_t>(gy + row) * 128u + static_cast<std::size_t>(gx + col)] =
                    0xFF000000u | c | (static_cast<std::uint32_t>(c) << 8u) | (static_cast<std::uint32_t>(c) << 16u);
            }
        }
    }
    impl_->font_tex = impl_->upload_rgba_texture(atlas.data(), 128, 64);

    std::vector<std::uint32_t> black_edram(kNativeW * kNativeH, 0xFF000000u);
    impl_->edram_tex = impl_->upload_rgba_texture(black_edram.data(), static_cast<int>(kNativeW), static_cast<int>(kNativeH));

    SDL_GPUBufferCreateInfo pbi{SDL_GPU_BUFFERUSAGE_VERTEX, sizeof(SdlPostVertex) * 6u, 0};
    impl_->post_vb = SDL_CreateGPUBuffer(dev, &pbi);
    SDL_GPUTransferBufferCreateInfo pti{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, sizeof(SdlPostVertex) * 6u, 0};
    impl_->post_xfer = SDL_CreateGPUTransferBuffer(dev, &pti);
    if (!impl_->post_pipeline || !impl_->ui_pipeline || !impl_->post_vb || !impl_->post_xfer ||
        !impl_->samp_nearest_wrap || !impl_->samp_nearest_clamp || !impl_->samp_linear_wrap ||
        !impl_->samp_linear_clamp || !impl_->white_tex || !impl_->font_tex || !impl_->edram_tex) {
        std::cerr << "[" << driver_name << "] Renderer resource creation failed: " << SDL_GetError() << '\n';
#if defined(P2_ANDROID_APP)
        SDL_LogError(SDL_LOG_CATEGORY_RENDER, "%s Renderer resource creation failed: %s", driver_name, SDL_GetError());
#endif
        shutdown();
        return false;
    }

    impl_->supports_mailbox = SDL_WindowSupportsGPUPresentMode(dev, window, SDL_GPU_PRESENTMODE_MAILBOX);
    impl_->supports_immediate = SDL_WindowSupportsGPUPresentMode(dev, window, SDL_GPU_PRESENTMODE_IMMEDIATE);
    impl_->cur_present_mode = impl_->pick_present_mode(true, settings_.vsync);
    SDL_SetGPUSwapchainParameters(dev, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, impl_->cur_present_mode);

    tex_pack_.initialize(game_title, settings.mods_dir);
    tex_pack_.set_enabled(settings_.hd_textures);
    std::cout << "[sdl-gpu] Driver: " << SDL_GetGPUDeviceDriver(dev) << '\n';
    return true;
#endif
}

void SdlGpuBackend::shutdown() {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    if (impl_ == nullptr || impl_->dev == nullptr) return;
    tex_pack_.shutdown();
    if (impl_->frame_cmd != nullptr) {
        SDL_SubmitGPUCommandBuffer(impl_->frame_cmd);
        impl_->frame_cmd = nullptr;
    }
    SDL_WaitForGPUIdle(impl_->dev);
    impl_->queued_draws.clear();
    impl_->queued_verts.clear();
    impl_->ui_verts.clear();
    impl_->xbrz_scratch.clear();
    impl_->destroy_textures();
    for (auto &[addr, rt] : impl_->targets) {
        (void)addr;
        if (rt.color != nullptr) SDL_ReleaseGPUTexture(impl_->dev, rt.color);
        if (rt.depth != nullptr) SDL_ReleaseGPUTexture(impl_->dev, rt.depth);
    }
    impl_->targets.clear();
    for (auto &[k, p] : impl_->ge_pipelines) {
        (void)k;
        if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(impl_->dev, p);
    }
    impl_->ge_pipelines.clear();
    if (impl_->post_pipeline != nullptr) { SDL_ReleaseGPUGraphicsPipeline(impl_->dev, impl_->post_pipeline); impl_->post_pipeline = nullptr; }
    if (impl_->ui_pipeline != nullptr) { SDL_ReleaseGPUGraphicsPipeline(impl_->dev, impl_->ui_pipeline); impl_->ui_pipeline = nullptr; }
    if (impl_->ge_vs != nullptr) { SDL_ReleaseGPUShader(impl_->dev, impl_->ge_vs); impl_->ge_vs = nullptr; }
    if (impl_->ge_ps != nullptr) { SDL_ReleaseGPUShader(impl_->dev, impl_->ge_ps); impl_->ge_ps = nullptr; }
    if (impl_->post_vs != nullptr) { SDL_ReleaseGPUShader(impl_->dev, impl_->post_vs); impl_->post_vs = nullptr; }
    if (impl_->post_ps != nullptr) { SDL_ReleaseGPUShader(impl_->dev, impl_->post_ps); impl_->post_ps = nullptr; }
    if (impl_->ui_vs != nullptr) { SDL_ReleaseGPUShader(impl_->dev, impl_->ui_vs); impl_->ui_vs = nullptr; }
    if (impl_->ui_ps != nullptr) { SDL_ReleaseGPUShader(impl_->dev, impl_->ui_ps); impl_->ui_ps = nullptr; }
    if (impl_->samp_nearest_wrap != nullptr) { SDL_ReleaseGPUSampler(impl_->dev, impl_->samp_nearest_wrap); impl_->samp_nearest_wrap = nullptr; }
    if (impl_->samp_nearest_clamp != nullptr) { SDL_ReleaseGPUSampler(impl_->dev, impl_->samp_nearest_clamp); impl_->samp_nearest_clamp = nullptr; }
    if (impl_->samp_linear_wrap != nullptr) { SDL_ReleaseGPUSampler(impl_->dev, impl_->samp_linear_wrap); impl_->samp_linear_wrap = nullptr; }
    if (impl_->samp_linear_clamp != nullptr) { SDL_ReleaseGPUSampler(impl_->dev, impl_->samp_linear_clamp); impl_->samp_linear_clamp = nullptr; }
    if (impl_->white_tex != nullptr) { SDL_ReleaseGPUTexture(impl_->dev, impl_->white_tex); impl_->white_tex = nullptr; }
    if (impl_->font_tex != nullptr) { SDL_ReleaseGPUTexture(impl_->dev, impl_->font_tex); impl_->font_tex = nullptr; }
    if (impl_->edram_tex != nullptr) { SDL_ReleaseGPUTexture(impl_->dev, impl_->edram_tex); impl_->edram_tex = nullptr; }
    if (impl_->prev_scene_tex != nullptr) { SDL_ReleaseGPUTexture(impl_->dev, impl_->prev_scene_tex); impl_->prev_scene_tex = nullptr; }
    if (impl_->present_offscreen != nullptr) { SDL_ReleaseGPUTexture(impl_->dev, impl_->present_offscreen); impl_->present_offscreen = nullptr; }
    if (impl_->ge_vb != nullptr) { SDL_ReleaseGPUBuffer(impl_->dev, impl_->ge_vb); impl_->ge_vb = nullptr; }
    if (impl_->post_vb != nullptr) { SDL_ReleaseGPUBuffer(impl_->dev, impl_->post_vb); impl_->post_vb = nullptr; }
    if (impl_->ui_vb != nullptr) { SDL_ReleaseGPUBuffer(impl_->dev, impl_->ui_vb); impl_->ui_vb = nullptr; }
    if (impl_->ge_xfer != nullptr) { SDL_ReleaseGPUTransferBuffer(impl_->dev, impl_->ge_xfer); impl_->ge_xfer = nullptr; }
    if (impl_->tex_xfer != nullptr) { SDL_ReleaseGPUTransferBuffer(impl_->dev, impl_->tex_xfer); impl_->tex_xfer = nullptr; }
    if (impl_->post_xfer != nullptr) { SDL_ReleaseGPUTransferBuffer(impl_->dev, impl_->post_xfer); impl_->post_xfer = nullptr; }
    if (impl_->ui_xfer != nullptr) { SDL_ReleaseGPUTransferBuffer(impl_->dev, impl_->ui_xfer); impl_->ui_xfer = nullptr; }
    if (impl_->window != nullptr) {
        SDL_ReleaseWindowFromGPUDevice(impl_->dev, impl_->window);
        impl_->window = nullptr;
    }
    SDL_DestroyGPUDevice(impl_->dev);
    impl_->dev = nullptr;
    impl_->active_scene_tex = nullptr;
    impl_->active_scene_w = static_cast<int>(kNativeW);
    impl_->active_scene_h = static_cast<int>(kNativeH);
    impl_->prev_scene_w = 0;
    impl_->prev_scene_h = 0;
    impl_->present_offscreen_w = 0;
    impl_->present_offscreen_h = 0;
    impl_->have_prev_scene = false;
    impl_->frame_swap_tex = nullptr;
    impl_->draw_serial = 0u;
    impl_->ge_vb_bytes = 0u;
    impl_->ui_vb_bytes = 0u;
    impl_->ge_xfer_bytes = 0u;
    impl_->tex_xfer_bytes = 0u;
    impl_->ui_xfer_bytes = 0u;
    impl_->supports_mailbox = false;
    impl_->supports_immediate = false;
    impl_->cur_present_mode = SDL_GPU_PRESENTMODE_VSYNC;
#endif
}

void SdlGpuBackend::update_settings(const HwGpuSettings &settings) {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    const bool tex_dirty = (settings_.xbrz_scale != settings.xbrz_scale) ||
                           (settings_.hd_textures != settings.hd_textures) ||
                           (settings_.prompt_style != settings.prompt_style);
    const bool vsync_dirty = (settings_.vsync != settings.vsync);
    settings_ = settings;
    settings_.internal_scale = std::clamp(settings_.internal_scale, 1, 4);
    tex_pack_.set_enabled(settings_.hd_textures);
    if (active()) {
        if (tex_dirty) {
            impl_->flush_queued_ge_draws();
            SDL_WaitForGPUIdle(impl_->dev);
            impl_->destroy_textures();
        }
        if (vsync_dirty && impl_->window != nullptr) {
            const SDL_GPUPresentMode mode = impl_->pick_present_mode(true, settings_.vsync);
            if (mode != impl_->cur_present_mode) {
                impl_->cur_present_mode = mode;
                SDL_SetGPUSwapchainParameters(impl_->dev, impl_->window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
            }
        }
    }
#else
    settings_ = settings;
#endif
}

void SdlGpuBackend::on_window_resized() {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    if (!active() || impl_->window == nullptr) return;
    int w = 1, h = 1;
    SDL_GetWindowSizeInPixels(impl_->window, &w, &h);
    out_w_ = std::max(w, 1);
    out_h_ = std::max(h, 1);
#endif
}

void SdlGpuBackend::apply_transfer(const psprecomp::GuestMemory &memory, const BlockTransfer &transfer) {
    (void)memory;
    (void)transfer;
}

void SdlGpuBackend::apply_draw(const psprecomp::GuestMemory &memory, const DrawCall &call) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)memory;
    (void)call;
#else
    if (!active() || call.vertices.empty() || call.target.color_address == 0u) return;
    const int scale = settings_.internal_scale;
    if (impl_->get_or_create_target(call.target.color_address, scale) == nullptr) return;

    const CachedVkTexture *tex = (!call.clear_mode && call.texture.enabled)
        ? impl_->fetch_texture(memory, call.texture, tex_pack_, settings_)
        : nullptr;
    const bool has_tex = (tex != nullptr && tex->tex != nullptr);

    const std::array<float, 16> mvp = call.through
        ? std::array<float, 16>{}
        : mul_mat4(call.projection, mul_mat4(call.view, call.world));

    const auto xform_vert = [&](const Vertex &src) -> SdlGeVertex {
        SdlGeVertex v{};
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

    const std::uint32_t vtx_start = static_cast<std::uint32_t>(impl_->queued_verts.size());
    const std::size_t count = call.indices.empty() ? call.vertices.size() : call.indices.size();
    const auto get_src_vtx = [&](std::size_t idx) -> const Vertex & {
        const std::size_t vi = call.indices.empty() ? idx : call.indices[idx];
        return call.vertices[std::min(vi, call.vertices.size() - 1u)];
    };

    SDL_GPUPrimitiveType topo = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    switch (call.primitive) {
    case PrimitiveType::Triangles:
        for (std::size_t i = 0; i + 2u < count; i += 3u) {
            impl_->queued_verts.push_back(xform_vert(get_src_vtx(i)));
            impl_->queued_verts.push_back(xform_vert(get_src_vtx(i + 1u)));
            impl_->queued_verts.push_back(xform_vert(get_src_vtx(i + 2u)));
        }
        break;
    case PrimitiveType::TriangleStrip:
        for (std::size_t i = 0; i + 2u < count; ++i) {
            impl_->queued_verts.push_back(xform_vert(get_src_vtx((i & 1u) ? (i + 1u) : i)));
            impl_->queued_verts.push_back(xform_vert(get_src_vtx((i & 1u) ? i : (i + 1u))));
            impl_->queued_verts.push_back(xform_vert(get_src_vtx(i + 2u)));
        }
        break;
    case PrimitiveType::TriangleFan:
        if (count >= 3u) {
            const SdlGeVertex v0 = xform_vert(get_src_vtx(0u));
            for (std::size_t i = 1u; i + 1u < count; ++i) {
                impl_->queued_verts.push_back(v0);
                impl_->queued_verts.push_back(xform_vert(get_src_vtx(i)));
                impl_->queued_verts.push_back(xform_vert(get_src_vtx(i + 1u)));
            }
        }
        break;
    case PrimitiveType::Sprites:
        for (std::size_t i = 0; i + 1u < count; i += 2u) {
            const SdlGeVertex a = xform_vert(get_src_vtx(i));
            const SdlGeVertex b = xform_vert(get_src_vtx(i + 1u));
            SdlGeVertex tl{a.x, a.y, b.z, b.w, a.u, a.v, b.col};
            SdlGeVertex tr{b.x, a.y, b.z, b.w, b.u, a.v, b.col};
            SdlGeVertex bl{a.x, b.y, b.z, b.w, a.u, b.v, b.col};
            SdlGeVertex br{b.x, b.y, b.z, b.w, b.u, b.v, b.col};
            impl_->queued_verts.push_back(tl); impl_->queued_verts.push_back(tr); impl_->queued_verts.push_back(bl);
            impl_->queued_verts.push_back(tr); impl_->queued_verts.push_back(br); impl_->queued_verts.push_back(bl);
        }
        break;
    case PrimitiveType::Lines:
        topo = SDL_GPU_PRIMITIVETYPE_LINELIST;
        for (std::size_t i = 0; i + 1u < count; i += 2u) {
            impl_->queued_verts.push_back(xform_vert(get_src_vtx(i)));
            impl_->queued_verts.push_back(xform_vert(get_src_vtx(i + 1u)));
        }
        break;
    case PrimitiveType::LineStrip:
        topo = SDL_GPU_PRIMITIVETYPE_LINESTRIP;
        for (std::size_t i = 0; i < count; ++i) impl_->queued_verts.push_back(xform_vert(get_src_vtx(i)));
        break;
    case PrimitiveType::Points:
        topo = SDL_GPU_PRIMITIVETYPE_POINTLIST;
        for (std::size_t i = 0; i < count; ++i) impl_->queued_verts.push_back(xform_vert(get_src_vtx(i)));
        break;
    }

    const std::uint32_t vtx_count = static_cast<std::uint32_t>(impl_->queued_verts.size()) - vtx_start;
    if (vtx_count == 0u) return;

    QueuedGeDraw d{};
    d.target_addr = call.target.color_address & 0x1FFFFFFFu;
    d.vertex_offset = vtx_start;
    d.vertex_count = vtx_count;
    d.topo = topo;
    const bool can_cull = !call.clear_mode && !call.through && call.culling_enabled && call.primitive != PrimitiveType::Sprites;
    d.cull = can_cull ? SDL_GPU_CULLMODE_BACK : SDL_GPU_CULLMODE_NONE;
    d.front_face = call.cull_clockwise ? SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE : SDL_GPU_FRONTFACE_CLOCKWISE;
    d.depth_test = !call.clear_mode && call.depth.test_enabled;
    d.depth_write = call.clear_mode ? ((call.clear_flags & 4u) != 0u) : call.depth.write_enabled;
    d.depth_func = map_vk_depth_func(call.clear_mode ? 1u : call.depth.function);
    d.blend_enabled = !call.clear_mode && call.blend.enabled;
    d.src_factor = call.blend.source_factor;
    d.dst_factor = call.blend.destination_factor;
    d.blend_eq = call.blend.equation;
    if (d.blend_enabled) {
        const std::uint32_t fx = (call.blend.source_factor == 10u) ? call.blend.fixed_source : call.blend.fixed_destination;
        d.blend_const = {
            static_cast<float>(fx & 0xFFu) / 255.0f,
            static_cast<float>((fx >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((fx >> 16u) & 0xFFu) / 255.0f,
            1.0f};
    }

    const int sx1 = static_cast<int>(std::clamp<std::uint32_t>(call.viewport.scissor_x1, 0u, kNativeW - 1u)) * scale;
    const int sy1 = static_cast<int>(std::clamp<std::uint32_t>(call.viewport.scissor_y1, 0u, kNativeH - 1u)) * scale;
    const int sx2 = static_cast<int>(std::clamp<std::uint32_t>(call.viewport.scissor_x2 + 1u, 1u, kNativeW)) * scale;
    const int sy2 = static_cast<int>(std::clamp<std::uint32_t>(call.viewport.scissor_y2 + 1u, 1u, kNativeH)) * scale;
    d.scissor = {sx1, sy1, std::max(1, sx2 - sx1), std::max(1, sy2 - sy1)};
    d.tex = has_tex ? tex->tex : nullptr;
    d.use_linear = has_tex && (settings_.texture_filter != 0) &&
                   (call.texture.mag_filter != 0u || call.texture.min_filter != 0u || tex->gpu_w != tex->orig_w);
    d.clamp_uv = (call.texture.wrap_s != 0u && call.texture.wrap_t != 0u);
    d.ubo.flags0[0] = has_tex ? 1u : 0u;
    d.ubo.flags0[1] = call.texture.function;
    d.ubo.flags0[2] = call.texture.alpha_from_texture ? 1u : 0u;
    d.ubo.flags0[3] = call.clear_mode ? 1u : 0u;
    d.ubo.flags1[0] = call.alpha_test.enabled ? 1u : 0u;
    d.ubo.flags1[1] = call.alpha_test.function;
    d.ubo.flags1[2] = call.alpha_test.reference;
    d.ubo.flags1[3] = call.alpha_test.mask;
    if (has_tex) {
        if (call.through) {
            d.ubo.tex_xform[0] = 1.0f / static_cast<float>(std::max(1, tex->orig_w));
            d.ubo.tex_xform[1] = 1.0f / static_cast<float>(std::max(1, tex->orig_h));
        } else {
            d.ubo.tex_xform[0] = call.texture.scale_u;
            d.ubo.tex_xform[1] = call.texture.scale_v;
            d.ubo.tex_xform[2] = call.texture.offset_u;
            d.ubo.tex_xform[3] = call.texture.offset_v;
        }
    }
    impl_->queued_draws.push_back(d);
#endif
}

void SdlGpuBackend::begin_display_frame(std::uint32_t fb_addr,
    const std::function<const std::uint32_t*()> &fallback) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)fb_addr; (void)fallback;
#else
    if (!active()) return;

    if (impl_->active_scene_tex != nullptr && impl_->active_scene_w > 0 && impl_->active_scene_h > 0) {
        if (impl_->prev_scene_tex == nullptr || impl_->prev_scene_w != impl_->active_scene_w ||
            impl_->prev_scene_h != impl_->active_scene_h) {
            if (impl_->prev_scene_tex != nullptr) SDL_ReleaseGPUTexture(impl_->dev, impl_->prev_scene_tex);
            SDL_GPUTextureCreateInfo ci{};
            ci.type = SDL_GPU_TEXTURETYPE_2D;
            ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
            ci.width = static_cast<Uint32>(impl_->active_scene_w);
            ci.height = static_cast<Uint32>(impl_->active_scene_h);
            ci.layer_count_or_depth = 1u;
            ci.num_levels = 1u;
            ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
            impl_->prev_scene_tex = SDL_CreateGPUTexture(impl_->dev, &ci);
            impl_->prev_scene_w = impl_->active_scene_w;
            impl_->prev_scene_h = impl_->active_scene_h;
        }
        if (impl_->prev_scene_tex != nullptr) {
            SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(impl_->dev);
            if (cb != nullptr) {
                SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
                SDL_GPUTextureLocation src_loc{impl_->active_scene_tex, 0, 0, 0, 0, 0};
                SDL_GPUTextureLocation dst_loc{impl_->prev_scene_tex, 0, 0, 0, 0, 0};
                SDL_CopyGPUTextureToTexture(cp, &src_loc, &dst_loc,
                    static_cast<Uint32>(impl_->active_scene_w), static_cast<Uint32>(impl_->active_scene_h), 1u, false);
                SDL_EndGPUCopyPass(cp);
                SDL_SubmitGPUCommandBuffer(cb);
                impl_->have_prev_scene = true;
            }
        }
    }

    // Snapshot the previous image before queued draws can reuse its render target.
    impl_->flush_queued_ge_draws();
    const std::uint32_t norm = fb_addr & 0x1FFFFFFFu;
    auto it = impl_->targets.find(norm);
    if (it != impl_->targets.end() && it->second.drawn_this_frame && it->second.color != nullptr) {
        impl_->active_scene_tex = it->second.color;
        impl_->active_scene_w = it->second.w;
        impl_->active_scene_h = it->second.h;
    } else if (impl_->edram_tex != nullptr) {
        (void)impl_->update_rgba_texture(impl_->edram_tex, fallback(), static_cast<int>(kNativeW), static_cast<int>(kNativeH));
        impl_->active_scene_tex = impl_->edram_tex;
        impl_->active_scene_w = static_cast<int>(kNativeW);
        impl_->active_scene_h = static_cast<int>(kNativeH);
    }

    for (auto &[addr, rt] : impl_->targets) {
        (void)addr;
        rt.drawn_this_frame = false;
    }
#endif
}

void SdlGpuBackend::render_scene_pass(float interp_t, int frame_gen_mode) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)interp_t; (void)frame_gen_mode;
#else
    if (!active() || impl_->window == nullptr) return;
    on_window_resized();

    if (impl_->present_offscreen == nullptr || impl_->present_offscreen_w != out_w_ || impl_->present_offscreen_h != out_h_) {
        if (impl_->present_offscreen != nullptr) SDL_ReleaseGPUTexture(impl_->dev, impl_->present_offscreen);
        SDL_GPUTextureCreateInfo ci{};
        ci.type = SDL_GPU_TEXTURETYPE_2D;
        ci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ci.width = static_cast<Uint32>(out_w_);
        ci.height = static_cast<Uint32>(out_h_);
        ci.layer_count_or_depth = 1u;
        ci.num_levels = 1u;
        ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
        impl_->present_offscreen = SDL_CreateGPUTexture(impl_->dev, &ci);
        impl_->present_offscreen_w = out_w_;
        impl_->present_offscreen_h = out_h_;
    }

    impl_->frame_cmd = SDL_AcquireGPUCommandBuffer(impl_->dev);
    if (impl_->frame_cmd == nullptr) return;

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
    const SdlPostVertex quad[6] = {
        {x0, y0, u0, v0}, {x1, y0, u1, v0}, {x0, y1, u0, v1},
        {x1, y0, u1, v0}, {x1, y1, u1, v1}, {x0, y1, u0, v1},
    };
    if (impl_->post_xfer == nullptr) {
        SDL_GPUTransferBufferCreateInfo tb{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, sizeof(quad), 0};
        impl_->post_xfer = SDL_CreateGPUTransferBuffer(impl_->dev, &tb);
    }
    if (impl_->post_xfer != nullptr) {
        if (void *p = SDL_MapGPUTransferBuffer(impl_->dev, impl_->post_xfer, true)) {
            std::memcpy(p, quad, sizeof(quad));
            SDL_UnmapGPUTransferBuffer(impl_->dev, impl_->post_xfer);
            SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(impl_->frame_cmd);
            SDL_GPUTransferBufferLocation loc{impl_->post_xfer, 0};
            SDL_GPUBufferRegion reg{impl_->post_vb, 0, sizeof(quad)};
            SDL_UploadToGPUBuffer(cp, &loc, &reg, true);
            SDL_EndGPUCopyPass(cp);
        }
    }

    SDL_GPUColorTargetInfo ci{};
    ci.texture = impl_->present_offscreen;
    ci.load_op = SDL_GPU_LOADOP_CLEAR;
    ci.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    ci.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(impl_->frame_cmd, &ci, 1u, nullptr);
    if (rp != nullptr && impl_->active_scene_tex != nullptr) {
        SDL_GPUViewport vp{0.0f, 0.0f, static_cast<float>(out_w_), static_cast<float>(out_h_), 0.0f, 1.0f};
        SDL_SetGPUViewport(rp, &vp);
        SDL_BindGPUGraphicsPipeline(rp, impl_->post_pipeline);
        SDL_GPUBufferBinding vbb{impl_->post_vb, 0};
        SDL_BindGPUVertexBuffers(rp, 0u, &vbb, 1u);

        SdlPostConstants pc{};
        pc.src_info[0] = 1.0f / static_cast<float>(std::max(1, impl_->active_scene_w));
        pc.src_info[1] = 1.0f / static_cast<float>(std::max(1, impl_->active_scene_h));
        pc.src_info[2] = static_cast<float>(impl_->active_scene_w);
        pc.src_info[3] = static_cast<float>(impl_->active_scene_h);
        pc.out_info[0] = dst_w;
        pc.out_info[1] = dst_h;
        pc.out_info[2] = static_cast<float>(settings_.shader_preset);
        pc.out_info[3] = (frame_gen_mode != 0 && impl_->have_prev_scene && impl_->prev_scene_w == impl_->active_scene_w &&
                          impl_->prev_scene_h == impl_->active_scene_h)
            ? std::clamp(interp_t, 0.0f, 1.0f) : 1.0f;
        pc.fsr_info[0] = static_cast<float>(settings_.texture_filter);
        pc.fsr_info[1] = static_cast<float>(frame_gen_mode);
        pc.fsr_info[2] = static_cast<float>(settings_.scaling_mode);
        pc.fsr_info[3] = (settings_.texture_filter == 3) ? 0.85f : (settings_.texture_filter == 4 ? 0.65f : 0.35f);
        SDL_PushGPUFragmentUniformData(impl_->frame_cmd, 0u, &pc, sizeof(pc));

        SDL_GPUSampler *samp = (settings_.texture_filter == 0)
            ? impl_->samp_nearest_clamp : impl_->samp_linear_clamp;
        SDL_GPUTextureSamplerBinding binds[2] = {
            {impl_->active_scene_tex, samp},
            {impl_->prev_scene_tex != nullptr ? impl_->prev_scene_tex : impl_->active_scene_tex, samp},
        };
        SDL_BindGPUFragmentSamplers(rp, 0u, binds, 2u);
        SDL_DrawGPUPrimitives(rp, 6u, 1u, 0u, 0u);
    }
    if (rp != nullptr) SDL_EndGPURenderPass(rp);
#endif
}

void SdlGpuBackend::begin_overlay(float ui_scale, float logical_w, float logical_h) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)ui_scale; (void)logical_w; (void)logical_h;
#else
    (void)ui_scale;
    if (!active()) return;
    impl_->ui_verts.clear();
    impl_->ui_logical_w = std::max(logical_w, 1.0f);
    impl_->ui_logical_h = std::max(logical_h, 1.0f);
#endif
}

void SdlGpuBackend::fill_rect(float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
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

void SdlGpuBackend::stroke_rect(float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    constexpr float t = 1.0f;
    fill_rect(x, y, w, t, r, g, b, a);
    fill_rect(x, y + h - t, w, t, r, g, b, a);
    fill_rect(x, y, t, h, r, g, b, a);
    fill_rect(x + w - t, y, t, h, r, g, b, a);
}

void SdlGpuBackend::draw_text(float x, float y, const char *text, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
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

void SdlGpuBackend::flush_overlay() {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    if (!active() || impl_->frame_cmd == nullptr || impl_->present_offscreen == nullptr) return;
    if (!impl_->ui_verts.empty()) {
        const std::uint32_t bytes = static_cast<std::uint32_t>(impl_->ui_verts.size() * sizeof(SdlUiVertex));
        if (impl_->ui_vb == nullptr || impl_->ui_vb_bytes < bytes) {
            if (impl_->ui_vb != nullptr) SDL_ReleaseGPUBuffer(impl_->dev, impl_->ui_vb);
            SDL_GPUBufferCreateInfo bi{SDL_GPU_BUFFERUSAGE_VERTEX, std::max(bytes, 512u * 1024u), 0};
            impl_->ui_vb = SDL_CreateGPUBuffer(impl_->dev, &bi);
            impl_->ui_vb_bytes = bi.size;
        }
        if (impl_->ui_xfer == nullptr || impl_->ui_xfer_bytes < bytes) {
            if (impl_->ui_xfer != nullptr) SDL_ReleaseGPUTransferBuffer(impl_->dev, impl_->ui_xfer);
            SDL_GPUTransferBufferCreateInfo tb{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, std::max(bytes, 512u * 1024u), 0};
            impl_->ui_xfer = SDL_CreateGPUTransferBuffer(impl_->dev, &tb);
            impl_->ui_xfer_bytes = tb.size;
        }
        if (impl_->ui_xfer != nullptr) {
            if (void *p = SDL_MapGPUTransferBuffer(impl_->dev, impl_->ui_xfer, true)) {
                std::memcpy(p, impl_->ui_verts.data(), bytes);
                SDL_UnmapGPUTransferBuffer(impl_->dev, impl_->ui_xfer);
                SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(impl_->frame_cmd);
                SDL_GPUTransferBufferLocation loc{impl_->ui_xfer, 0};
                SDL_GPUBufferRegion reg{impl_->ui_vb, 0, bytes};
                SDL_UploadToGPUBuffer(cp, &loc, &reg, true);
                SDL_EndGPUCopyPass(cp);
            }
        }

        SDL_GPUColorTargetInfo ci{};
        ci.texture = impl_->present_offscreen;
        ci.load_op = SDL_GPU_LOADOP_LOAD;
        ci.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(impl_->frame_cmd, &ci, 1u, nullptr);
        if (rp != nullptr) {
            SDL_GPUViewport vp{0.0f, 0.0f, static_cast<float>(out_w_), static_cast<float>(out_h_), 0.0f, 1.0f};
            SDL_SetGPUViewport(rp, &vp);
            SDL_BindGPUGraphicsPipeline(rp, impl_->ui_pipeline);
            SDL_GPUBufferBinding vbb{impl_->ui_vb, 0};
            SDL_BindGPUVertexBuffers(rp, 0u, &vbb, 1u);
            SDL_GPUTextureSamplerBinding tb_samp{impl_->font_tex, impl_->samp_nearest_clamp};
            SDL_BindGPUFragmentSamplers(rp, 0u, &tb_samp, 1u);
            SDL_DrawGPUPrimitives(rp, static_cast<Uint32>(impl_->ui_verts.size()), 1u, 0u, 0u);
            SDL_EndGPURenderPass(rp);
        }
    }
    impl_->ui_verts.clear();
#endif
}

bool SdlGpuBackend::uses_blocking_vsync() const noexcept {
#if defined(P2_HAS_SDL3) && defined(P2_HAS_VULKAN_GPU)
    return active() && (impl_->cur_present_mode == SDL_GPU_PRESENTMODE_VSYNC);
#else
    return false;
#endif
}

bool SdlGpuBackend::present(bool allow_vsync, bool nonblocking) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)allow_vsync; (void)nonblocking;
    return false;
#else
    if (!active() || impl_->frame_cmd == nullptr) return false;
    const SDL_GPUPresentMode mode = impl_->pick_present_mode(allow_vsync, settings_.vsync);
    if (mode != impl_->cur_present_mode && impl_->window != nullptr) {
        impl_->cur_present_mode = mode;
        SDL_SetGPUSwapchainParameters(impl_->dev, impl_->window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
    }
    SDL_GPUTexture *swap_tex = nullptr;
    Uint32 sw = 0, sh = 0;
    const auto acquire = nonblocking ? SDL_AcquireGPUSwapchainTexture : SDL_WaitAndAcquireGPUSwapchainTexture;
    if (acquire(impl_->frame_cmd, impl_->window, &swap_tex, &sw, &sh) &&
        swap_tex != nullptr && impl_->present_offscreen != nullptr) {
        SDL_GPUBlitInfo bi{};
        bi.source.texture = impl_->present_offscreen;
        bi.source.w = static_cast<Uint32>(impl_->present_offscreen_w);
        bi.source.h = static_cast<Uint32>(impl_->present_offscreen_h);
        bi.destination.texture = swap_tex;
        bi.destination.w = sw;
        bi.destination.h = sh;
        bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
        bi.filter = (settings_.texture_filter == 0) ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
        SDL_BlitGPUTexture(impl_->frame_cmd, &bi);
    }
    const bool submitted = SDL_SubmitGPUCommandBuffer(impl_->frame_cmd);
    impl_->frame_cmd = nullptr;
    return submitted && swap_tex != nullptr && impl_->present_offscreen != nullptr;
#endif
}

bool SdlGpuBackend::capture_backbuffer_rgba(std::vector<std::uint32_t> &out_rgba, int &out_w, int &out_h) {
#if !defined(P2_HAS_SDL3) || !defined(P2_HAS_VULKAN_GPU)
    (void)out_rgba; (void)out_w; (void)out_h;
    return false;
#else
    if (!active() || impl_->present_offscreen == nullptr) return false;
    // Submit pending offscreen passes first if open, then re-acquire on present? Even cleaner:
    // download after flushing any open command buffer by submitting it cleanly with a fence!
    const bool had_open_cmd = (impl_->frame_cmd != nullptr);
    if (had_open_cmd) {
        SDL_GPUTexture *swap_tex = nullptr;
        Uint32 sw = 0, sh = 0;
        if (SDL_WaitAndAcquireGPUSwapchainTexture(impl_->frame_cmd, impl_->window, &swap_tex, &sw, &sh) &&
            swap_tex != nullptr) {
            SDL_GPUBlitInfo bi{};
            bi.source.texture = impl_->present_offscreen;
            bi.source.w = static_cast<Uint32>(impl_->present_offscreen_w);
            bi.source.h = static_cast<Uint32>(impl_->present_offscreen_h);
            bi.destination.texture = swap_tex;
            bi.destination.w = sw;
            bi.destination.h = sh;
            bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
            bi.filter = SDL_GPU_FILTER_LINEAR;
            SDL_BlitGPUTexture(impl_->frame_cmd, &bi);
        }
        SDL_SubmitGPUCommandBuffer(impl_->frame_cmd);
        impl_->frame_cmd = nullptr;
    }

    out_w = impl_->present_offscreen_w;
    out_h = impl_->present_offscreen_h;
    const std::uint32_t bytes = static_cast<std::uint32_t>(out_w) * static_cast<std::uint32_t>(out_h) * 4u;
    SDL_GPUTransferBufferCreateInfo tb{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes, 0};
    SDL_GPUTransferBuffer *dl = SDL_CreateGPUTransferBuffer(impl_->dev, &tb);
    if (dl == nullptr) return false;

    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(impl_->dev);
    if (cb == nullptr) {
        SDL_ReleaseGPUTransferBuffer(impl_->dev, dl);
        return false;
    }
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTextureRegion src_reg{impl_->present_offscreen, 0, 0, 0, 0, 0, static_cast<Uint32>(out_w), static_cast<Uint32>(out_h), 1};
    SDL_GPUTextureTransferInfo dst_info{dl, 0, static_cast<Uint32>(out_w), static_cast<Uint32>(out_h)};
    SDL_DownloadFromGPUTexture(cp, &src_reg, &dst_info);
    SDL_EndGPUCopyPass(cp);
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
    SDL_WaitForGPUFences(impl_->dev, true, &fence, 1u);
    SDL_ReleaseGPUFence(impl_->dev, fence);

    bool ok = false;
    if (void *p = SDL_MapGPUTransferBuffer(impl_->dev, dl, false)) {
        out_rgba.resize(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h));
        std::memcpy(out_rgba.data(), p, bytes);
        SDL_UnmapGPUTransferBuffer(impl_->dev, dl);
        ok = true;
    }
    SDL_ReleaseGPUTransferBuffer(impl_->dev, dl);
    return ok;
#endif
}

} // namespace p2_psp::gpu
