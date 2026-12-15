#pragma once

#include "p2_d3d11_gpu.hpp"
#include "p2_ge_state.hpp"
#include "p2_texture_pack.hpp"
#include "psprecomp/guest_memory.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct SDL_Window;

namespace p2_psp::gpu {

enum class SdlGpuDriver { Vulkan, Direct3D12 };

// Shared rendering through SDL's Vulkan and native Direct3D 12 drivers.
class SdlGpuBackend {
public:
    SdlGpuBackend();
    ~SdlGpuBackend();

    bool initialize(SDL_Window *window, const std::string &game_title, const HwGpuSettings &settings,
        SdlGpuDriver driver);
    void shutdown();
    [[nodiscard]] bool active() const noexcept;

    void update_settings(const HwGpuSettings &settings);
    void on_window_resized();

    void apply_draw(const psprecomp::GuestMemory &memory, const DrawCall &call);
    void apply_transfer(const psprecomp::GuestMemory &memory, const BlockTransfer &transfer);

    void begin_display_frame(std::uint32_t fb_addr,
        const std::function<const std::uint32_t*()> &fallback);
    void render_scene_pass(float interp_t, int frame_gen_mode);

    void begin_overlay(float ui_scale, float logical_w, float logical_h);
    void fill_rect(float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a);
    void stroke_rect(float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a);
    void draw_text(float x, float y, const char *text, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a);
    void flush_overlay();
    bool present(bool allow_vsync = true, bool nonblocking = false);
    bool capture_backbuffer_rgba(std::vector<std::uint32_t> &out_rgba, int &out_w, int &out_h);

    [[nodiscard]] int output_width() const noexcept { return out_w_; }
    [[nodiscard]] int output_height() const noexcept { return out_h_; }
    [[nodiscard]] std::size_t hd_texture_count() const noexcept { return tex_pack_.entry_count(); }
    [[nodiscard]] bool uses_blocking_vsync() const noexcept;

private:
    struct Impl;
    Impl *impl_{};
    TexturePackManager tex_pack_;
    HwGpuSettings settings_{};
    int out_w_{960};
    int out_h_{544};
};

} // namespace p2_psp::gpu
