#pragma once

#include <cstdint>
#include <vector>

namespace p2_psp::gpu {

enum class PromptStyle : int {
    PspClassic = 0,     // Keep original PSP Triangle/Circle/Cross/Square symbols
    PlayStation = 1,    // Enhanced DualShock / DualSense colored symbols
    Xbox = 2,           // Xbox A / B / X / Y circular prompt glyphs
    NintendoSwitch = 3, // Nintendo Switch B / A / Y / X circular prompt glyphs
};

// Detects Persona 2's 256x256 system font/symbol atlas (00000000c2fc1c17da8f3a05 pattern)
// and dynamically patches the 16x16 Cross (3,14), Circle (5,11), Square (6,0), and
// Triangle (6,2) prompt cells to match the active controller prompt style.
// Safe no-op for non-font textures and when style == PromptStyle::PspClassic.
bool patch_in_game_button_prompts(std::vector<std::uint32_t> &rgba, int width, int height, PromptStyle style);

} // namespace p2_psp::gpu
