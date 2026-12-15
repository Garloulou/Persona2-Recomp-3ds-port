#pragma once

#include <cstdint>
#include <vector>

namespace p2_psp::gpu {

enum class TextureScalerMode : int {
    Off = 0,
    Xbrz2x = 2,
    Xbrz3x = 3,
    Xbrz4x = 4,
    Mmpx2x = 5,
    Eagle2x = 6,
};

// Multi-scale xBRZ (2x, 3x, 4x) edge-directed pixel-art scaler for RGBA8888
// images (red in the low byte, alpha in the high byte).
void upscale_xbrz(const std::uint32_t *src, int width, int height, int scale, std::vector<std::uint32_t> &dst);

// MMPX 2x style-preserving pixel-art scaler (McGuire & Gagiu, 2021).
void upscale_mmpx_2x(const std::uint32_t *src, int width, int height, std::vector<std::uint32_t> &dst);

// Eagle 2x smooth diagonal pixel-art scaler.
void upscale_eagle_2x(const std::uint32_t *src, int width, int height, std::vector<std::uint32_t> &dst);

// Built-in HD Detail 2x scaler (Catmull-Rom + adaptive micro-detail sharpen) for photoreal/3D textures.
void upscale_hd_detail_2x(const std::uint32_t *src, int width, int height, std::vector<std::uint32_t> &dst);

// Dispatches any supported 2D texture scaler and writes the resulting dimensions.
void upscale_texture_2d(const std::uint32_t *src, int width, int height, int mode,
    std::vector<std::uint32_t> &dst, int &out_width, int &out_height);

} // namespace p2_psp::gpu
