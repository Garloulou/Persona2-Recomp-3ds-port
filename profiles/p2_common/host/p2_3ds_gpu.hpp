#pragma once

#include "p2_ge_state.hpp"

#include <cstdint>

namespace p2_psp {

// PICA200 (citro3d) hardware GPU backend for Nintendo 3DS.
// Consumes decoded DrawCall / BlockTransfer commands directly from GeState,
// rendering into a 240x400 C3D_RenderTarget and presenting via GX DisplayTransfer.
class CtrGpuBackend {
public:
    CtrGpuBackend() = default;
    ~CtrGpuBackend();

    CtrGpuBackend(const CtrGpuBackend &) = delete;
    CtrGpuBackend &operator=(const CtrGpuBackend &) = delete;

    [[nodiscard]] bool active() const noexcept;
    bool initialize();
    void shutdown();

    void apply_transfer(psprecomp::GuestMemory &memory, const gpu::BlockTransfer &transfer);
    void apply_draw(psprecomp::GuestMemory &memory, const gpu::DrawCall &call);
    void present(std::uint32_t fb_addr);

private:
    struct Impl;
    Impl *impl_{};
    friend bool ctr_gpu_upload_mpeg_yuv(std::uint32_t vram_addr, int width, int height,
        const std::uint8_t *y, int y_stride, const std::uint8_t *u, const std::uint8_t *v, int uv_stride);
    friend void ctr_gpu_clear_mpeg_tex();
};

bool ctr_gpu_upload_mpeg_yuv(std::uint32_t vram_addr, int width, int height,
    const std::uint8_t *y, int y_stride, const std::uint8_t *u, const std::uint8_t *v, int uv_stride);
void ctr_gpu_clear_mpeg_tex();

} // namespace p2_psp
