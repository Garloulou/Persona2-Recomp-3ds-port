#include "p2_prompt_glyphs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace p2_psp::gpu {
namespace {

// Crisp 7x9 centered bitmap glyphs for 'A', 'B', 'X', 'Y', and PlayStation icons inside a 16x16 circle badge.
constexpr std::array<std::uint8_t, 9> kLetterA{{
    0b0011100,
    0b0110110,
    0b1100011,
    0b1100011,
    0b1111111,
    0b1100011,
    0b1100011,
    0b1100011,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kLetterB{{
    0b1111110,
    0b1100011,
    0b1100011,
    0b1111110,
    0b1100011,
    0b1100011,
    0b1100011,
    0b1111110,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kLetterX{{
    0b1100011,
    0b1100011,
    0b0110110,
    0b0011100,
    0b0011100,
    0b0110110,
    0b1100011,
    0b1100011,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kLetterY{{
    0b1100011,
    0b1100011,
    0b0110110,
    0b0011100,
    0b0011100,
    0b0011100,
    0b0011100,
    0b0011100,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kPsCross{{
    0b0000000,
    0b1100011,
    0b0110110,
    0b0011100,
    0b0110110,
    0b1100011,
    0b0000000,
    0b0000000,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kPsCircle{{
    0b0011100,
    0b0110110,
    0b1100011,
    0b1100011,
    0b1100011,
    0b0110110,
    0b0011100,
    0b0000000,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kPsSquare{{
    0b1111111,
    0b1100011,
    0b1100011,
    0b1100011,
    0b1100011,
    0b1100011,
    0b1111111,
    0b0000000,
    0b0000000,
}};

constexpr std::array<std::uint8_t, 9> kPsTriangle{{
    0b0001000,
    0b0011100,
    0b0110110,
    0b0100010,
    0b1100011,
    0b1111111,
    0b0000000,
    0b0000000,
    0b0000000,
}};

[[nodiscard]] bool cell_matches_alpha_count(const std::uint32_t *rgba, int width, int row, int col, int min_px, int max_px) noexcept {
    int count = 0;
    for (int y = 0; y < 16; ++y) {
        const std::uint32_t *src = rgba + static_cast<std::size_t>(row * 16 + y) * static_cast<std::size_t>(width) +
                                   static_cast<std::size_t>(col * 16);
        for (int x = 0; x < 16; ++x) {
            if (((src[x] >> 24u) & 0xFFu) > 128u) ++count;
        }
    }
    return count >= min_px && count <= max_px;
}

// A glyph of the symbol font sits inside its 16x16 cell, while a character sprite runs across cell edges.
// The opaque pixel counts alone also match some 256x256 character sprite sheets of Innocent Sin, which then
// got the button badges painted over the sprites (green and pink squares next to characters).
[[nodiscard]] bool cell_border_clear(const std::uint32_t *rgba, int width, int row, int col) noexcept {
    int opaque = 0;
    for (int y = 0; y < 16; ++y) {
        const std::uint32_t *src = rgba + static_cast<std::size_t>(row * 16 + y) * static_cast<std::size_t>(width) +
                                   static_cast<std::size_t>(col * 16);
        for (int x = 0; x < 16; ++x) {
            if (y != 0 && y != 15 && x != 0 && x != 15) continue;
            if (((src[x] >> 24u) & 0xFFu) > 128u) ++opaque;
        }
    }
    return opaque <= 2;
}

void draw_badge_cell(std::uint32_t *rgba, int width, int row, int col,
    const std::array<std::uint8_t, 9> &glyph, std::uint32_t badge_rgb, std::uint32_t fg_rgb, bool filled_badge) noexcept {
    const int ox = col * 16;
    const int oy = row * 16;
    constexpr float cx = 7.5f;
    constexpr float cy = 7.5f;
    for (int y = 0; y < 16; ++y) {
        std::uint32_t *dst = rgba + static_cast<std::size_t>(oy + y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(ox);
        for (int x = 0; x < 16; ++x) {
            const float dx = static_cast<float>(x) - cx;
            const float dy = static_cast<float>(y) - cy;
            const float r = std::sqrt(dx * dx + dy * dy);
            if (r > 7.2f) {
                dst[x] = 0x00FFFFFFu;
                continue;
            }
            bool is_glyph = false;
            const int gx = x - 4;
            const int gy = y - 4;
            if (gx >= 0 && gx < 7 && gy >= 0 && gy < 9) {
                is_glyph = ((glyph[static_cast<std::size_t>(gy)] >> (6 - gx)) & 1u) != 0u;
            }
            if (is_glyph) {
                dst[x] = 0xFF000000u | (fg_rgb & 0x00FFFFFFu);
            } else if (filled_badge) {
                const std::uint8_t alpha = r <= 6.2f ? 255u : static_cast<std::uint8_t>(std::clamp((7.2f - r) * 255.0f, 0.0f, 255.0f));
                dst[x] = (static_cast<std::uint32_t>(alpha) << 24u) | (badge_rgb & 0x00FFFFFFu);
            } else if (r >= 5.5f) {
                dst[x] = 0xFF000000u | (badge_rgb & 0x00FFFFFFu);
            } else {
                dst[x] = 0xD0141822u;
            }
        }
    }
}

} // namespace

bool patch_in_game_button_prompts(std::vector<std::uint32_t> &rgba, int width, int height, PromptStyle style) {
    if (style == PromptStyle::PspClassic || width != 256 || height != 256 || rgba.size() < 256u * 256u) {
        return false;
    }
    // Signature match for Persona 2's 16x16 symbol font atlas:
    // (3,14)=Cross(40px), (5,11)=Circle(41px), (6,0)=Square(44px), (6,2)=Triangle(33px).
    const bool matches =
        cell_matches_alpha_count(rgba.data(), width, 3, 14, 24, 72) &&
        cell_matches_alpha_count(rgba.data(), width, 5, 11, 24, 72) &&
        cell_matches_alpha_count(rgba.data(), width, 6, 0,  28, 76) &&
        cell_matches_alpha_count(rgba.data(), width, 6, 2,  20, 64) &&
        cell_border_clear(rgba.data(), width, 3, 14) && cell_border_clear(rgba.data(), width, 5, 11) &&
        cell_border_clear(rgba.data(), width, 6, 0) && cell_border_clear(rgba.data(), width, 6, 2);
    if (!matches) return false;

    // Color values are ABGR (R in low byte).
    switch (style) {
    case PromptStyle::Xbox:
        draw_badge_cell(rgba.data(), width, 3, 14, kLetterA, 0x0048C848u, 0x00FFFFFFu, true);  // Green A (Cross)
        draw_badge_cell(rgba.data(), width, 5, 11, kLetterB, 0x004848E8u, 0x00FFFFFFu, true);  // Red B (Circle)
        draw_badge_cell(rgba.data(), width, 6, 0,  kLetterX, 0x00E87838u, 0x00FFFFFFu, true);  // Blue X (Square)
        draw_badge_cell(rgba.data(), width, 6, 2,  kLetterY, 0x0030D0F0u, 0x00181818u, true);  // Yellow Y (Triangle)
        return true;
    case PromptStyle::NintendoSwitch:
        draw_badge_cell(rgba.data(), width, 3, 14, kLetterB, 0x005252E8u, 0x00FFFFFFu, true);  // B at South (Confirm)
        draw_badge_cell(rgba.data(), width, 5, 11, kLetterA, 0x0048C848u, 0x00FFFFFFu, true);  // A at East (Back)
        draw_badge_cell(rgba.data(), width, 6, 0,  kLetterY, 0x00E88830u, 0x00FFFFFFu, true);  // Y at West (Square)
        draw_badge_cell(rgba.data(), width, 6, 2,  kLetterX, 0x0038D0F0u, 0x00181818u, true);  // X at North (Triangle)
        return true;
    case PromptStyle::PlayStation:
        draw_badge_cell(rgba.data(), width, 3, 14, kPsCross,    0x00F59E5Cu, 0x00FFE8D6u, false); // DualSense/DS Blue Cross
        draw_badge_cell(rgba.data(), width, 5, 11, kPsCircle,   0x006666FFu, 0x00E8E8FFu, false); // Coral Circle
        draw_badge_cell(rgba.data(), width, 6, 0,  kPsSquare,   0x00D880E8u, 0x00FBE8FFu, false); // Pink Square
        draw_badge_cell(rgba.data(), width, 6, 2,  kPsTriangle, 0x0090E058u, 0x00E8FFE8u, false); // Mint Triangle
        return true;
    default:
        return false;
    }
}

} // namespace p2_psp::gpu
