#pragma once

#include "p2_ge_state.hpp"

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace p2_psp {

inline constexpr std::uint32_t kPspWidth = 480u;
inline constexpr std::uint32_t kPspHeight = 272u;

class SoftwareGpu {
public:
    SoftwareGpu();

    gpu::GeState &ge() noexcept { return ge_; }
    [[nodiscard]] const gpu::GeState &ge() const noexcept { return ge_; }

    void attach(psprecomp::GuestMemory &memory, bool rasterize);
    void set_rasterize(bool enabled) noexcept { rasterize_ = enabled; }

    void apply_transfer(psprecomp::GuestMemory &memory, const gpu::BlockTransfer &transfer);
    void apply_draw(psprecomp::GuestMemory &memory, const gpu::DrawCall &call);

    void extract_framebuffer_rgba(const psprecomp::GuestMemory &memory, std::uint32_t address, std::uint32_t stride,
        std::uint32_t format, std::vector<std::uint32_t> &out_pixels) const;

private:
    struct CachedTexture {
        std::uint16_t width{};
        std::uint16_t height{};
        std::vector<std::uint32_t> pixels;
        std::uint64_t last_used{};
    };

    struct ScreenVertex {
        float x{};
        float y{};
        float z{};
        float inv_w{1.0f};
        float u{};
        float v{};
        std::array<float, 4> color{1.0f, 1.0f, 1.0f, 1.0f};
    };

    struct TargetSurface {
        psprecomp::GuestMemory *memory{};
        const gpu::RenderTarget *target{};
        std::uint8_t *fb_base{};
        std::uint16_t *depth{};
        std::uint32_t stride{512u};
        std::uint32_t format{3u};
        std::uint32_t bpp{4u};
    };

    const CachedTexture *fetch_texture(const psprecomp::GuestMemory &memory, const gpu::TextureState &tex);
    template <bool HasTex, bool Through, bool DepthTest, int BlendMode>
    void raster_triangle_t(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
        const ScreenVertex &a, const ScreenVertex &b, const ScreenVertex &c);
    template <bool HasTex, bool Through, bool DepthTest, int BlendMode>
    void raster_sprite_t(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
        const ScreenVertex &a, const ScreenVertex &b);
    void raster_triangle(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
        const ScreenVertex &a, const ScreenVertex &b, const ScreenVertex &c);
    void raster_sprite(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
        const ScreenVertex &a, const ScreenVertex &b);
    void raster_line(const TargetSurface &surf, const gpu::DrawCall &call, const CachedTexture *tex,
        const ScreenVertex &a, const ScreenVertex &b);

    gpu::GeState ge_;
    bool rasterize_{true};
    std::vector<std::uint16_t> depth_buffer_;
    std::unordered_map<std::uint64_t, CachedTexture> textures_;
    std::uint64_t serial_{};
    std::vector<ScreenVertex> screen_verts_;
};

} // namespace p2_psp
