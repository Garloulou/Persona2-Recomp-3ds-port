#pragma once

#include <cstdint>
#include <vector>

namespace p2_psp {

/// Estimates 16x16 block motion vectors and synthesizes an intermediate RGBA32 frame
/// between `prev` and `curr` (`width` x `height`) at interpolation factor `t` in (0, 1).
class FrameInterpolator {
public:
    void prepare_motion(const std::uint32_t *prev, const std::uint32_t *curr, int width, int height);
    void synthesize(const std::uint32_t *prev, const std::uint32_t *curr, int width, int height, float t,
        std::vector<std::uint32_t> &out) const;

private:
    struct BlockMv {
        std::int8_t dx{};
        std::int8_t dy{};
    };

    int width_{};
    int height_{};
    int blocks_x_{};
    int blocks_y_{};
    bool scene_cut_{false};
    std::vector<BlockMv> mvs_;
};

/// Multi-threaded AMD FidelityFX Super Resolution 1.0 (EASU + RCAS) software upscaler
/// for crisp edge-adaptive JRPG upscaling without GPU-shader backend dependencies.
class Fsr1Upscaler {
public:
    Fsr1Upscaler();
    ~Fsr1Upscaler();

    Fsr1Upscaler(const Fsr1Upscaler &) = delete;
    Fsr1Upscaler &operator=(const Fsr1Upscaler &) = delete;

    /// Upscales `src` (`src_w` x `src_h` RGBA32) into `out` (`dst_w` x `dst_h` RGBA32).
    /// `sharpness` controls RCAS strength in [0.0, 1.0].
    void upscale(const std::uint32_t *src, int src_w, int src_h, std::vector<std::uint32_t> &out, int dst_w, int dst_h,
        float sharpness = 0.75f);

private:
    struct Impl;
    Impl *impl_{};
    std::vector<std::uint32_t> easu_buf_;
};

} // namespace p2_psp
