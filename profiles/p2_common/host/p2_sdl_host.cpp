#include "p2_frame_timing.hpp"
#include "p2_sdl_host.hpp"
#if !defined(__3DS__)
#include "p2_discord_rpc.hpp"
#endif
#include "p2_hle.hpp"
#include "p2_kernel.hpp"
#include "p2_prompt_glyphs.hpp"
#if defined(__3DS__)
#include "p2_3ds_host.hpp"
#endif

#if defined(P2_HAS_SDL3)
#include <SDL3/SDL.h>
#if defined(P2_ANDROID_APP)
#include <jni.h>
#endif
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace p2_psp {
namespace {

constexpr int kGuestAudioRate = 44100;
#if defined(P2_HAS_D3D12_GPU)
constexpr int kGpuBackendCount = 4;
#else
constexpr int kGpuBackendCount = 3;
#endif

struct ResolutionPreset {
    int w;
    int h;
    const char *label;
};

constexpr std::array<ResolutionPreset, 6> kResolutions{{
    {480, 272, "480x272 (1x Native)"},
    {960, 544, "960x544 (2x PSP)"},
    {1280, 720, "1280x720 (720p HD)"},
    {1440, 816, "1440x816 (3x PSP)"},
    {1920, 1080, "1920x1080 (1080p FHD)"},
    {2560, 1440, "2560x1440 (1440p QHD)"},
}};

constexpr int kTab0ItemCount = 13;
constexpr int kTab1ItemCount = 14;
constexpr int kControlsVisibleRows = 10;
constexpr int kTab2ItemCount = kGameActionCount + 2; // 16 actions + Reset Controls + Save & Back
constexpr int kCheatsVisibleRows = 10;

constexpr std::array<const char *, kTab0ItemCount> kTab0Labels{{
    "GPU Backend",
    "Internal Res",
    "HD Textures",
    "2D Filter",
    "Post Shader",
    "Window Res",
    "Window Mode",
    "Scaling",
    "Upscaler / FSR",
    "Frame Gen",
    "Display FPS",
    "Reset Defaults",
    "Resume Game",
}};

constexpr std::array<const char *, kTab1ItemCount> kTab1Labels{{
    "Game Sim Speed",
    "VSync",
    "FPS Overlay",
    "Prompt Style",
    "Control Hints",
    "Audio Quality",
    "Audio Volume",
    "Mute Audio",
    "Auto-Save",
    "Auto-Resume",
    "Discord RPC",
    "Quick-Save (F5)",
    "Resume Save (F9)",
    "Resume Game",
}};

constexpr float kPanelW = 442.0f;
constexpr float kPanelH = 266.0f;

[[nodiscard]] std::int64_t steady_now_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

[[nodiscard]] int wrap_index(int val, int delta, int count) noexcept {
    const int next = (val + delta) % count;
    return next < 0 ? next + count : next;
}

[[nodiscard]] const char *gpu_backend_label(int backend) noexcept {
    switch (backend) {
    case 3: return "Direct3D 12 (Hardware)";
    case 2: return "Vulkan (Hardware)";
    case 1: return "Direct3D 11 (Hardware)";
    case 0:
    default: return "Software (CPU)";
    }
}

[[nodiscard]] const char *gpu_backend_tag(int backend) noexcept {
    switch (backend) {
    case 3: return "D3D12";
    case 2: return "Vulkan";
    case 1: return "D3D11";
    default: return "Software";
    }
}

[[nodiscard]] const char *internal_res_label(int scale) noexcept {
    switch (scale) {
    case 1: return "1x (480x272)";
    case 2: return "2x (960x544)";
    case 4: return "4x (1920x1080)";
    case 3:
    default: return "3x (1440x816)";
    }
}

[[nodiscard]] const char *xbrz_label(int mode) noexcept {
    switch (mode) {
    case 2: return "2xBRZ (Crisp)";
    case 3: return "3xBRZ (Smooth)";
    case 4: return "4xBRZ (Ultra)";
    case 5: return "MMPX 2x (Pixel Art)";
    case 6: return "Eagle 2x (Bevel)";
    case 0:
    default: return "Off";
    }
}

[[nodiscard]] const char *shader_label(int preset) noexcept {
    switch (preset) {
    case 1: return "FXAA Smooth";
    case 2: return "Persona Vibrance";
    case 3: return "CRT Scanlines";
    case 4: return "Crisp Bloom";
    case 5: return "Cel Ink Outline";
    case 6: return "PSP Handheld LCD";
    case 7: return "Warm Retro Film";
    case 8: return "CAS Adaptive Sharpen";
    case 0:
    default: return "Off";
    }
}

[[nodiscard]] const char *scaling_label(int mode) noexcept {
    switch (mode) {
    case 1: return "Integer Scale";
    case 2: return "Stretch (Fill)";
    case 3: return "16:9 Fill (Crop)";
    case 0:
    default: return "Aspect Fit";
    }
}

[[nodiscard]] const char *upscaler_label(int mode) noexcept {
    switch (mode) {
    case 0: return "Nearest (Crisp)";
    case 1: return "Linear (Smooth)";
    case 2: return "FSR 1.0 (Balanced)";
    case 3: return "FSR 1.0 (Ultra Crisp)";
    case 4:
    default: return "FSR 3.0 (Temporal)";
    }
}

[[nodiscard]] const char *frame_gen_label(int mode) noexcept {
    switch (mode) {
    case 0: return "Off";
    case 2: return "Blend Smooth";
    case 1:
    default: return "FSR 3 Motion FG";
    }
}

[[nodiscard]] const char *framerate_label(int mode) noexcept {
    switch (mode) {
    case 1: return "60 FPS";
    case 2: return "120 FPS";
    case 3: return "Unlocked";
    case 0:
    default: return "30 FPS (Native)";
    }
}

[[nodiscard]] const char *framerate_title_tag(int mode) noexcept {
    switch (mode) {
    case 1: return "60 Hz";
    case 2: return "120 Hz";
    case 3: return "Unlocked";
    case 0:
    default: return "30 Hz";
    }
}

[[nodiscard]] const char *prompt_style_label(int style, ControllerFamily detected) noexcept {
    switch (style) {
    case 1: return "PlayStation (DS/Sense)";
    case 2: return "Xbox (A/B/X/Y)";
    case 3: return "Switch (B/A/Y/X)";
    case 4: return "PSP Original";
    case 0:
    default:
        switch (detected) {
        case ControllerFamily::Xbox: return "Auto (Xbox)";
        case ControllerFamily::NintendoSwitch: return "Auto (Switch)";
        case ControllerFamily::PlayStation: return "Auto (DualSense)";
        default: return "Auto (Keyboard/PSP)";
        }
    }
}

[[nodiscard]] const char *autosave_mode_label(int mode) noexcept {
    switch (mode) {
    case 0: return "Off";
    case 1: return "Every 30s + Exit";
    case 3: return "Every 2m + Exit";
    case 4: return "On Exit Only";
    case 2:
    default: return "Every 60s + Exit";
    }
}

[[nodiscard]] int autosave_interval_seconds(int mode) noexcept {
    switch (mode) {
    case 1: return 30;
    case 2: return 60;
    case 3: return 120;
    default: return 0;
    }
}

[[nodiscard]] const char *autosave_resume_label(int mode) noexcept {
    switch (mode) {
    case 1: return "Auto-Load Launch";
    case 2: return "Manual Only";
    case 0:
    default: return "Banner Prompt";
    }
}

struct MenuLayout {
    float panel_x{};
    float panel_y{};
    float panel_w{kPanelW};
    float panel_h{kPanelH};
    float tab_x[4]{};
    float tab_y{};
    float tab_w{101.0f};
    float tab_h{15.0f};
    float row_x{};
    float row_y0{};
    float row_w{};
    float row_step{14.3f};
    float row_h{13.0f};
    float close_x{};
    float close_y{};
    float close_w{18.0f};
    float close_h{14.0f};
    float pill_x{};
    float pill_y{6.0f};
    float pill_w{116.0f};
    float pill_h{16.0f};
};

[[nodiscard]] MenuLayout compute_layout(float lw, float lh) noexcept {
    MenuLayout m{};
    m.panel_x = (lw - m.panel_w) * 0.5f;
    m.panel_y = (lh - m.panel_h) * 0.5f;
    m.tab_x[0] = m.panel_x + 12.0f;
    m.tab_x[1] = m.panel_x + 117.0f;
    m.tab_x[2] = m.panel_x + 222.0f;
    m.tab_x[3] = m.panel_x + 327.0f;
    m.tab_y = m.panel_y + 25.0f;
    m.row_x = m.panel_x + 12.0f;
    m.row_y0 = m.panel_y + 44.0f;
    m.row_w = m.panel_w - 24.0f;
    m.close_x = m.panel_x + m.panel_w - 26.0f;
    m.close_y = m.panel_y + 5.0f;
    m.pill_x = std::max(6.0f, lw - m.pill_w - 6.0f);
    return m;
}

[[nodiscard]] bool point_in_rect(float px, float py, float x, float y, float w, float h) noexcept {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
}

#if defined(P2_ANDROID_APP)
struct TouchButton {
    float x, y, w, h;
    std::uint32_t mask;
    const char *label;
};

auto mobile_buttons(float w, float h, int size, bool left_handed) {
    constexpr float step = 32.0f;
    constexpr float pad = 36.0f;
    constexpr float face = 35.0f;
    constexpr float edge = 16.0f;
    const float bottom = h - 17.0f;
    const float left = edge + step;
    const float right = w - edge - step - face;
    const float middle = bottom - pad - step;
    std::array<TouchButton, 13> buttons{{
        {left,middle-step,pad,pad,psp_button::kUp,"^"},
        {left+(left_handed ? step : -step),middle,pad,pad,psp_button::kLeft,"<"},
        {left+(left_handed ? -step : step),middle,pad,pad,psp_button::kRight,">"},
        {left,middle+step,pad,pad,psp_button::kDown,"v"},
        {right,middle-step,face,face,psp_button::kTriangle,"TRI"},
        {right-step,middle,face,face,psp_button::kSquare,"SQ"},
        {right+step,middle,face,face,psp_button::kCircle,"B"},
        {right,middle+step,face,face,psp_button::kCross,"A"},
        {edge,middle-73,66,23,psp_button::kLTrigger,"L"},
        {w-edge-66,middle-73,66,23,psp_button::kRTrigger,"R"},
        {w/2-68,bottom-20,64,20,psp_button::kSelect,"Select"},
        {w/2+4,bottom-20,64,20,psp_button::kStart,"Start"},
        {w/2-42,12,84,24,0u,"Settings"},
    }};
    constexpr float sizes[]{0.86f, 1.0f, 1.18f};
    const float scale = sizes[size];
    for (auto &button : buttons) {
        if (button.mask == 0u || button.mask == psp_button::kSelect || button.mask == psp_button::kStart)
            continue;
        const float anchor = button.x < w / 2 ? edge : w - edge;
        button.x = anchor + (button.x - anchor) * scale;
        button.y = bottom + (button.y - bottom) * scale;
        button.w *= scale;
        button.h *= scale;
        if (left_handed && button.mask != psp_button::kLTrigger && button.mask != psp_button::kRTrigger)
            button.x = w - button.x - button.w;
    }
    return buttons;
}

void mobile_touch_feedback() {
    auto *env = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
    if (env == nullptr) return;
    auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (activity == nullptr) return;
    const jclass type = env->GetObjectClass(activity);
    if (type != nullptr) {
        if (const jmethodID method = env->GetMethodID(type, "p2TouchFeedback", "()V"))
            env->CallVoidMethod(activity, method);
        env->DeleteLocalRef(type);
    }
    // Developer builds may be running with an older SDLActivity.
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(activity);
}

struct MobileMenu {
    float x, y, w;
    static constexpr float row_h = 29.0f;
};

MobileMenu mobile_menu(float w, float h) {
    const float width = std::min(476.0f, w - 20.0f);
    return {(w-width)*0.5f, (h-266.0f)*0.5f, width};
}

struct MobileOption { const char *label; int index; };
constexpr MobileOption mobile_video[] = {
    {"Renderer", 0}, {"Internal resolution", 1}, {"HD textures", 2},
    {"Frame generation", 9}, {"Display frame rate", 10}, {"Aspect ratio", 7},
};
constexpr MobileOption mobile_audio[] = {
    {"Volume", 6}, {"Mute audio", 7},
};
constexpr const char *mobile_tabs[] = {"Video", "Audio", "Touch", "Pad", "Filter", "Cheats", "Save"};
constexpr int mobile_tab_count = static_cast<int>(std::size(mobile_tabs));
constexpr int mobile_row_counts[] = {6, 2, 6, 3, 2, 6, 5};
constexpr int kMobileCheatsPageRows = 5;
constexpr const char *mobile_aspect_modes[] = {"Original PSP", "Integer scale", "Stretch to fill", "Crop to fill"};
#endif

std::string trim_copy(const std::string &s) {
    std::size_t b = 0u;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1u]))) --e;
    return s.substr(b, e - b);
}

void blend_frames_rgba(
    const std::uint32_t *prev, const std::uint32_t *curr, std::size_t count, float t, std::vector<std::uint32_t> &out) {
    out.resize(count);
    const int wb = std::clamp(static_cast<int>(t * 256.0f + 0.5f), 0, 256);
    const int wa = 256 - wb;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t a = prev[i];
        const std::uint32_t b = curr[i];
        const std::uint32_t r = ((a & 0xFFu) * wa + (b & 0xFFu) * wb) >> 8u;
        const std::uint32_t g = (((a >> 8u) & 0xFFu) * wa + ((b >> 8u) & 0xFFu) * wb) >> 8u;
        const std::uint32_t bl = (((a >> 16u) & 0xFFu) * wa + ((b >> 16u) & 0xFFu) * wb) >> 8u;
        out[i] = r | (g << 8u) | (bl << 16u) | 0xFF000000u;
    }
}

void write_ppm_rgba(const std::string &path, int w, int h, const std::uint32_t *rgba) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out << "P6\n" << w << ' ' << h << "\n255\n";
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    for (std::size_t i = 0; i < total; ++i) {
        const std::uint32_t px = rgba[i];
        const char rgb[3] = {
            static_cast<char>(px & 0xFFu),
            static_cast<char>((px >> 8u) & 0xFFu),
            static_cast<char>((px >> 16u) & 0xFFu),
        };
        out.write(rgb, 3);
    }
}

} // namespace

SdlHost &sdl_host() {
    static SdlHost instance;
    return instance;
}

SdlHost::~SdlHost() {
    shutdown();
}

ControllerFamily SdlHost::resolved_prompt_family() const {
    switch (settings_.prompt_style) {
    case 1: return ControllerFamily::PlayStation;
    case 2: return ControllerFamily::Xbox;
    case 3: return ControllerFamily::NintendoSwitch;
    case 4: return ControllerFamily::Psp;
    case 0:
    default: return input_.detected_controller_family();
    }
}

int SdlHost::resolved_gpu_prompt_style() const {
    const ControllerFamily fam = resolved_prompt_family();
    switch (fam) {
    case ControllerFamily::Xbox: return static_cast<int>(gpu::PromptStyle::Xbox);
    case ControllerFamily::NintendoSwitch: return static_cast<int>(gpu::PromptStyle::NintendoSwitch);
    case ControllerFamily::PlayStation: return static_cast<int>(gpu::PromptStyle::PlayStation);
    case ControllerFamily::Psp:
    case ControllerFamily::Keyboard:
    default: return static_cast<int>(gpu::PromptStyle::PspClassic);
    }
}

std::string SdlHost::config_file_path() const {
#if defined(P2_HAS_SDL3)
    if (const char *base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        return std::string(base) + "p2_config.ini";
    }
#endif
    return "p2_config.ini";
}

void SdlHost::load_config() {
    settings_ = DisplaySettings{};
    has_autosave_cfg_in_ini_ = false;
    cheats_.builtins().clear();
    persisted_cwcheats_on_.clear();
    persisted_cwcheats_off_.clear();
    const std::string local_path = config_file_path();
    std::string chosen_path;
    std::error_code ec;
    const bool local_exists = std::filesystem::exists(local_path, ec);
    if (local_exists) chosen_path = local_path;
#if defined(P2_HAS_SDL3)
    if (char *pref = SDL_GetPrefPath("Persona2Recomp", "Persona2")) {
        const std::string pref_path = std::string(pref) + "p2_config.ini";
        SDL_free(pref);
        if (std::filesystem::exists(pref_path, ec)) {
            if (!local_exists) {
                chosen_path = pref_path;
            } else {
                const auto lt = std::filesystem::last_write_time(local_path, ec);
                const auto pt = std::filesystem::last_write_time(pref_path, ec);
                if (!ec && pt > lt) chosen_path = pref_path;
            }
        }
    }
#endif
    if (chosen_path.empty()) return;
    std::ifstream in(chosen_path);
    if (!in) return;

    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim_copy(line.substr(0u, eq));
        const std::string val_str = trim_copy(line.substr(eq + 1u));
        const int val = std::atoi(val_str.c_str());
        if (key == "resolution_index") settings_.resolution_index = std::clamp(val, 0, static_cast<int>(kResolutions.size()) - 1);
        else if (key == "fullscreen") settings_.fullscreen = (val != 0);
        else if (key == "scaling_mode") settings_.scaling_mode = std::clamp(val, 0, 3);
#if defined(P2_ANDROID_APP)
        else if (key == "touch_auto_fade") touch_auto_fade_ = val != 0;
        else if (key == "touch_size") touch_size_ = std::clamp(val, 0, 2);
        else if (key == "touch_left_handed") touch_left_handed_ = val != 0;
        else if (key == "touch_haptics") touch_haptics_ = val != 0;
        else if (key == "mobile_keep_awake") mobile_keep_awake_ = val != 0;
#endif
        else if (key == "texture_filter") settings_.texture_filter = std::clamp(val, 0, 4);
        else if (key == "frame_gen") settings_.frame_gen = std::clamp(val, 0, 2);
        else if (key == "framerate_mode") settings_.framerate_mode = std::clamp(val, 0, 3);
        else if (key == "sim_speed_mode") settings_.sim_speed_mode = std::clamp(val, 0, 1);
        else if (key == "vsync") settings_.vsync = (val != 0);
        else if (key == "show_fps_hud") settings_.show_fps_hud = (val != 0);
        else if (key == "master_volume") settings_.master_volume = std::clamp(val, 0, 100);
        else if (key == "muted") settings_.muted = (val != 0);
        else if (key == "discord_rpc") settings_.discord_rpc = (val != 0);
        else if (key == "discord_app_id") settings_.discord_app_id = val_str;
        else if (key == "gpu_backend") settings_.gpu_backend = std::clamp(val, 0, kGpuBackendCount - 1);
        else if (key == "internal_scale") settings_.internal_scale = std::clamp(val, 1, 4);
        else if (key == "hd_textures") settings_.hd_textures = (val != 0);
        else if (key == "xbrz_scale") {
            settings_.xbrz_scale = (val == 2 || val == 3 || val == 4 || val == 5 || val == 6) ? val : 0;
        }
        else if (key == "shader_preset") settings_.shader_preset = std::clamp(val, 0, 8);
        else if (key == "audio_quality") settings_.audio_quality = std::clamp(val, 0, 1);
        else if (key == "prompt_style") settings_.prompt_style = std::clamp(val, 0, 4);
        else if (key == "show_control_hints") settings_.show_control_hints = (val != 0);
        else if (key == "autosave_mode") {
            settings_.autosave_mode = std::clamp(val, 0, 4);
            has_autosave_cfg_in_ini_ = true;
        } else if (key == "autosave_resume") settings_.autosave_resume = std::clamp(val, 0, 2);
        else if (key == "cheat_inf_hp") cheats_.builtins().inf_hp = (val != 0);
        else if (key == "cheat_inf_sp") cheats_.builtins().inf_sp = (val != 0);
        else if (key == "cheat_no_encounters") cheats_.builtins().no_encounters = (val != 0);
        else if (key == "cheat_quick_exp") cheats_.builtins().quick_exp = (val != 0);
        else if (key == "cheat_max_money") cheats_.builtins().max_money = (val != 0);
        else if (key == "cheat_inf_items") cheats_.builtins().inf_held_items = (val != 0);
        else if (key == "cheat_max_items") cheats_.builtins().max_consumables = (val != 0);
        else if (key == "cwcheat_on" && !val_str.empty()) persisted_cwcheats_on_.push_back(val_str);
        else if (key == "cwcheat_off" && !val_str.empty()) persisted_cwcheats_off_.push_back(val_str);
        else if (key.rfind("bind_kb_", 0) == 0) {
            const int idx = std::atoi(key.c_str() + 8);
            if (idx >= 0 && idx < kGameActionCount) settings_.controls.key_primary[static_cast<std::size_t>(idx)] = val;
        } else if (key.rfind("bind_kb2_", 0) == 0) {
            const int idx = std::atoi(key.c_str() + 9);
            if (idx >= 0 && idx < kGameActionCount) settings_.controls.key_secondary[static_cast<std::size_t>(idx)] = val;
        } else if (key.rfind("bind_pad_", 0) == 0) {
            const int idx = std::atoi(key.c_str() + 9);
            if (idx >= 0 && idx < kGameActionCount) settings_.controls.pad_button[static_cast<std::size_t>(idx)] = val;
        }
    }
}

void SdlHost::save_config(bool force_user_save) const {
    if (headless_ || std::getenv("P2_NO_CONFIG_SAVE") != nullptr) return;
    if (!force_user_save && skip_auto_save_) return;
    const auto write_to = [&](const std::string &target_path) {
        std::ofstream out(target_path, std::ios::trunc);
        if (!out) return;
        out << "resolution_index=" << settings_.resolution_index << "\n"
            << "fullscreen=" << (settings_.fullscreen ? 1 : 0) << "\n"
            << "scaling_mode=" << settings_.scaling_mode << "\n"
#if defined(P2_ANDROID_APP)
            << "touch_auto_fade=" << touch_auto_fade_ << "\n"
            << "touch_size=" << touch_size_ << "\n"
            << "touch_left_handed=" << touch_left_handed_ << "\n"
            << "touch_haptics=" << touch_haptics_ << "\n"
            << "mobile_keep_awake=" << mobile_keep_awake_ << "\n"
#endif
            << "texture_filter=" << settings_.texture_filter << "\n"
            << "frame_gen=" << settings_.frame_gen << "\n"
            << "framerate_mode=" << settings_.framerate_mode << "\n"
            << "sim_speed_mode=" << settings_.sim_speed_mode << "\n"
            << "vsync=" << (settings_.vsync ? 1 : 0) << "\n"
            << "show_fps_hud=" << (settings_.show_fps_hud ? 1 : 0) << "\n"
            << "master_volume=" << settings_.master_volume << "\n"
            << "muted=" << (settings_.muted ? 1 : 0) << "\n"
            << "discord_rpc=" << (settings_.discord_rpc ? 1 : 0) << "\n"
            << "discord_app_id=" << settings_.discord_app_id << "\n"
            << "gpu_backend=" << settings_.gpu_backend << "\n"
            << "internal_scale=" << settings_.internal_scale << "\n"
            << "hd_textures=" << (settings_.hd_textures ? 1 : 0) << "\n"
            << "xbrz_scale=" << settings_.xbrz_scale << "\n"
            << "shader_preset=" << settings_.shader_preset << "\n"
            << "audio_quality=" << settings_.audio_quality << "\n"
            << "prompt_style=" << settings_.prompt_style << "\n"
            << "show_control_hints=" << (settings_.show_control_hints ? 1 : 0) << "\n"
            << "autosave_mode=" << settings_.autosave_mode << "\n"
            << "autosave_resume=" << settings_.autosave_resume << "\n";
        for (int i = 0; i < kGameActionCount; ++i) {
            out << "bind_kb_" << i << "=" << settings_.controls.key_primary[static_cast<std::size_t>(i)] << "\n"
                << "bind_kb2_" << i << "=" << settings_.controls.key_secondary[static_cast<std::size_t>(i)] << "\n"
                << "bind_pad_" << i << "=" << settings_.controls.pad_button[static_cast<std::size_t>(i)] << "\n";
        }
        const auto &b = cheats_.builtins();
        out << "cheat_inf_hp=" << (b.inf_hp ? 1 : 0) << "\n"
            << "cheat_inf_sp=" << (b.inf_sp ? 1 : 0) << "\n"
            << "cheat_no_encounters=" << (b.no_encounters ? 1 : 0) << "\n"
            << "cheat_quick_exp=" << (b.quick_exp ? 1 : 0) << "\n"
            << "cheat_max_money=" << (b.max_money ? 1 : 0) << "\n"
            << "cheat_inf_items=" << (b.inf_held_items ? 1 : 0) << "\n"
            << "cheat_max_items=" << (b.max_consumables ? 1 : 0) << "\n";
        for (const auto &c : cheats_.cwcheats()) {
            if (c.enabled != c.default_enabled) {
                out << (c.enabled ? "cwcheat_on=" : "cwcheat_off=") << c.name << "\n";
            }
        }
    };
    write_to(config_file_path());
#if defined(P2_HAS_SDL3)
    if (char *pref = SDL_GetPrefPath("Persona2Recomp", "Persona2")) {
        const std::string pref_path = std::string(pref) + "p2_config.ini";
        SDL_free(pref);
        write_to(pref_path);
    }
#endif
}

void SdlHost::apply_framerate_setting() {
    switch (settings_.framerate_mode) {
    case 1:
        target_hz_ = 60.0;
        lock_30hz_ = true;
        break;
    case 2:
        target_hz_ = 120.0;
        lock_30hz_ = true;
        break;
    case 3:
        target_hz_ = 60.0;
        lock_30hz_ = false;
        break;
    case 0:
    default:
        target_hz_ = 30.0;
        lock_30hz_ = true;
        break;
    }
    fps_window_start_ = DisplaySchedule::Clock::now();
    fps_frames_ = 0u;
    fps_submitted_ = 0u;
    have_prev_frame_ = false;
    display_schedule_.reset();
    if (have_latched_scene_) display_schedule_.latch(fps_window_start_);
#if defined(P2_HAS_SDL3)
    if (renderer_ != nullptr) {
        const bool want_sw_vsync = settings_.fullscreen && settings_.vsync &&
                                   (settings_.framerate_mode != 3) && (settings_.sim_speed_mode == 0);
        SDL_SetRenderVSync(renderer_, want_sw_vsync ? 1 : 0);
    }
#endif
    kernel().set_real_time_pacing(lock_30hz_ && (settings_.sim_speed_mode == 0) && !headless_);
    update_title();
}

void SdlHost::install_gpu_sinks() {
    if (memory_ == nullptr) return;
#if !defined(__3DS__)
    if (active_backend_ == 1 && d3d11_gpu_.active()) {
        gpu_.set_rasterize(false);
        gpu_.ge().set_draw_sink([this](const gpu::DrawCall &call) {
            const FrameTiming timing(TimingPhase::Render);
            if (memory_ != nullptr) d3d11_gpu_.apply_draw(*memory_, call);
        });
        gpu_.ge().set_transfer_sink([this](const gpu::BlockTransfer &transfer) {
            if (memory_ != nullptr) {
                gpu_.apply_transfer(*memory_, transfer);
                d3d11_gpu_.apply_transfer(*memory_, transfer);
            }
        });
    } else if (active_backend_ >= 2 && sdl_gpu_.active()) {
        gpu_.set_rasterize(false);
        gpu_.ge().set_draw_sink([this](const gpu::DrawCall &call) {
            const FrameTiming timing(TimingPhase::Render);
            if (memory_ != nullptr) sdl_gpu_.apply_draw(*memory_, call);
        });
        gpu_.ge().set_transfer_sink([this](const gpu::BlockTransfer &transfer) {
            if (memory_ != nullptr) {
                gpu_.apply_transfer(*memory_, transfer);
                sdl_gpu_.apply_transfer(*memory_, transfer);
            }
        });
    } else
#endif
    if (active_backend_ == 4 && ctr_gpu_.active()) {
        gpu_.set_rasterize(false);
        gpu_.ge().set_draw_sink([this](const gpu::DrawCall &call) {
            if (memory_ != nullptr) ctr_gpu_.apply_draw(*memory_, call);
        });
        gpu_.ge().set_transfer_sink([this](const gpu::BlockTransfer &transfer) {
            if (memory_ != nullptr) {
                ctr_gpu_.apply_transfer(*memory_, transfer);
            }
        });
    } else {
#if defined(__3DS__)
        const bool sw_rast = !headless_ || !dump_frame_path_.empty();
#else
        const bool sw_rast = (texture_ != nullptr) || !dump_frame_path_.empty();
#endif
        gpu_.attach(*memory_, sw_rast);
    }
}

void SdlHost::apply_window_icon() const {
#if defined(_WIN32) && defined(P2_HAS_SDL3)
    if (window_ == nullptr) return;
    if (HWND hwnd = static_cast<HWND>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))) {
        const HINSTANCE hinst = GetModuleHandleW(nullptr);
        if (HICON big_ico = LoadIconW(hinst, MAKEINTRESOURCEW(1))) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_ico));
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(big_ico));
        }
    }
#endif
}

void SdlHost::recreate_window_for_backend() {
#if defined(P2_HAS_SDL3) && !defined(P2_ANDROID_APP)
    if (window_ == nullptr || headless_) return;
    int wx = SDL_WINDOWPOS_CENTERED;
    int wy = SDL_WINDOWPOS_CENTERED;
    int ww = 960;
    int wh = 544;
    SDL_GetWindowPosition(window_, &wx, &wy);
    SDL_GetWindowSize(window_, &ww, &wh);
    const std::string title = base_title_ + " [30 Hz]";
    const auto flags = SDL_WINDOW_RESIZABLE | (script_only_input_ ? SDL_WINDOW_NOT_FOCUSABLE : 0u);
    SDL_Window *replacement = SDL_CreateWindow(title.c_str(), std::max(ww, 320), std::max(wh, 240), flags);
    if (replacement == nullptr) {
        std::cerr << "[sdl] Could not recreate renderer window: " << SDL_GetError() << '\n';
        return;
    }
    SDL_DestroyWindow(window_);
    window_ = replacement;
    if (settings_.fullscreen) SDL_SetWindowFullscreen(window_, true);
    else SDL_SetWindowPosition(window_, wx, wy);
    apply_window_icon();
#endif
}

void SdlHost::ensure_active_gpu_backend() {
#if defined(P2_HAS_SDL3)
    if (window_ == nullptr || headless_) return;
    int target_backend = settings_.gpu_backend;
#if defined(P2_ANDROID_APP)
    // Android SDL uses one native surface. Apply renderer changes on relaunch.
    target_backend = backend_initialized_ ? active_backend_ : (target_backend == 0 ? 0 : 2);
#endif
    if (std::getenv("P2_SW_GPU") != nullptr) target_backend = 0;

    gpu::HwGpuSettings hw_cfg{};
    hw_cfg.internal_scale = settings_.internal_scale;
    hw_cfg.xbrz_scale = settings_.xbrz_scale;
    hw_cfg.shader_preset = settings_.shader_preset;
    hw_cfg.scaling_mode = settings_.scaling_mode;
    hw_cfg.texture_filter = settings_.texture_filter;
    hw_cfg.prompt_style = resolved_gpu_prompt_style();
    hw_cfg.hd_textures = settings_.hd_textures;
    hw_cfg.mods_dir = mods_dir_;
    hw_cfg.vsync = settings_.vsync;

    const auto teardown_sw = [&]() {
        if (fsr_texture_ != nullptr) { SDL_DestroyTexture(fsr_texture_); fsr_texture_ = nullptr; }
        if (texture_ != nullptr) { SDL_DestroyTexture(texture_); texture_ = nullptr; }
        if (renderer_ != nullptr) { SDL_DestroyRenderer(renderer_); renderer_ = nullptr; }
        fsr_tex_w_ = 0;
        fsr_tex_h_ = 0;
    };

    const bool switching_live = backend_initialized_ && (active_backend_ != target_backend);
    if (switching_live) {
        if (active_backend_ != 0 && memory_ != nullptr && last_fb_addr_ != 0u) {
            gpu_.extract_framebuffer_rgba(*memory_, last_fb_addr_, last_fb_stride_, last_fb_format_, frame_rgba_);
        }
        if (d3d11_gpu_.active()) d3d11_gpu_.shutdown();
        if (sdl_gpu_.active()) sdl_gpu_.shutdown();
        teardown_sw();
        // Give each swapchain a fresh native window when changing drivers.
        recreate_window_for_backend();
        if (window_ == nullptr) return;
    }

    if (target_backend >= 2) {
        if (sdl_gpu_.active()) {
            sdl_gpu_.update_settings(hw_cfg);
            active_backend_ = target_backend;
        } else {
            if (d3d11_gpu_.active()) d3d11_gpu_.shutdown();
            teardown_sw();
            const auto driver = target_backend == 3 ? gpu::SdlGpuDriver::Direct3D12 : gpu::SdlGpuDriver::Vulkan;
            if (sdl_gpu_.initialize(window_, base_title_, hw_cfg, driver)) {
                active_backend_ = target_backend;
            } else {
                recreate_window_for_backend();
#if defined(P2_ANDROID_APP)
                target_backend = 0;
#else
                target_backend = 1;
#endif
                settings_.gpu_backend = target_backend;
            }
        }
    }

    if (target_backend == 1) {
        if (d3d11_gpu_.active()) {
            d3d11_gpu_.update_settings(hw_cfg);
            active_backend_ = 1;
        } else {
            if (sdl_gpu_.active()) sdl_gpu_.shutdown();
            teardown_sw();
            if (window_ != nullptr && d3d11_gpu_.initialize(window_, base_title_, hw_cfg)) {
                active_backend_ = 1;
            } else {
                recreate_window_for_backend();
                target_backend = 0;
                settings_.gpu_backend = 0;
            }
        }
    }

    if (target_backend == 0) {
        if (d3d11_gpu_.active()) d3d11_gpu_.shutdown();
        if (sdl_gpu_.active()) sdl_gpu_.shutdown();
        active_backend_ = 0;
        if (renderer_ == nullptr && window_ != nullptr) {
            renderer_ = SDL_CreateRenderer(window_, nullptr);
            if (renderer_ != nullptr) {
                texture_ = SDL_CreateTexture(
                    renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, kPspWidth, kPspHeight);
            }
        }
    }

    backend_initialized_ = true;
    install_gpu_sinks();
    if (switching_live && memory_ != nullptr && !frame_rgba_.empty()) {
        // These pixels have already been unpacked to tightly packed native RGBA.
        if (active_backend_ >= 2) {
            sdl_gpu_.begin_display_frame(0u, [this]() { return frame_rgba_.data(); });
        } else if (active_backend_ == 1) {
            d3d11_gpu_.begin_display_frame(0u, [this]() { return frame_rgba_.data(); });
        } else {
            latched_frame_rgba_ = frame_rgba_;
        }
        have_prev_frame_ = false;
        have_latched_scene_ = true;
        last_hw_dump_frame_ = 0u;
    }
    if (switching_live && log_display_) {
        std::cout << "[sdl] Live renderer: " << gpu_backend_label(active_backend_) << '\n';
    }
#endif
}

void SdlHost::apply_window_and_graphics(bool resize_window) {
#if !defined(P2_HAS_SDL3)
    (void)resize_window;
#else
    if (window_ != nullptr) {
#if defined(P2_ANDROID_APP)
        (void)resize_window;
        fullscreen_ = true;
#else
        fullscreen_ = settings_.fullscreen;
        SDL_SetWindowFullscreen(window_, settings_.fullscreen);
        if (resize_window && !settings_.fullscreen) {
            const auto &preset = kResolutions[static_cast<std::size_t>(settings_.resolution_index)];
            SDL_SetWindowSize(window_, preset.w, preset.h);
            SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        }
#endif
    }
    input_.set_bindings(settings_.controls);
    ensure_active_gpu_backend();
    if (texture_ != nullptr) {
        SDL_SetTextureScaleMode(texture_, settings_.texture_filter == 0 ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    }
#if defined(P2_HAS_SDL3)
    if (renderer_ != nullptr) {
        const bool want_sw_vsync = settings_.fullscreen && settings_.vsync &&
                                   (settings_.framerate_mode != 3) && (settings_.sim_speed_mode == 0);
        SDL_SetRenderVSync(renderer_, want_sw_vsync ? 1 : 0);
    }
#endif
    set_master_volume(settings_.master_volume);
    set_muted(settings_.muted || (std::getenv("P2_MUTE") != nullptr));
    {
        std::lock_guard<std::mutex> lock(audio_mutex_);
        audio_quality_ = settings_.audio_quality;
    }
    discord_presence().set_app_id(settings_.discord_app_id);
    discord_presence().set_enabled(settings_.discord_rpc);
    update_title();
#endif
}

void SdlHost::configure_cheats(const std::filesystem::path &game_dir, std::string_view disc_id,
    std::uint32_t data_segment_start) {
    game_dir_ = game_dir;
    std::filesystem::path exe_dir;
#if defined(P2_HAS_SDL3)
    if (const char *base = SDL_GetBasePath()) exe_dir = base;
#endif
    cheats_.configure(game_dir_, exe_dir, disc_id, data_segment_start);
    cheats_.apply_persisted_cwcheats(persisted_cwcheats_on_, persisted_cwcheats_off_);
}

std::filesystem::path SdlHost::autosave_path() const {
    return savestate_dir_ / "autosave.p2s";
}

std::filesystem::path SdlHost::autosave_backup_path() const {
    return savestate_dir_ / "autosave_prev.p2s";
}

std::filesystem::path SdlHost::quicksave_path() const {
    return savestate_dir_ / "quicksave.p2s";
}

void SdlHost::show_toast(std::string message, double seconds) {
    toast_text_ = std::move(message);
    toast_until_ = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(static_cast<long long>(std::max(0.5, seconds) * 1000.0));
}

void SdlHost::refresh_savestate_info() {
    if (savestate_dir_.empty()) {
        autosave_info_ = SaveStateInfo{};
        quicksave_info_ = SaveStateInfo{};
        return;
    }
    autosave_info_ = inspect_savestate_file(autosave_path());
    if (!autosave_info_.valid) autosave_info_ = inspect_savestate_file(autosave_backup_path());
    quicksave_info_ = inspect_savestate_file(quicksave_path());
}

void SdlHost::configure_savestates(psprecomp::Runtime *runtime, const std::filesystem::path &game_dir,
    std::string_view disc_id, std::string_view profile_id) {
    runtime_ = runtime;
    game_dir_ = game_dir;
    state_disc_id_ = std::string(disc_id);
    state_profile_id_ = std::string(profile_id);
    savestate_dir_ = game_dir / "savestates";
    pending_state_op_ = PendingStateOp::None;
    startup_autosave_checked_ = false;
    exit_save_done_ = false;
    exit_save_wait_frames_ = 0u;
    last_autosave_time_ = std::chrono::steady_clock::now();

    // Respect optional mods/autosave/autosave.ini defaults when user hasn't overridden p2_config.ini yet.
    const std::filesystem::path mod_ini = game_dir / "mods/autosave/autosave.ini";
    std::error_code ec;
    if (!has_autosave_cfg_in_ini_ && std::filesystem::is_regular_file(mod_ini, ec)) {
        std::ifstream in(mod_ini);
        std::string line;
        while (std::getline(in, line)) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = trim_copy(line.substr(0u, eq));
            const int v = std::atoi(trim_copy(line.substr(eq + 1u)).c_str());
            if (k == "enabled" && v == 0) settings_.autosave_mode = 0;
            else if (k == "interval_sec") {
                if (v <= 0) settings_.autosave_mode = 4;
                else if (v <= 30) settings_.autosave_mode = 1;
                else if (v <= 60) settings_.autosave_mode = 2;
                else settings_.autosave_mode = 3;
            } else if (k == "auto_resume") {
                settings_.autosave_resume = std::clamp(v, 0, 2);
            }
        }
    }
    refresh_savestate_info();
}

bool SdlHost::autosave_eligible_now() const noexcept {
    if (headless_ || runtime_ == nullptr || savestate_dir_.empty() || settings_.autosave_mode == 0) return false;
    if (max_frames_ > 0u || std::getenv("P2_NO_CONFIG_SAVE") != nullptr) return false;
    const std::uint64_t vb = kernel().vblank_count();
    if (vb < 300u || presented_frames_ < 120u) return false;
    return seen_game_input_ || (restored_from_state_ && vb >= restored_vblank_base_ + 90u);
}

bool SdlHost::quit_requested() const noexcept {
    if (max_frames_ > 0u && presented_frames_ >= max_frames_) return true;
    if (!last_pad_.quit_requested) return false;
    if (exit_save_done_ || !autosave_eligible_now() || exit_save_wait_frames_ > 15u) return true;
    return false;
}

void SdlHost::request_state_op(PendingStateOp op) {
    if (runtime_ == nullptr || headless_) return;
    pending_state_op_ = op;
    runtime_->invalidate_chain_context();
}

void SdlHost::service_top_level_step(psprecomp::Runtime &rt) {
    const PendingStateOp op = pending_state_op_;
    if (op == PendingStateOp::None) return;
    pending_state_op_ = PendingStateOp::None;

    const auto finish_restore = [&](const std::filesystem::path &target, std::string_view kind_label) {
        std::string err;
        SaveStateInfo info{};
        if (!restore_savestate_file(rt, gpu_.ge(), state_disc_id_, state_profile_id_, target, err, &info)) {
            show_toast(err, 4.0);
            std::cerr << "[savestate] load failed: " << err << "\n";
            return;
        }
        {
            std::lock_guard<std::mutex> lock(audio_mutex_);
            for (auto &ring : audio_rings_) {
                ring.read_pos = 0u;
                ring.write_pos = 0u;
                ring.count = 0u;
                ring.frac_pos = 0.0;
                ring.fade_gain = 0.0f;
            }
        }
#if !defined(__3DS__)
        std::uint32_t fb_addr = 0u, stride = 0u, format = 0u;
        current_display_mode(fb_addr, stride, format);
        if (fb_addr != 0u && stride != 0u) {
            gpu_.extract_framebuffer_rgba(rt.memory(), fb_addr, stride, format, frame_rgba_);
            if (active_backend_ >= 2) sdl_gpu_.begin_display_frame(fb_addr, [this]() { return frame_rgba_.data(); });
            else if (active_backend_ == 1) d3d11_gpu_.begin_display_frame(fb_addr, [this]() { return frame_rgba_.data(); });
            else latched_frame_rgba_ = frame_rgba_;
            have_prev_frame_ = false;
            have_latched_scene_ = true;
        }
#endif
        if (log_display_) std::cout << "[savestate] resumed " << kind_label << std::endl;
        restored_from_state_ = true;
        restored_vblank_base_ = info.vblank_count;
        last_autosave_time_ = std::chrono::steady_clock::now();
        const std::string ts = format_savestate_timestamp(info.timestamp_epoch);
        show_toast(std::string("Resumed ") + std::string(kind_label) + (ts.empty() ? "" : (" (" + ts + ")")), 4.0);
    };

    switch (op) {
    case PendingStateOp::AutoSave: {
        std::filesystem::path backup = autosave_backup_path();
        if (capture_savestate_file(rt, gpu_.ge(), state_disc_id_, state_profile_id_, autosave_path(), &backup)) {
            last_autosave_time_ = std::chrono::steady_clock::now();
            refresh_savestate_info();
            show_toast("Auto-Saved", 2.5);
        }
        break;
    }
    case PendingStateOp::AutoSaveThenQuit: {
        if (autosave_eligible_now() && snapshot_environment_safe()) {
            std::filesystem::path backup = autosave_backup_path();
            if (capture_savestate_file(rt, gpu_.ge(), state_disc_id_, state_profile_id_, autosave_path(), &backup)) {
                last_autosave_time_ = std::chrono::steady_clock::now();
            }
        }
        exit_save_done_ = true;
        rt.stop("window closed");
        break;
    }
    case PendingStateOp::QuickSave: {
        if (capture_savestate_file(rt, gpu_.ge(), state_disc_id_, state_profile_id_, quicksave_path(), nullptr)) {
            refresh_savestate_info();
            show_toast("Quick-Saved!", 3.0);
        } else {
            show_toast("Quick-Save paused during cutscene/IO", 3.0);
        }
        break;
    }
    case PendingStateOp::LoadAutoSave: {
        std::error_code ec;
        const auto target = std::filesystem::is_regular_file(autosave_path(), ec) ? autosave_path() : autosave_backup_path();
        finish_restore(target, "Auto-Save");
        break;
    }
    case PendingStateOp::QuickLoad:
        finish_restore(quicksave_path(), "Quick-Save");
        break;
    case PendingStateOp::None:
        break;
    }
}

bool SdlHost::initialize(const std::string &title, double target_hz, psprecomp::GuestMemory &memory, bool headless,
    const std::filesystem::path &game_dir) {
    game_dir_ = game_dir;
    mods_dir_ = game_dir / "mods";
    shutdown();
    base_title_ = title;
    memory_ = &memory;
    headless_ = headless;
    log_display_ = std::getenv("P2_LOG_DISPLAY") != nullptr;
    script_only_input_ = std::getenv("P2_SCRIPT_ONLY_INPUT") != nullptr;
    settings_open_ = false;
    eat_game_input_ = false;
    have_prev_frame_ = false;
    menu_tab_ = 0;
    menu_cursor_ = 0;
    controls_scroll_ = 0;
    controls_col_ = 0;
    cheats_scroll_ = 0;
    capturing_action_ = -1;
    capturing_pad_ = false;
    black_frame_streak_ = 0u;

    dump_frame_path_.clear();
    dump_frames_.clear();
    if (const char *dump_env = std::getenv("P2_DUMP_FRAME"); dump_env != nullptr && dump_env[0] != '\0') {
        dump_frame_path_ = dump_env;
    }
    if (const char *dump_at = std::getenv("P2_DUMP_FRAME_AT")) {
        std::istringstream frames(dump_at);
        for (std::string value; std::getline(frames, value, ',');) {
            char *end = nullptr;
            const auto frame = std::strtoull(value.c_str(), &end, 10);
            if (frame != 0u && *end == '\0') dump_frames_.push_back(frame);
        }
        std::sort(dump_frames_.begin(), dump_frames_.end());
        dump_frames_.erase(std::unique(dump_frames_.begin(), dump_frames_.end()), dump_frames_.end());
    }
    max_frames_ = 0u;
    if (const char *max_env = std::getenv("P2_MAX_FRAMES"); max_env != nullptr && max_env[0] != '\0') {
        max_frames_ = std::strtoull(max_env, nullptr, 10);
    }
    auto_inputs_.clear();
    auto_host_keys_.clear();
    next_auto_host_key_ = 0;
    if (const char *auto_env = std::getenv("P2_AUTO_INPUT"); auto_env != nullptr && auto_env[0] != '\0') {
        std::stringstream ss(auto_env);
        std::string item;
        while (std::getline(ss, item, ',')) {
            const auto colon = item.find(':');
            if (colon == std::string::npos) continue;
            const std::string range = item.substr(0, colon);
            std::string btn = item.substr(colon + 1);
            std::transform(btn.begin(), btn.end(), btn.begin(), [](unsigned char c) { return std::tolower(c); });
            const auto dash = range.find('-');
            const std::uint64_t s = std::strtoull(range.substr(0, dash).c_str(), nullptr, 10);
            const std::uint64_t e = dash == std::string::npos ? (s + 4u) : std::strtoull(range.substr(dash + 1).c_str(), nullptr, 10);
            std::uint32_t mask = 0u;
            if (btn == "cross" || btn == "x") mask = psp_button::kCross;
            else if (btn == "circle" || btn == "o") mask = psp_button::kCircle;
            else if (btn == "square") mask = psp_button::kSquare;
            else if (btn == "triangle") mask = psp_button::kTriangle;
            else if (btn == "start") mask = psp_button::kStart;
            else if (btn == "select") mask = psp_button::kSelect;
            else if (btn == "up") mask = psp_button::kUp;
            else if (btn == "down") mask = psp_button::kDown;
            else if (btn == "left") mask = psp_button::kLeft;
            else if (btn == "right") mask = psp_button::kRight;
            else if (btn == "l") mask = psp_button::kLTrigger;
            else if (btn == "r") mask = psp_button::kRTrigger;
            if (mask != 0u) auto_inputs_.push_back({s, e, mask});
#if defined(P2_HAS_SDL3)
            if (btn == "f1") auto_host_keys_.push_back({s, SDLK_F1});
            else if (btn == "f9") auto_host_keys_.push_back({s, SDLK_F9});
            else if (btn == "settings-up") auto_host_keys_.push_back({s, SDLK_UP});
            else if (btn == "settings-down") auto_host_keys_.push_back({s, SDLK_DOWN});
            else if (btn == "settings-left") auto_host_keys_.push_back({s, SDLK_LEFT});
            else if (btn == "settings-right") auto_host_keys_.push_back({s, SDLK_RIGHT});
            else if (btn == "settings-tab") auto_host_keys_.push_back({s, SDLK_TAB});
            else if (btn == "settings-close") auto_host_keys_.push_back({s, SDLK_ESCAPE});
#endif
        }
        std::stable_sort(auto_host_keys_.begin(), auto_host_keys_.end(),
            [](const auto &a, const auto &b) { return a.frame < b.frame; });
    }
    presented_frames_ = 0u;
    dumped_non_black_ = false;
    fps_frames_ = 0u;
    fps_submitted_ = 0u;
    measured_fps_ = 0.0;
    const auto init_now = std::chrono::steady_clock::now();
    fps_window_start_ = init_now;
    last_ui_activity_ = init_now;
    last_pump_ = init_now - std::chrono::milliseconds(10);

#if defined(__3DS__)
    target_hz_ = target_hz > 1.0 ? target_hz : 30.0;
    lock_30hz_ = std::getenv("P2_UNLOCK_FPS") == nullptr;
    if (!headless_) {
        ctr_host_init_early();
        ctr_host_init_audio();
    }
    if (!headless_ && std::getenv("P2_3DS_SW_GPU") == nullptr) {
        if (ctr_gpu_.initialize()) {
            active_backend_ = 4;
            install_gpu_sinks();
            ctr_host_log("[3ds] PICA200 citro3d hardware GPU enabled.");
        } else {
            active_backend_ = 0;
            ctr_host_log("[3ds] PICA200 init failed, using software GPU.");
            gpu_.attach(memory, true);
        }
    } else {
        active_backend_ = 0;
        gpu_.attach(memory, !headless_ || !dump_frame_path_.empty());
    }
    input_.initialize(true);
    return true;
#elif !defined(P2_HAS_SDL3)
    target_hz_ = target_hz > 1.0 ? target_hz : 30.0;
    lock_30hz_ = std::getenv("P2_UNLOCK_FPS") == nullptr;
    headless_ = true;
    gpu_.attach(memory, !dump_frame_path_.empty());
    input_.initialize(true);
    return true;
#else
    if (headless_) {
        target_hz_ = target_hz > 1.0 ? target_hz : 30.0;
        lock_30hz_ = std::getenv("P2_UNLOCK_FPS") == nullptr;
        gpu_.attach(memory, !dump_frame_path_.empty());
        input_.initialize(true);
        return true;
    }

#if defined(P2_ANDROID_APP)
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "1");

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK)) {
        std::cerr << "[sdl] SDL_Init failed (" << SDL_GetError() << "); running headless\n";
        headless_ = true;
        gpu_.attach(memory, !dump_frame_path_.empty());
        input_.initialize(true);
        return false;
    }

    load_config();
    configure_cheats(game_dir_,
        base_title_.find("Eternal") != std::string::npos ? std::string_view("NPJH-50581")
                                                         : std::string_view("ULUS-10584"));
#if defined(P2_ANDROID_APP)
    if (mobile_keep_awake_) SDL_DisableScreenSaver();
    else SDL_EnableScreenSaver();
#endif
    skip_auto_save_ = (!dump_frame_path_.empty() || max_frames_ > 0u || std::getenv("P2_NO_CONFIG_SAVE") != nullptr);
    if (target_hz >= 55.0 && settings_.framerate_mode == 0) settings_.framerate_mode = 1;
    if (std::getenv("P2_UNLOCK_FPS") != nullptr) {
        settings_.framerate_mode = 3;
        settings_.sim_speed_mode = 1;
        skip_auto_save_ = true;
    }
    if (std::getenv("P2_SW_GPU") != nullptr) { settings_.gpu_backend = 0; skip_auto_save_ = true; }
    if (std::getenv("P2_VULKAN") != nullptr) { settings_.gpu_backend = 2; skip_auto_save_ = true; }
    if (const char *scale_env = std::getenv("P2_INTERNAL_SCALE"); scale_env != nullptr && scale_env[0] != '\0') {
        settings_.internal_scale = std::clamp(std::atoi(scale_env), 1, 4);
        skip_auto_save_ = true;
    }
    if (const char *xbrz_env = std::getenv("P2_XBRZ"); xbrz_env != nullptr && xbrz_env[0] != '\0') {
        const int xv = std::atoi(xbrz_env);
        settings_.xbrz_scale = (xv == 2 || xv == 3 || xv == 4 || xv == 5 || xv == 6) ? xv : 0;
        skip_auto_save_ = true;
    }
    if (const char *shader_env = std::getenv("P2_SHADER"); shader_env != nullptr && shader_env[0] != '\0') {
        settings_.shader_preset = std::clamp(std::atoi(shader_env), 0, 8);
        skip_auto_save_ = true;
    }
    if (const char *tab_env = std::getenv("P2_OPEN_SETTINGS_TAB"); tab_env != nullptr && tab_env[0] != '\0') {
        settings_open_ = true;
        menu_tab_ = std::clamp(std::atoi(tab_env), 0, 3);
        skip_auto_save_ = true;
    }
    if (const char *prompt_env = std::getenv("P2_PROMPT_STYLE"); prompt_env != nullptr && prompt_env[0] != '\0') {
        settings_.prompt_style = std::clamp(std::atoi(prompt_env), 0, 4);
        skip_auto_save_ = true;
    }

    const auto &preset = kResolutions[static_cast<std::size_t>(settings_.resolution_index)];
#if defined(P2_ANDROID_APP)
    const auto flags = SDL_WINDOW_FULLSCREEN;
#else
    const auto flags = SDL_WINDOW_RESIZABLE | (script_only_input_ ? SDL_WINDOW_NOT_FOCUSABLE : 0u);
#endif
    window_ = SDL_CreateWindow((base_title_ + " [30 Hz]").c_str(), preset.w, preset.h, flags);
    if (window_ == nullptr) {
        std::cerr << "[sdl] SDL_CreateWindow failed (" << SDL_GetError() << "); running headless\n";
        shutdown();
        headless_ = true;
        gpu_.attach(memory, !dump_frame_path_.empty());
        input_.initialize(true);
        return false;
    }
    apply_window_icon();

    if (std::getenv("P2_MUTE") == nullptr) {
        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_F32;
        spec.channels = 2;
        spec.freq = kGuestAudioRate;
        const auto audio_cb = [](void *userdata, SDL_AudioStream *stream, int additional_amount, int /*total_amount*/) {
            if (userdata != nullptr) {
                static_cast<SdlHost *>(userdata)->mix_audio_stream(stream, additional_amount);
            }
        };
        audio_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, +audio_cb, this);
        if (audio_stream_ != nullptr) SDL_ResumeAudioStreamDevice(audio_stream_);
    }

    input_.initialize(false);
    apply_window_and_graphics(false);
    apply_framerate_setting();
    kernel().set_display_tick_callback([this]() { return this->service_display_tick(); });

    std::cout << "[sdl] Window " << preset.w << "x" << preset.h << " ready ("
              << gpu_backend_label(active_backend_)
              << ", " << settings_.internal_scale << "x Res, "
              << framerate_title_tag(settings_.framerate_mode)
              << ", Press F1 for Settings, Input: " << input_.active_controller_summary() << ")\n";
    return true;
#endif
}

void SdlHost::shutdown() {
    kernel().set_display_tick_callback({});
    save_config();
#if !defined(__3DS__)
    discord_presence().shutdown();
#endif
    input_.shutdown();
    active_backend_ = 0;
    backend_initialized_ = false;
    have_latched_scene_ = false;
    pending_gfx_apply_ = false;
    pending_gfx_resize_ = false;
    display_schedule_.reset();
    have_prev_frame_ = false;
    last_hw_dump_frame_ = 0u;
    frame_rgba_.clear();
#if !defined(__3DS__)
    latched_frame_rgba_.clear();
    prev_frame_rgba_.clear();
    d3d11_gpu_.shutdown();
    sdl_gpu_.shutdown();
#endif
#if defined(__3DS__)
    ctr_gpu_.shutdown();
    ctr_host_shutdown();
#endif
#if defined(P2_HAS_SDL3)
    if (audio_stream_ != nullptr) {
        SDL_DestroyAudioStream(audio_stream_);
        audio_stream_ = nullptr;
    }
    if (fsr_texture_ != nullptr) {
        SDL_DestroyTexture(fsr_texture_);
        fsr_texture_ = nullptr;
    }
    fsr_tex_w_ = 0;
    fsr_tex_h_ = 0;
    if (texture_ != nullptr) {
        SDL_DestroyTexture(texture_);
        texture_ = nullptr;
    }
    if (renderer_ != nullptr) {
        SDL_DestroyRenderer(renderer_);
        renderer_ = nullptr;
    }
    if (window_ != nullptr) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (!headless_) SDL_Quit();
#endif
    memory_ = nullptr;
    headless_ = true;
}

int SdlHost::current_tab_item_count() const noexcept {
    if (menu_tab_ == 0) return kTab0ItemCount;
    if (menu_tab_ == 1) return kTab1ItemCount;
    if (menu_tab_ == 2) return kTab2ItemCount;
    return CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size()) + 2;
}

void SdlHost::adjust_menu_item(int index, int delta) {
    bool changed = true;
    bool resize_win = false;
    if (menu_tab_ == 0) {
        switch (index) {
#if defined(P2_ANDROID_APP)
        case 0: settings_.gpu_backend = settings_.gpu_backend == 0 ? 2 : 0; break;
#else
        case 0: settings_.gpu_backend = wrap_index(settings_.gpu_backend, delta, kGpuBackendCount); break;
#endif
        case 1: settings_.internal_scale = std::clamp(wrap_index(settings_.internal_scale - 1, delta, 4) + 1, 1, 4); break;
        case 2: settings_.hd_textures = !settings_.hd_textures; break;
        case 3: {
            constexpr std::array<int, 6> kFilterOrder{0, 2, 3, 4, 5, 6};
            int pos = 0;
            for (int k = 0; k < 6; ++k) if (kFilterOrder[static_cast<std::size_t>(k)] == settings_.xbrz_scale) pos = k;
            settings_.xbrz_scale = kFilterOrder[static_cast<std::size_t>(wrap_index(pos, delta, 6))];
            break;
        }
        case 4: settings_.shader_preset = wrap_index(settings_.shader_preset, delta, 9); break;
        case 5:
            settings_.resolution_index = wrap_index(settings_.resolution_index, delta, static_cast<int>(kResolutions.size()));
            settings_.fullscreen = false;
            resize_win = true;
            break;
        case 6: settings_.fullscreen = !settings_.fullscreen; break;
        case 7: settings_.scaling_mode = wrap_index(settings_.scaling_mode, delta, 4); break;
        case 8: settings_.texture_filter = wrap_index(settings_.texture_filter, delta, 5); break;
        case 9: settings_.frame_gen = wrap_index(settings_.frame_gen, delta, 3); break;
        case 10: settings_.framerate_mode = wrap_index(settings_.framerate_mode, delta, 4); break;
        case 11:
            settings_ = DisplaySettings{};
            resize_win = true;
            break;
        case 12:
            settings_open_ = false;
            eat_game_input_ = true;
            last_ui_activity_ = std::chrono::steady_clock::now();
            save_config(true);
            changed = false;
            break;
        default: changed = false; break;
        }
    } else if (menu_tab_ == 1) {
        switch (index) {
        case 0: settings_.sim_speed_mode = wrap_index(settings_.sim_speed_mode, delta, 2); break;
        case 1: settings_.vsync = !settings_.vsync; break;
        case 2: settings_.show_fps_hud = !settings_.show_fps_hud; break;
        case 3: settings_.prompt_style = wrap_index(settings_.prompt_style, delta, 5); break;
        case 4: settings_.show_control_hints = !settings_.show_control_hints; break;
        case 5: settings_.audio_quality = wrap_index(settings_.audio_quality, delta, 2); break;
        case 6:
            settings_.master_volume = std::clamp(settings_.master_volume + delta * 10, 0, 100);
            if (settings_.master_volume > 0 && settings_.muted && delta > 0) settings_.muted = false;
            break;
        case 7: settings_.muted = !settings_.muted; break;
        case 8:
            settings_.autosave_mode = wrap_index(settings_.autosave_mode, delta, 5);
            last_autosave_time_ = std::chrono::steady_clock::now();
            break;
        case 9: settings_.autosave_resume = wrap_index(settings_.autosave_resume, delta, 3); break;
        case 10: settings_.discord_rpc = !settings_.discord_rpc; break;
        case 11:
            changed = false;
            save_config(true);
            settings_open_ = false;
            eat_game_input_ = true;
            last_ui_activity_ = std::chrono::steady_clock::now();
            request_state_op(PendingStateOp::QuickSave);
            break;
        case 12:
            if (delta != 0 && (!autosave_info_.valid || !quicksave_info_.valid)) {
                desktop_load_slot_ = autosave_info_.valid ? 0 : 1;
            } else if (delta != 0) {
                desktop_load_slot_ = wrap_index(desktop_load_slot_, delta, 2);
            }
            changed = false;
            break;
        case 13:
            settings_open_ = false;
            eat_game_input_ = true;
            last_ui_activity_ = std::chrono::steady_clock::now();
            save_config(true);
            changed = false;
            break;
        default: changed = false; break;
        }
    } else if (menu_tab_ == 2) {
        // Controls tab: left/right toggles between Keyboard column (0) and Controller column (1).
        if (index < kGameActionCount && delta != 0) {
            controls_col_ = (controls_col_ == 0) ? 1 : 0;
            changed = false;
        } else if (index == kGameActionCount) {
            settings_.controls = ControlBindings::defaults();
        } else {
            settings_open_ = false;
            eat_game_input_ = true;
            last_ui_activity_ = std::chrono::steady_clock::now();
            save_config(true);
            changed = false;
        }
    } else {
        const int cheat_total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
        if (index >= 0 && index < CheatEngine::kBuiltinCount) {
            cheats_.toggle_builtin(index);
            save_config(true);
        } else if (index >= CheatEngine::kBuiltinCount && index < cheat_total) {
            auto &entry = cheats_.cwcheats()[static_cast<std::size_t>(index - CheatEngine::kBuiltinCount)];
            entry.enabled = !entry.enabled;
            save_config(true);
        } else if (index == cheat_total) {
            if (delta < 0) {
                cheats_.disable_all();
            } else {
                cheats_.reload_cwcheats();
                cheats_.apply_persisted_cwcheats(persisted_cwcheats_on_, persisted_cwcheats_off_);
            }
            const int new_total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
            menu_cursor_ = std::min(menu_cursor_, new_total + 1);
            cheats_scroll_ = std::min(cheats_scroll_, std::max(0, new_total - kCheatsVisibleRows));
            save_config(true);
        } else {
            settings_open_ = false;
            eat_game_input_ = true;
            last_ui_activity_ = std::chrono::steady_clock::now();
            save_config(true);
        }
        changed = false;
    }
    if (changed) {
        pending_gfx_apply_ = true;
        if (resize_win) pending_gfx_resize_ = true;
    }
}

void SdlHost::activate_menu_item(int index) {
    if (menu_tab_ == 2 && index < kGameActionCount) {
        capturing_action_ = index;
        capturing_pad_ = (controls_col_ == 1);
        return;
    }
    if (menu_tab_ == 1 && (index == 11 || index == 12)) {
        save_config(true);
        settings_open_ = false;
        eat_game_input_ = true;
        last_ui_activity_ = std::chrono::steady_clock::now();
        if (index == 11) {
            request_state_op(PendingStateOp::QuickSave);
        } else {
            const bool pick_quick = (desktop_load_slot_ == 1 && quicksave_info_.valid) ||
                                    (!autosave_info_.valid && quicksave_info_.valid);
            request_state_op(pick_quick ? PendingStateOp::QuickLoad : PendingStateOp::LoadAutoSave);
        }
        return;
    }
    const int close_idx = current_tab_item_count() - 1;
    if (index == close_idx) {
        settings_open_ = false;
        eat_game_input_ = true;
        last_ui_activity_ = std::chrono::steady_clock::now();
        save_config(true);
        return;
    }
    adjust_menu_item(index, 1);
}

void SdlHost::handle_overlay_mouse_move(float win_x, float win_y) {
#if !defined(P2_HAS_SDL3)
    (void)win_x; (void)win_y;
#else
    if (!settings_open_ || capturing_action_ >= 0) return;
    float rx = win_x, ry = win_y;
    if (renderer_ != nullptr) {
        SDL_RenderCoordinatesFromWindow(renderer_, win_x, win_y, &rx, &ry);
    } else if (window_ != nullptr) {
        int ww = 1, wh = 1, pw = 1, ph = 1;
        SDL_GetWindowSize(window_, &ww, &wh);
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        rx = (ww > 0) ? (win_x * static_cast<float>(pw) / static_cast<float>(ww)) : win_x;
        ry = (wh > 0) ? (win_y * static_cast<float>(ph) / static_cast<float>(wh)) : win_y;
    }
    const float lx = rx / std::max(ui_scale_, 1.0f);
    const float ly = ry / std::max(ui_scale_, 1.0f);
    const MenuLayout m = compute_layout(ui_logical_w_, ui_logical_h_);

    if (menu_tab_ == 2) {
        for (int row = 0; row < kControlsVisibleRows + 2; ++row) {
            const float y = m.row_y0 + static_cast<float>(row) * m.row_step;
            if (!point_in_rect(lx, ly, m.row_x, y, m.row_w, m.row_h)) continue;
            if (row < kControlsVisibleRows && controls_scroll_ + row < kGameActionCount) {
                menu_cursor_ = controls_scroll_ + row;
                controls_col_ = (lx >= m.row_x + 285.0f) ? 1 : 0;
            } else if (row == kControlsVisibleRows) {
                menu_cursor_ = kGameActionCount;
            } else if (row == kControlsVisibleRows + 1) {
                menu_cursor_ = kGameActionCount + 1;
            }
            return;
        }
        return;
    }

    if (menu_tab_ == 3) {
        const int total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
        for (int row = 0; row < kCheatsVisibleRows + 2; ++row) {
            const float y = m.row_y0 + static_cast<float>(row) * m.row_step;
            if (!point_in_rect(lx, ly, m.row_x, y, m.row_w, m.row_h)) continue;
            if (row < kCheatsVisibleRows && cheats_scroll_ + row < total) {
                menu_cursor_ = cheats_scroll_ + row;
            } else if (row == kCheatsVisibleRows) {
                menu_cursor_ = total;
            } else if (row == kCheatsVisibleRows + 1) {
                menu_cursor_ = total + 1;
            }
            return;
        }
        return;
    }

    const int count = current_tab_item_count();
    for (int i = 0; i < count; ++i) {
        const float y = m.row_y0 + static_cast<float>(i) * m.row_step;
        if (point_in_rect(lx, ly, m.row_x, y, m.row_w, m.row_h)) {
            menu_cursor_ = i;
            return;
        }
    }
#endif
}

void SdlHost::handle_overlay_mouse_click(float win_x, float win_y) {
#if !defined(P2_HAS_SDL3)
    (void)win_x; (void)win_y;
#else
    float rx = win_x, ry = win_y;
    if (renderer_ != nullptr) {
        SDL_RenderCoordinatesFromWindow(renderer_, win_x, win_y, &rx, &ry);
    } else if (window_ != nullptr) {
        int ww = 1, wh = 1, pw = 1, ph = 1;
        SDL_GetWindowSize(window_, &ww, &wh);
        SDL_GetWindowSizeInPixels(window_, &pw, &ph);
        rx = (ww > 0) ? (win_x * static_cast<float>(pw) / static_cast<float>(ww)) : win_x;
        ry = (wh > 0) ? (win_y * static_cast<float>(ph) / static_cast<float>(wh)) : win_y;
    } else {
        return;
    }
    const float lx = rx / std::max(ui_scale_, 1.0f);
    const float ly = ry / std::max(ui_scale_, 1.0f);
    const MenuLayout m = compute_layout(ui_logical_w_, ui_logical_h_);

    if (!settings_open_) {
        if (point_in_rect(lx, ly, m.pill_x, m.pill_y, m.pill_w, m.pill_h)) {
            settings_open_ = true;
            eat_game_input_ = true;
            menu_cursor_ = std::min(menu_cursor_, current_tab_item_count() - 1);
        }
        return;
    }

    if (capturing_action_ >= 0) {
        capturing_action_ = -1;
        return;
    }

    if (point_in_rect(lx, ly, m.close_x, m.close_y, m.close_w, m.close_h) ||
        !point_in_rect(lx, ly, m.panel_x, m.panel_y, m.panel_w, m.panel_h)) {
        settings_open_ = false;
        eat_game_input_ = true;
        last_ui_activity_ = std::chrono::steady_clock::now();
        save_config(true);
        return;
    }

    for (int t = 0; t < 4; ++t) {
        if (point_in_rect(lx, ly, m.tab_x[t], m.tab_y, m.tab_w, m.tab_h)) {
            menu_tab_ = t;
            menu_cursor_ = 0;
            controls_scroll_ = 0;
            cheats_scroll_ = 0;
            return;
        }
    }

    if (menu_tab_ == 2) {
        for (int row = 0; row < kControlsVisibleRows + 2; ++row) {
            const float y = m.row_y0 + static_cast<float>(row) * m.row_step;
            if (!point_in_rect(lx, ly, m.row_x, y, m.row_w, m.row_h)) continue;
            if (row < kControlsVisibleRows && controls_scroll_ + row < kGameActionCount) {
                menu_cursor_ = controls_scroll_ + row;
                controls_col_ = (lx >= m.row_x + 285.0f) ? 1 : 0;
                activate_menu_item(menu_cursor_);
            } else if (row == kControlsVisibleRows) {
                activate_menu_item(kGameActionCount);
            } else if (row == kControlsVisibleRows + 1) {
                activate_menu_item(kGameActionCount + 1);
            }
            return;
        }
        return;
    }

    if (menu_tab_ == 3) {
        const int total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
        for (int row = 0; row < kCheatsVisibleRows + 2; ++row) {
            const float y = m.row_y0 + static_cast<float>(row) * m.row_step;
            if (!point_in_rect(lx, ly, m.row_x, y, m.row_w, m.row_h)) continue;
            if (row < kCheatsVisibleRows && cheats_scroll_ + row < total) {
                menu_cursor_ = cheats_scroll_ + row;
                activate_menu_item(menu_cursor_);
            } else if (row == kCheatsVisibleRows) {
                menu_cursor_ = total;
                const float mid = m.row_x + 318.0f;
                adjust_menu_item(total, lx < mid ? -1 : 1);
            } else if (row == kCheatsVisibleRows + 1) {
                activate_menu_item(total + 1);
            }
            return;
        }
        return;
    }

    const int count = current_tab_item_count();
    const int action_start = (menu_tab_ == 1) ? (count - 3) : (count - 2);
    for (int i = 0; i < count; ++i) {
        const float y = m.row_y0 + static_cast<float>(i) * m.row_step;
        if (point_in_rect(lx, ly, m.row_x, y, m.row_w, m.row_h)) {
            menu_cursor_ = i;
            if (i < action_start) {
                const float mid = m.row_x + 305.0f;
                adjust_menu_item(i, (lx >= m.row_x + 170.0f && lx < mid) ? -1 : 1);
            } else {
                activate_menu_item(i);
            }
            return;
        }
    }
#endif
}

void SdlHost::pump_events(bool force) {
#if !defined(P2_HAS_SDL3)
    (void)force;
#else
    if (window_ == nullptr) return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && (now - last_pump_) < std::chrono::milliseconds(2)) {
        return;
    }
    last_pump_ = now;

    const auto sync_controls_scroll = [this]() {
        if (menu_tab_ == 2 && menu_cursor_ < kGameActionCount) {
            if (menu_cursor_ < controls_scroll_) controls_scroll_ = menu_cursor_;
            else if (menu_cursor_ >= controls_scroll_ + kControlsVisibleRows) {
                controls_scroll_ = menu_cursor_ - kControlsVisibleRows + 1;
            }
        } else if (menu_tab_ == 3) {
            const int total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
            if (menu_cursor_ < total) {
                if (menu_cursor_ < cheats_scroll_) cheats_scroll_ = menu_cursor_;
                else if (menu_cursor_ >= cheats_scroll_ + kCheatsVisibleRows) {
                    cheats_scroll_ = menu_cursor_ - kCheatsVisibleRows + 1;
                }
            }
        }
    };

#if defined(P2_ANDROID_APP)
    const auto resume_mobile = [&]() {
        settings_open_ = false;
        capturing_action_ = -1;
        eat_game_input_ = true;
        last_touch_activity_ = now;
        save_config(true);
    };
    const auto mobile_option = [&](int row, int delta, bool activate) {
        if (menu_tab_ == 0 && row < mobile_row_counts[0]) {
            adjust_menu_item(mobile_video[row].index, delta);
        } else if (menu_tab_ == 1 && row < mobile_row_counts[1]) {
            adjust_menu_item(mobile_audio[row].index, delta);
        } else if (menu_tab_ == 2 && row < mobile_row_counts[2]) {
            switch (row) {
            case 0: settings_.show_control_hints = !settings_.show_control_hints; break;
            case 1: touch_auto_fade_ = !touch_auto_fade_; break;
            case 2: touch_size_ = wrap_index(touch_size_, delta, 3); break;
            case 3: touch_left_handed_ = !touch_left_handed_; break;
            case 4:
                touch_haptics_ = !touch_haptics_;
                if (touch_haptics_) mobile_touch_feedback();
                break;
            case 5:
                mobile_keep_awake_ = !mobile_keep_awake_;
                if (mobile_keep_awake_) SDL_DisableScreenSaver();
                else SDL_EnableScreenSaver();
                break;
            }
            save_config(true);
        } else if (menu_tab_ == 3) {
            if (row == 0) {
                mobile_pad_action_ = wrap_index(mobile_pad_action_, delta, kGameActionCount);
            } else if (row == 1 && activate) {
                capturing_pad_ = true;
                capturing_action_ = mobile_pad_action_;
            } else if (row == 2 && activate) {
                settings_.controls.pad_button = ControlBindings::defaults().pad_button;
                input_.set_bindings(settings_.controls);
                save_config(true);
            }
        } else if (menu_tab_ == 4 && row < mobile_row_counts[4]) {
            if (row == 0 && active_backend_ >= 2) {
                settings_.shader_preset = wrap_index(settings_.shader_preset, delta, 9);
            } else if (row == 1) {
                if (active_backend_ >= 2) {
                    settings_.texture_filter = wrap_index(settings_.texture_filter, delta, 5);
                } else {
                    const int current = settings_.texture_filter >= 2 ?
                        (settings_.texture_filter == 3 ? 3 : 2) : settings_.texture_filter;
                    settings_.texture_filter = wrap_index(current, delta, 4);
                }
            } else {
                return;
            }
            pending_gfx_apply_ = true;
        } else if (menu_tab_ == 5) {
            const int total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
            if (row < kMobileCheatsPageRows) {
                const int idx = cheats_scroll_ + row;
                if (idx >= 0 && idx < CheatEngine::kBuiltinCount) {
                    cheats_.toggle_builtin(idx);
                    save_config(true);
                } else if (idx >= CheatEngine::kBuiltinCount && idx < total) {
                    auto &entry = cheats_.cwcheats()[static_cast<std::size_t>(idx - CheatEngine::kBuiltinCount)];
                    entry.enabled = !entry.enabled;
                    save_config(true);
                }
            } else if (row == kMobileCheatsPageRows) {
                const int page_count = std::max(1, (total + kMobileCheatsPageRows - 1) / kMobileCheatsPageRows);
                const int cur_page = std::clamp(cheats_scroll_ / kMobileCheatsPageRows, 0, page_count - 1);
                if (page_count > 1) {
                    const int next_page = wrap_index(cur_page, delta >= 0 ? 1 : -1, page_count);
                    cheats_scroll_ = next_page * kMobileCheatsPageRows;
                } else {
                    cheats_.reload_cwcheats();
                    cheats_.apply_persisted_cwcheats(persisted_cwcheats_on_, persisted_cwcheats_off_);
                }
            }
        } else if (menu_tab_ == 6) {
            if (row == 0) {
                settings_.autosave_mode = wrap_index(settings_.autosave_mode, delta, 5);
                last_autosave_time_ = std::chrono::steady_clock::now();
                save_config(true);
            } else if (row == 1) {
                settings_.autosave_resume = wrap_index(settings_.autosave_resume, delta, 3);
                save_config(true);
            } else if (row == 2 && activate) {
                resume_mobile();
                request_state_op(PendingStateOp::QuickSave);
            } else if (row == 3 && activate) {
                resume_mobile();
                request_state_op(PendingStateOp::LoadAutoSave);
            } else if (row == 4 && activate) {
                resume_mobile();
                request_state_op(PendingStateOp::QuickLoad);
            }
        }
    };
#endif

    for (;;) {
        SDL_Event ev{};
        if (next_auto_host_key_ < auto_host_keys_.size() &&
            auto_host_keys_[next_auto_host_key_].frame <= presented_frames_) {
            ev.key.type = SDL_EVENT_KEY_DOWN;
            ev.key.key = auto_host_keys_[next_auto_host_key_++].key;
            ev.key.windowID = SDL_GetWindowID(window_);
        } else if (!SDL_PollEvent(&ev)) {
            break;
        } else if (script_only_input_ && ev.type != SDL_EVENT_QUIT &&
                   !(ev.type >= SDL_EVENT_WINDOW_FIRST && ev.type <= SDL_EVENT_WINDOW_LAST)) {
            continue;
        }
        if (ev.type >= SDL_EVENT_WINDOW_FIRST && ev.type <= SDL_EVENT_WINDOW_LAST &&
            ev.window.windowID != SDL_GetWindowID(window_)) continue;
        if (capturing_action_ >= 0) {
            int code = 0;
            const int cap_res = InputManager::try_capture_binding_event(ev, capturing_pad_, code);
            if (cap_res < 0) {
                capturing_action_ = -1;
                continue;
            }
            if (cap_res > 0) {
                const auto idx = static_cast<std::size_t>(capturing_action_);
                if (capturing_pad_) {
                    settings_.controls.pad_button[idx] = code;
                } else {
                    settings_.controls.key_primary[idx] = code;
                    settings_.controls.key_secondary[idx] = 0;
                }
                capturing_action_ = -1;
                input_.set_bindings(settings_.controls);
                save_config(true);
                continue;
            }
        }

#if defined(P2_ANDROID_APP)
        if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST || ev.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
            touch_fingers_.clear();
            touch_pressed_ = 0;
            if (ev.type == SDL_EVENT_WILL_ENTER_BACKGROUND && autosave_eligible_now() && runtime_ != nullptr) {
                if (snapshot_environment_safe()) {
                    std::filesystem::path backup = autosave_backup_path();
                    if (capture_savestate_file(*runtime_, gpu_.ge(), state_disc_id_, state_profile_id_, autosave_path(), &backup)) {
                        last_autosave_time_ = now;
                        refresh_savestate_info();
                    }
                }
            }
        }
        if (ev.type == SDL_EVENT_FINGER_DOWN || ev.type == SDL_EVENT_FINGER_MOTION ||
            ev.type == SDL_EVENT_FINGER_UP || ev.type == SDL_EVENT_FINGER_CANCELED) {
            last_touch_activity_ = now;
            const auto finger = ev.tfinger.fingerID;
            if (ev.type == SDL_EVENT_FINGER_UP || ev.type == SDL_EVENT_FINGER_CANCELED) {
                touch_fingers_.erase(finger);
                continue;
            }
            const float x = ev.tfinger.x * ui_logical_w_;
            const float y = ev.tfinger.y * ui_logical_h_;
            const bool down = ev.type == SDL_EVENT_FINGER_DOWN;
            if (settings_open_) {
                if (!down) continue;
                const auto m = mobile_menu(ui_logical_w_, ui_logical_h_);
                if (point_in_rect(x,y,m.x,m.y,m.w,36)) {
                    const float tab_width = m.w / mobile_tab_count;
                    menu_tab_ = std::clamp(static_cast<int>((x-m.x)/tab_width),0,mobile_tab_count-1);
                    menu_cursor_ = 0;
                    cheats_scroll_ = 0;
                    capturing_action_ = -1;
                } else if (point_in_rect(x,y,m.x,m.y+226,m.w,34)) {
                    resume_mobile();
                } else if (x >= m.x && x <= m.x+m.w && y >= m.y+44 && y < m.y+218) {
                    const int row = static_cast<int>((y-m.y-44)/m.row_h);
                    const int delta = x < m.x + m.w*0.42f ? -1 : 1;
                    menu_cursor_ = row;
                    if (capturing_action_ >= 0) capturing_action_ = -1;
                    else mobile_option(row, delta, true);
                }
            } else {
                std::uint32_t mask = 0u;
                for (const auto &button : mobile_buttons(ui_logical_w_, ui_logical_h_, touch_size_, touch_left_handed_)) {
                    if (!point_in_rect(x,y,button.x,button.y,button.w,button.h)) continue;
                    if (button.mask == 0u && down) {
                        settings_open_ = true;
                        menu_tab_ = 0;
                        menu_cursor_ = 0;
                        cheats_scroll_ = 0;
                        touch_fingers_.clear();
                        touch_pressed_ = 0;
                    } else if (settings_.show_control_hints) {
                        mask = button.mask;
                    }
                    break;
                }
                if (!settings_open_) {
                    touch_fingers_[finger] = mask;
                    if (down && mask != 0u) {
                        touch_pressed_ |= mask;
                        if (touch_haptics_) mobile_touch_feedback();
                    }
                }
            }
            continue;
        }
#endif

        if (ev.type == SDL_EVENT_MOUSE_MOTION) {
            last_ui_activity_ = now;
            handle_overlay_mouse_move(ev.motion.x, ev.motion.y);
            if (!settings_open_) input_.handle_sdl_event(ev, window_);
            continue;
        }
        if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
            last_ui_activity_ = now;
            const bool was_open = settings_open_;
            handle_overlay_mouse_click(ev.button.x, ev.button.y);
            if (!was_open && !settings_open_) input_.handle_sdl_event(ev, window_);
            continue;
        }
        if (ev.type == SDL_EVENT_MOUSE_WHEEL && settings_open_ && (menu_tab_ == 2 || menu_tab_ == 3)) {
            if (menu_tab_ == 2) {
                if (ev.wheel.y > 0.0f) controls_scroll_ = std::max(0, controls_scroll_ - 1);
                else if (ev.wheel.y < 0.0f) controls_scroll_ = std::min(kGameActionCount - kControlsVisibleRows, controls_scroll_ + 1);
            } else {
                const int total = CheatEngine::kBuiltinCount + static_cast<int>(cheats_.cwcheats().size());
                const int max_scroll = std::max(0, total - kCheatsVisibleRows);
                if (ev.wheel.y > 0.0f) cheats_scroll_ = std::max(0, cheats_scroll_ - 1);
                else if (ev.wheel.y < 0.0f) cheats_scroll_ = std::min(max_scroll, cheats_scroll_ + 1);
            }
            continue;
        }
        if (ev.type == SDL_EVENT_KEY_DOWN) {
            if ((ev.key.key == SDLK_F1 || ev.key.key == SDLK_F10) && !ev.key.repeat) {
                capturing_action_ = -1;
                settings_open_ = !settings_open_;
                if (!settings_open_) save_config(true);
                else refresh_savestate_info();
                eat_game_input_ = true;
                last_ui_activity_ = now;
#if defined(P2_ANDROID_APP)
                menu_cursor_ = 0;
                last_touch_activity_ = now;
#else
                menu_cursor_ = std::min(menu_cursor_, current_tab_item_count() - 1);
#endif
                continue;
            }
            if (ev.key.key == SDLK_F5 && !ev.key.repeat && capturing_action_ < 0) {
                settings_open_ = false;
                eat_game_input_ = true;
                last_ui_activity_ = now;
                request_state_op(PendingStateOp::QuickSave);
                continue;
            }
            if (ev.key.key == SDLK_F9 && !ev.key.repeat && capturing_action_ < 0) {
                settings_open_ = false;
                eat_game_input_ = true;
                last_ui_activity_ = now;
                refresh_savestate_info();
                if (autosave_info_.valid && (!quicksave_info_.valid || autosave_info_.timestamp_epoch >= quicksave_info_.timestamp_epoch)) {
                    request_state_op(PendingStateOp::LoadAutoSave);
                } else if (quicksave_info_.valid) {
                    request_state_op(PendingStateOp::QuickLoad);
                } else {
                    show_toast("No Auto-Save or Quick-Save found yet", 3.0);
                }
                continue;
            }
#if defined(P2_ANDROID_APP)
            if (settings_open_) {
                switch (ev.key.key) {
                case SDLK_ESCAPE: case SDLK_BACKSPACE: resume_mobile(); break;
                case SDLK_TAB:
                    menu_tab_ = wrap_index(menu_tab_, 1, mobile_tab_count);
                    menu_cursor_ = 0;
                    cheats_scroll_ = 0;
                    break;
                case SDLK_UP: case SDLK_DOWN:
                    menu_cursor_ = wrap_index(menu_cursor_, ev.key.key == SDLK_UP ? -1 : 1,
                                              mobile_row_counts[menu_tab_]);
                    break;
                case SDLK_LEFT: mobile_option(menu_cursor_, -1, false); break;
                case SDLK_RIGHT: mobile_option(menu_cursor_, 1, false); break;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                    mobile_option(menu_cursor_, 1, true);
                    break;
                }
                continue;
            }
#else
            if (settings_open_) {
                const int count = current_tab_item_count();
                switch (ev.key.key) {
                case SDLK_ESCAPE:
                case SDLK_BACKSPACE:
                    settings_open_ = false;
                    eat_game_input_ = true;
                    last_ui_activity_ = now;
                    save_config(true);
                    break;
                case SDLK_TAB:
                case SDLK_E:
                    menu_tab_ = wrap_index(menu_tab_, 1, 4);
                    menu_cursor_ = 0;
                    controls_scroll_ = 0;
                    cheats_scroll_ = 0;
                    break;
                case SDLK_Q:
                    menu_tab_ = wrap_index(menu_tab_, -1, 4);
                    menu_cursor_ = 0;
                    controls_scroll_ = 0;
                    cheats_scroll_ = 0;
                    break;
                case SDLK_UP:
                case SDLK_W:
                    menu_cursor_ = wrap_index(menu_cursor_, -1, count);
                    sync_controls_scroll();
                    break;
                case SDLK_DOWN:
                case SDLK_S:
                    menu_cursor_ = wrap_index(menu_cursor_, 1, count);
                    sync_controls_scroll();
                    break;
                case SDLK_LEFT:
                case SDLK_A:
                    adjust_menu_item(menu_cursor_, -1);
                    break;
                case SDLK_RIGHT:
                case SDLK_D:
                    adjust_menu_item(menu_cursor_, 1);
                    break;
                case SDLK_RETURN:
                case SDLK_KP_ENTER:
                case SDLK_SPACE:
                    activate_menu_item(menu_cursor_);
                    break;
                default:
                    break;
                }
                continue;
            }
#endif
        }
#if defined(P2_ANDROID_APP)
        if (settings_open_ && ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            const auto button = ev.gbutton.button;
            if (button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
                menu_tab_ = wrap_index(menu_tab_, button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ? -1 : 1,
                                       mobile_tab_count);
                menu_cursor_ = 0;
                cheats_scroll_ = 0;
            } else if (button == SDL_GAMEPAD_BUTTON_DPAD_UP || button == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
                menu_cursor_ = wrap_index(menu_cursor_, button == SDL_GAMEPAD_BUTTON_DPAD_UP ? -1 : 1,
                                          mobile_row_counts[menu_tab_]);
            } else if (button == SDL_GAMEPAD_BUTTON_DPAD_LEFT || button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
                mobile_option(menu_cursor_, button == SDL_GAMEPAD_BUTTON_DPAD_LEFT ? -1 : 1, false);
            } else if (button == SDL_GAMEPAD_BUTTON_SOUTH) {
                mobile_option(menu_cursor_, 1, true);
            } else if (button == SDL_GAMEPAD_BUTTON_EAST || button == SDL_GAMEPAD_BUTTON_BACK ||
                       button == SDL_GAMEPAD_BUTTON_GUIDE) {
                resume_mobile();
            }
            continue;
        }
#endif
        if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
                capturing_action_ = -1;
                settings_open_ = !settings_open_;
                eat_game_input_ = true;
                last_ui_activity_ = now;
                continue;
            }
            if (settings_open_) {
                const int count = current_tab_item_count();
                switch (ev.gbutton.button) {
                case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
                    menu_tab_ = wrap_index(menu_tab_, -1, 4);
                    menu_cursor_ = 0;
                    controls_scroll_ = 0;
                    cheats_scroll_ = 0;
                    break;
                case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
                    menu_tab_ = wrap_index(menu_tab_, 1, 4);
                    menu_cursor_ = 0;
                    controls_scroll_ = 0;
                    cheats_scroll_ = 0;
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_UP:
                    menu_cursor_ = wrap_index(menu_cursor_, -1, count);
                    sync_controls_scroll();
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
                    menu_cursor_ = wrap_index(menu_cursor_, 1, count);
                    sync_controls_scroll();
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
                    adjust_menu_item(menu_cursor_, -1);
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
                    adjust_menu_item(menu_cursor_, 1);
                    break;
                case SDL_GAMEPAD_BUTTON_SOUTH:
                    activate_menu_item(menu_cursor_);
                    break;
                case SDL_GAMEPAD_BUTTON_EAST:
                case SDL_GAMEPAD_BUTTON_BACK:
                    settings_open_ = false;
                    eat_game_input_ = true;
                    last_ui_activity_ = now;
                    save_config(true);
                    break;
                default:
                    break;
                }
                continue;
            }
        }
        if (ev.type == SDL_EVENT_JOYSTICK_HAT_MOTION && settings_open_) {
#if defined(P2_ANDROID_APP)
            continue;
#else
            // A recognised gamepad also reports its d-pad as a joystick hat. The gamepad button events above
            // already moved the cursor, so reading the hat too made every press move two steps.
            if (SDL_IsGamepad(ev.jhat.which)) continue;
            const int count = current_tab_item_count();
            if ((ev.jhat.value & SDL_HAT_UP) != 0u) { menu_cursor_ = wrap_index(menu_cursor_, -1, count); sync_controls_scroll(); }
            else if ((ev.jhat.value & SDL_HAT_DOWN) != 0u) { menu_cursor_ = wrap_index(menu_cursor_, 1, count); sync_controls_scroll(); }
            else if ((ev.jhat.value & SDL_HAT_LEFT) != 0u) adjust_menu_item(menu_cursor_, -1);
            else if ((ev.jhat.value & SDL_HAT_RIGHT) != 0u) adjust_menu_item(menu_cursor_, 1);
            continue;
#endif
        }
        if (ev.type == SDL_EVENT_WINDOW_RESIZED) {
            if (active_backend_ == 1) d3d11_gpu_.on_window_resized();
            else if (active_backend_ >= 2) sdl_gpu_.on_window_resized();
            update_title();
        }
        input_.handle_sdl_event(ev, window_);
        if (ev.type == SDL_EVENT_GAMEPAD_ADDED || ev.type == SDL_EVENT_GAMEPAD_REMOVED) {
            apply_window_and_graphics(false);
        }
    }

    if (pending_gfx_apply_) {
        const bool do_resize = pending_gfx_resize_;
        pending_gfx_apply_ = false;
        pending_gfx_resize_ = false;
        apply_window_and_graphics(do_resize);
        apply_framerate_setting();
        save_config(true);
    }

    last_pad_ = input_.poll(window_);
#if defined(P2_ANDROID_APP)
    last_pad_.buttons |= touch_pressed_;
    touch_pressed_ = 0;
    for (const auto &[finger, mask] : touch_fingers_) last_pad_.buttons |= mask;
#endif

    if (script_only_input_) {
        const bool quit = last_pad_.quit_requested;
        last_pad_ = PadSnapshot{};
        last_pad_.quit_requested = quit;
    }
    if (last_pad_.toggle_fullscreen) {
        settings_.fullscreen = !settings_.fullscreen;
        apply_window_and_graphics(false);
        save_config();
    }
    if (last_pad_.toggle_30hz_lock) {
        settings_.framerate_mode = settings_.framerate_mode == 0 ? 1 : (settings_.framerate_mode == 1 ? 3 : 0);
        apply_framerate_setting();
        save_config();
    }
    if (settings_open_) {
        last_pad_.buttons = 0u;
        last_pad_.lx = 0x80u;
        last_pad_.ly = 0x80u;
        eat_game_input_ = true;
    } else if (eat_game_input_) {
        if (last_pad_.buttons == 0u) {
            eat_game_input_ = false;
        } else {
            last_pad_.buttons = 0u;
            last_pad_.lx = 0x80u;
            last_pad_.ly = 0x80u;
        }
    } else if (last_pad_.buttons != 0u) {
        seen_game_input_ = true;
    }

    if (runtime_ != nullptr && !headless_) {
        if (last_pad_.quit_requested && !exit_save_done_) {
            if (autosave_eligible_now()) {
                ++exit_save_wait_frames_;
                if (pending_state_op_ != PendingStateOp::AutoSaveThenQuit) {
                    request_state_op(PendingStateOp::AutoSaveThenQuit);
                }
            } else {
                exit_save_done_ = true;
            }
        }
        if (!startup_autosave_checked_ && presented_frames_ >= 10u) {
            startup_autosave_checked_ = true;
            refresh_savestate_info();
            if (autosave_info_.valid && pending_state_op_ == PendingStateOp::None) {
                if (settings_.autosave_resume == 1) {
                    request_state_op(PendingStateOp::LoadAutoSave);
                } else if (settings_.autosave_resume == 0) {
                    const std::string ts = format_savestate_timestamp(autosave_info_.timestamp_epoch);
                    show_toast("Auto-Save ready" + (ts.empty() ? "" : (" (" + ts + ")")) + " - Press F9 or F1 to Resume", 9.0);
                }
            }
        }
        const int interval_s = autosave_interval_seconds(settings_.autosave_mode);
        if (interval_s > 0 && !settings_open_ && pending_state_op_ == PendingStateOp::None &&
            autosave_eligible_now() && snapshot_environment_safe()) {
            const double elapsed_s = std::chrono::duration<double>(now - last_autosave_time_).count();
            if (elapsed_s >= static_cast<double>(interval_s)) {
                request_state_op(PendingStateOp::AutoSave);
            }
        }
    }
#endif
}

void SdlHost::apply_auto_input(PadSnapshot &snap) const {
    for (const auto &ev : auto_inputs_) {
        if (presented_frames_ >= ev.start_frame && presented_frames_ <= ev.end_frame) {
            snap.buttons |= ev.buttons;
        }
    }
}

PadSnapshot SdlHost::poll_input() {
#if defined(__3DS__)
    if (!headless_) {
        ctr_host_poll_input(last_pad_, last_pad_.quit_requested);
    }
    PadSnapshot snap = last_pad_;
    apply_auto_input(snap);
    if (script_only_input_ && snap.buttons != 0u) seen_game_input_ = true;
    return snap;
#else
    pump_events(false);
    PadSnapshot snap = last_pad_;
    apply_auto_input(snap);
    if (script_only_input_ && snap.buttons != 0u) seen_game_input_ = true;
    return snap;
#endif
}

std::string SdlHost::frame_dump_path() const {
    if (dump_frames_.empty()) return dump_frame_path_;
    if (!std::binary_search(dump_frames_.begin(), dump_frames_.end(), presented_frames_)) return {};
    if (dump_frames_.size() == 1) return dump_frame_path_;
    const std::filesystem::path path(dump_frame_path_);
    return (path.parent_path() / (path.stem().string() + "-" + std::to_string(presented_frames_) +
        path.extension().string())).string();
}

void SdlHost::maybe_dump_frame(std::size_t non_black_pixels) {
    if (dump_frame_path_.empty() || frame_rgba_.size() < static_cast<std::size_t>(kPspWidth) * kPspHeight) return;
    const std::string path = frame_dump_path();
    if (path.empty()) return;
    const bool periodic = (presented_frames_ % 30u) == 0u || (max_frames_ > 0u && presented_frames_ == max_frames_);
    const bool first_lit = !dumped_non_black_ && non_black_pixels > 0u;
    if (dump_frames_.empty() && !first_lit && !periodic) return;
    if (first_lit) dumped_non_black_ = true;
    write_ppm_rgba(path, static_cast<int>(kPspWidth), static_cast<int>(kPspHeight), frame_rgba_.data());
    if (first_lit || log_display_) {
        std::cout << "[sdl] Dumped frame #" << presented_frames_ << " to " << path
                  << " (non_black=" << non_black_pixels << ")\n";
    }
}

void SdlHost::maybe_dump_hw_frame() {
#if defined(__3DS__)
    return;
#else
    if (dump_frame_path_.empty() || active_backend_ == 0 || last_hw_dump_frame_ == presented_frames_) return;
    const std::string path = frame_dump_path();
    if (path.empty()) return;
    const bool periodic = (presented_frames_ % 30u) == 0u || (max_frames_ > 0u && presented_frames_ == max_frames_);
    if (dump_frames_.empty() && dumped_non_black_ && !periodic) return;

    std::vector<std::uint32_t> bb;
    int bw = 0, bh = 0;
    const bool captured = (active_backend_ == 1)
        ? d3d11_gpu_.capture_backbuffer_rgba(bb, bw, bh)
        : sdl_gpu_.capture_backbuffer_rgba(bb, bw, bh);
    if (!captured || bb.empty()) return;
    last_hw_dump_frame_ = presented_frames_;

    std::size_t non_black = 0u;
    for (const std::uint32_t px : bb) {
        if ((px & 0x00FFFFFFu) != 0u) ++non_black;
    }
    const bool first_lit = !dumped_non_black_ && non_black > 0u;
    if (dump_frames_.empty() && !first_lit && !periodic) return;
    if (first_lit) dumped_non_black_ = true;
    write_ppm_rgba(path, bw, bh, bb.data());
    if (first_lit || log_display_) {
        std::cout << "[sdl] Dumped " << gpu_backend_tag(active_backend_) << " frame #"
                  << presented_frames_ << " (" << bw << "x" << bh << ") to " << path
                  << " (non_black=" << non_black << ")\n";
    }
#endif
}

void SdlHost::render_overlay(int backend_kind) {
#if defined(P2_HAS_SDL3)
    int out_w = 960;
    int out_h = 544;
    if (backend_kind == 1) {
        out_w = d3d11_gpu_.output_width();
        out_h = d3d11_gpu_.output_height();
    } else if (backend_kind >= 2) {
        out_w = sdl_gpu_.output_width();
        out_h = sdl_gpu_.output_height();
    } else if (renderer_ != nullptr) {
        SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    } else {
        return;
    }

    const float sx = static_cast<float>(out_w) / 458.0f;
    const float sy = static_cast<float>(out_h) / 280.0f;
    ui_scale_ = std::max(1.0f, std::min(sx, sy));
    ui_logical_w_ = static_cast<float>(out_w) / ui_scale_;
    ui_logical_h_ = static_cast<float>(out_h) / ui_scale_;

    const auto fill_rect = [&](float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        if (backend_kind == 1) d3d11_gpu_.fill_rect(x, y, w, h, r, g, b, a);
        else if (backend_kind >= 2) sdl_gpu_.fill_rect(x, y, w, h, r, g, b, a);
        else {
            const SDL_FRect rc{x, y, w, h};
            SDL_SetRenderDrawColor(renderer_, r, g, b, a);
            SDL_RenderFillRect(renderer_, &rc);
        }
    };
    const auto stroke_rect = [&](float x, float y, float w, float h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        if (backend_kind == 1) d3d11_gpu_.stroke_rect(x, y, w, h, r, g, b, a);
        else if (backend_kind >= 2) sdl_gpu_.stroke_rect(x, y, w, h, r, g, b, a);
        else {
            const SDL_FRect rc{x, y, w, h};
            SDL_SetRenderDrawColor(renderer_, r, g, b, a);
            SDL_RenderRect(renderer_, &rc);
        }
    };
    const auto draw_text = [&](float x, float y, const char *txt, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        if (backend_kind == 1) d3d11_gpu_.draw_text(x, y, txt, r, g, b, a);
        else if (backend_kind >= 2) sdl_gpu_.draw_text(x, y, txt, r, g, b, a);
        else {
            SDL_SetRenderDrawColor(renderer_, r, g, b, a);
            SDL_RenderDebugText(renderer_, x, y, txt);
        }
    };

    if (backend_kind == 1) d3d11_gpu_.begin_overlay(ui_scale_, ui_logical_w_, ui_logical_h_);
    else if (backend_kind >= 2) sdl_gpu_.begin_overlay(ui_scale_, ui_logical_w_, ui_logical_h_);
    else {
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        SDL_SetRenderScale(renderer_, ui_scale_, ui_scale_);
    }

#if defined(P2_ANDROID_APP)
    const auto button = [&](float x, float y, float w, float h, const char *caption, bool active) {
        fill_rect(x,y,w,h,active ? 52 : 14,active ? 89 : 27,active ? 145 : 45,210);
        stroke_rect(x,y,w,h,115,160,222,240);
        draw_text(x + (w-static_cast<float>(std::strlen(caption))*8.0f)/2.0f,y+h/2.0f-4.0f,
                  caption,242,247,255,255);
    };
    if (!settings_open_) {
        const float idle = std::chrono::duration<float>(std::chrono::steady_clock::now() -
                                                        last_touch_activity_).count();
        const bool held = std::any_of(touch_fingers_.begin(), touch_fingers_.end(),
                                      [](const auto &finger) { return finger.second != 0u; });
        const float opacity = touch_auto_fade_ && !held ?
            1.0f - 0.80f * std::clamp((idle - 3.0f) / 0.65f, 0.0f, 1.0f) : 1.0f;
        for (const auto &item : mobile_buttons(ui_logical_w_, ui_logical_h_, touch_size_, touch_left_handed_)) {
            if (item.mask != 0u && !settings_.show_control_hints) continue;
            const bool pressed = (last_pad_.buttons & item.mask) != 0u;
            const float alpha = item.mask == 0u ? std::max(opacity, 0.65f) : opacity;
            const float radius = item.mask & (psp_button::kTriangle | psp_button::kCross |
                                              psp_button::kCircle | psp_button::kSquare) ? item.h/2 : 7.0f;
            constexpr int bands = 12;
            const float band_height = item.h / bands;
            for (int band = 0; band < bands; ++band) {
                const float y = band * band_height;
                const float corner = std::max(0.0f, radius - std::min(y+band_height/2,
                                                                     item.h-y-band_height/2));
                const float inset = radius - std::sqrt(radius*radius - corner*corner);
                fill_rect(item.x+inset,item.y+y,item.w-2*inset,band_height,255,255,255,
                          static_cast<std::uint8_t>((pressed ? 98 : 44)*alpha));
            }
            const float label_x = item.x + (item.w-static_cast<float>(std::strlen(item.label))*8.0f)/2;
            const float label_y = item.y + item.h/2 - 4;
            draw_text(label_x+1,label_y+1,item.label,0,0,0,static_cast<std::uint8_t>(142*alpha));
            draw_text(label_x,label_y,item.label,255,255,255,static_cast<std::uint8_t>(225*alpha));
        }
    } else {
        const auto m = mobile_menu(ui_logical_w_,ui_logical_h_);
        fill_rect(m.x,m.y,m.w,266,10,18,32,238);
        const float tab_width = m.w / mobile_tab_count;
        for (int i=0; i<mobile_tab_count; ++i)
            button(m.x+i*tab_width,m.y,tab_width,36,mobile_tabs[i],menu_tab_==i);
        const auto option = [&](std::size_t row, const char *label, const char *value) {
            const float y = m.y+44+static_cast<float>(row)*m.row_h;
            fill_rect(m.x+8,y,m.w-16,26,27,43,66,240);
            if (static_cast<int>(row) == menu_cursor_) stroke_rect(m.x+8,y,m.w-16,26,115,160,222,180);
            draw_text(m.x+16,y+11,label,228,239,250,255);
            draw_text(m.x+m.w/2,y+11,value,255,223,150,255);
        };
        if (menu_tab_==0) {
            const char *renderer = gpu_backend_label(active_backend_);
            if (active_backend_ != settings_.gpu_backend)
                renderer = settings_.gpu_backend == 2 ? "Vulkan after restart" : "Software after restart";
            const char *values[] = {renderer,internal_res_label(settings_.internal_scale),
                settings_.hd_textures ? "On" : "Off",frame_gen_label(settings_.frame_gen),
                framerate_label(settings_.framerate_mode),mobile_aspect_modes[settings_.scaling_mode]};
            for (std::size_t i=0;i<std::size(mobile_video);++i) option(i,mobile_video[i].label,values[i]);
        } else if (menu_tab_==1) {
            char volume[20];
            std::snprintf(volume,sizeof(volume),"< %d%% >",settings_.master_volume);
            const char *values[] = {volume,settings_.muted ? "On" : "Off"};
            for (std::size_t i=0;i<std::size(mobile_audio);++i) option(i,mobile_audio[i].label,values[i]);
        } else if (menu_tab_==2) {
            option(0,"On-screen controls",settings_.show_control_hints ? "On" : "Off");
            option(1,"Fade when idle",touch_auto_fade_ ? "After 3 seconds" : "Off");
            constexpr const char *sizes[]{"Small", "Standard", "Large"};
            option(2,"Control size",sizes[touch_size_]);
            option(3,"D-pad side",touch_left_handed_ ? "Right" : "Left");
            option(4,"Touch vibration",touch_haptics_ ? "On" : "Off");
            option(5,"Keep screen awake",mobile_keep_awake_ ? "On" : "Off");
        } else if (menu_tab_ == 3) {
            const auto connected = input_.active_controller_summary();
            const auto action = static_cast<GameAction>(mobile_pad_action_);
            const auto binding = InputManager::pad_label(settings_.controls.pad_button[mobile_pad_action_],
                                                         input_.detected_controller_family());
            option(0,"< PSP button >",InputManager::action_base_name(action));
            option(1,"Change binding",capturing_action_ >= 0 ? "Press button or move stick" : binding.c_str());
            option(2,"Reset bindings","Restore defaults");
            const auto status = connected == "Keyboard+Mouse" ? std::string("No controller connected") :
                                                               connected.substr(0, 49);
            draw_text(m.x+16,m.y+137,status.c_str(),225,236,255,255);
            draw_text(m.x+16,m.y+160,"Pair in Android Bluetooth or connect USB.",225,236,255,255);
            draw_text(m.x+16,m.y+183,"Shoulders: tabs   D-pad: rows   B: resume",225,236,255,255);
        } else if (menu_tab_ == 4) {
            const bool vulkan = active_backend_ >= 2;
            const int filter = !vulkan && settings_.texture_filter == 4 ? 2 : settings_.texture_filter;
            option(0,"Color filter",vulkan ? shader_label(settings_.shader_preset) : "Vulkan only");
            option(1,"Texture filter",upscaler_label(filter));
            draw_text(m.x+16,m.y+118,"Tap left or right to change a filter.",225,236,255,255);
        } else if (menu_tab_ == 5) {
            const auto &cw = cheats_.cwcheats();
            const int total = CheatEngine::kBuiltinCount + static_cast<int>(cw.size());
            const int page_count = std::max(1, (total + kMobileCheatsPageRows - 1) / kMobileCheatsPageRows);
            const int cur_page = std::clamp(cheats_scroll_ / kMobileCheatsPageRows, 0, page_count - 1);
            const int start_idx = cur_page * kMobileCheatsPageRows;
            for (int r = 0; r < kMobileCheatsPageRows; ++r) {
                const int idx = start_idx + r;
                if (idx < CheatEngine::kBuiltinCount) {
                    const std::string lbl = std::string(CheatEngine::builtin_label(idx)).substr(0, 22);
                    option(static_cast<std::size_t>(r), lbl.c_str(), cheats_.builtin_enabled(idx) ? "On" : "Off");
                } else if (idx < total) {
                    const auto &entry = cw[static_cast<std::size_t>(idx - CheatEngine::kBuiltinCount)];
                    const std::string lbl = entry.name.substr(0, 22);
                    option(static_cast<std::size_t>(r), lbl.c_str(), entry.enabled ? "On" : "Off");
                }
            }
            char page_buf[40];
            if (page_count > 1) {
                std::snprintf(page_buf, sizeof(page_buf), "< Page %d/%d >", cur_page + 1, page_count);
            } else {
                std::snprintf(page_buf, sizeof(page_buf), "Reload cheats/*.ini");
            }
            option(kMobileCheatsPageRows, page_count > 1 ? "More cheats" : "CWCheats", page_buf);
        } else {
            std::string auto_lbl = "No auto-save yet";
            if (autosave_info_.valid) {
                const std::string ts = format_savestate_timestamp(autosave_info_.timestamp_epoch);
                auto_lbl = ts.empty() ? "Tap to Load" : ("Load (" + ts + ")");
            }
            std::string quick_lbl = "No quick-save";
            if (quicksave_info_.valid) {
                const std::string ts = format_savestate_timestamp(quicksave_info_.timestamp_epoch);
                quick_lbl = ts.empty() ? "Tap to Load" : ("Load (" + ts + ")");
            }
            option(0, "Auto-Save interval", autosave_mode_label(settings_.autosave_mode));
            option(1, "Startup Resume", autosave_resume_label(settings_.autosave_resume));
            option(2, "Quick-Save", "Tap to Save Now");
            option(3, "Resume Auto-Save", auto_lbl.c_str());
            option(4, "Load Quick-Save", quick_lbl.c_str());
        }
        char fps[48];
        std::snprintf(fps, sizeof(fps), "%s | %.1f FPS", gpu_backend_tag(active_backend_), measured_fps_);
        draw_text(m.x+16,m.y+215,fps,218,229,241,255);
        button(m.x+8,m.y+226,m.w-16,34,"Resume",true);
    }
    if (!toast_text_.empty() && std::chrono::steady_clock::now() < toast_until_) {
        const float tw = static_cast<float>(toast_text_.size()) * 8.0f + 16.0f;
        const float tx = (ui_logical_w_ - tw) * 0.5f;
        const float ty = 42.0f;
        fill_rect(tx, ty, tw, 18.0f, 14, 24, 42, 215);
        stroke_rect(tx, ty, tw, 18.0f, 130, 185, 250, 240);
        draw_text(tx + 8.0f, ty + 5.0f, toast_text_.c_str(), 245, 250, 255, 255);
    }
    if (backend_kind>=2) sdl_gpu_.flush_overlay();
    else SDL_SetRenderScale(renderer_,1.0f,1.0f);
    return;
#endif

    const MenuLayout m = compute_layout(ui_logical_w_, ui_logical_h_);
    const auto now = std::chrono::steady_clock::now();
    const ControllerFamily prompt_fam = resolved_prompt_family();

    if (!settings_open_) {
        if (settings_.show_fps_hud) {
            char hud_txt[128];
            if (active_backend_ > 0) {
                std::snprintf(hud_txt, sizeof(hud_txt), "%.1f FPS | %s %dx%s%s",
                    measured_fps_, gpu_backend_tag(active_backend_),
                    settings_.internal_scale,
                    settings_.xbrz_scale >= 2 ? " | 2D-FX" : "",
                    settings_.shader_preset > 0 ? " | Shd" : "");
            } else {
                const bool fsr_on = settings_.texture_filter >= 2;
                std::snprintf(hud_txt, sizeof(hud_txt), "%.1f FPS | %s%s",
                    measured_fps_, framerate_title_tag(settings_.framerate_mode), fsr_on ? " | FSR1" : "");
            }
            const float hud_w = std::max(146.0f, static_cast<float>(std::strlen(hud_txt)) * 8.0f + 14.0f);
            fill_rect(6.0f, 6.0f, hud_w, 16.0f, 10, 14, 24, 175);
            stroke_rect(6.0f, 6.0f, hud_w, 16.0f, 85, 115, 165, 200);
            draw_text(12.0f, 10.0f, hud_txt, 235, 242, 255, 255);
        }

        const double idle_s = std::chrono::duration<double>(now - last_ui_activity_).count();
        float fade = 1.0f;
        if (idle_s > 2.0) {
            if (idle_s >= 4.5) fade = 0.0f;
            else {
                const float t = static_cast<float>((idle_s - 2.0) / 2.5);
                fade = 1.0f - (t * t * (3.0f - 2.0f * t));
            }
        }
        if (fade > 0.01f) {
            const auto bg_a = static_cast<std::uint8_t>(std::lround(195.0f * fade));
            const auto bd_a = static_cast<std::uint8_t>(std::lround(225.0f * fade));
            const auto tx_a = static_cast<std::uint8_t>(std::lround(255.0f * fade));
            fill_rect(m.pill_x, m.pill_y, m.pill_w, m.pill_h, 24, 30, 48, bg_a);
            stroke_rect(m.pill_x, m.pill_y, m.pill_w, m.pill_h, 120, 165, 235, bd_a);
            draw_text(m.pill_x + 6.0f, m.pill_y + 4.0f, "[F1] Settings", 240, 246, 255, tx_a);

            if (settings_.show_control_hints && prompt_fam != ControllerFamily::Psp) {
                char hints[128];
                if (prompt_fam == ControllerFamily::Xbox) {
                    std::snprintf(hints, sizeof(hints), "Xbox: [A] Confirm  [B] Back  [X] Square  [Y] Menu");
                } else if (prompt_fam == ControllerFamily::NintendoSwitch) {
                    std::snprintf(hints, sizeof(hints), "Switch: [B] Confirm  [A] Back  [Y] Square  [X] Menu");
                } else if (prompt_fam == ControllerFamily::PlayStation) {
                    std::snprintf(hints, sizeof(hints), "PS: [X] Confirm  [O] Back  [Sq] Action  [Tri] Menu");
                } else {
                    std::snprintf(hints, sizeof(hints), "Keys: [%s] OK  [%s] Back  [%s] Menu  [%s] Tab",
                        InputManager::key_label(settings_.controls.key_primary[0]).c_str(),
                        InputManager::key_label(settings_.controls.key_primary[1]).c_str(),
                        InputManager::key_label(settings_.controls.key_primary[3]).c_str(),
                        InputManager::key_label(settings_.controls.key_primary[6]).c_str());
                }
                const float hw = static_cast<float>(std::strlen(hints)) * 8.0f + 12.0f;
                const float hx = (ui_logical_w_ - hw) * 0.5f;
                const float hy = ui_logical_h_ - 20.0f;
                fill_rect(hx, hy, hw, 15.0f, 14, 18, 30, static_cast<std::uint8_t>(std::lround(180.0f * fade)));
                stroke_rect(hx, hy, hw, 15.0f, 95, 135, 210, bd_a);
                draw_text(hx + 6.0f, hy + 4.0f, hints, 230, 240, 255, tx_a);
            }
            if (!toast_text_.empty() && now < toast_until_) {
                const float tw = static_cast<float>(toast_text_.size()) * 8.0f + 16.0f;
                const float tx = (ui_logical_w_ - tw) * 0.5f;
                const float ty = 26.0f;
                fill_rect(tx, ty, tw, 17.0f, 14, 22, 38, 215);
                stroke_rect(tx, ty, tw, 17.0f, 130, 185, 250, 240);
                draw_text(tx + 8.0f, ty + 5.0f, toast_text_.c_str(), 245, 250, 255, 255);
            }
        }

        if (backend_kind == 1) d3d11_gpu_.flush_overlay();
        else if (backend_kind >= 2) sdl_gpu_.flush_overlay();
        else SDL_SetRenderScale(renderer_, 1.0f, 1.0f);
        return;
    }

    fill_rect(0.0f, 0.0f, ui_logical_w_, ui_logical_h_, 0, 0, 0, 150);
    fill_rect(m.panel_x, m.panel_y, m.panel_w, m.panel_h, 14, 18, 30, 242);
    stroke_rect(m.panel_x, m.panel_y, m.panel_w, m.panel_h, 105, 150, 225, 255);

    fill_rect(m.panel_x, m.panel_y, m.panel_w, 22.0f, 28, 38, 64, 255);
    draw_text(m.panel_x + 10.0f, m.panel_y + 7.0f, "PERSONA 2 PC SETTINGS  (F1 / TAB)", 245, 248, 255, 255);

    fill_rect(m.close_x, m.close_y, m.close_w, m.close_h, 160, 48, 56, 240);
    draw_text(m.close_x + 5.0f, m.close_y + 3.0f, "X", 255, 255, 255, 255);

    constexpr std::array<const char *, 4> kTabTitles{{
        "[1] Video",
        "[2] System",
        "[3]Controls",
        "[4] Cheats",
    }};
    for (int t = 0; t < 4; ++t) {
        const bool active = (menu_tab_ == t);
        fill_rect(m.tab_x[t], m.tab_y, m.tab_w, m.tab_h,
            active ? 52 : 24, active ? 84 : 32, active ? 142 : 52, 240);
        stroke_rect(m.tab_x[t], m.tab_y, m.tab_w, m.tab_h,
            active ? 155 : 70, active ? 200 : 95, active ? 255 : 140, 255);
        const float tx_off = (m.tab_w - static_cast<float>(std::strlen(kTabTitles[static_cast<std::size_t>(t)])) * 8.0f) * 0.5f;
        draw_text(m.tab_x[t] + std::max(4.0f, tx_off), m.tab_y + 4.0f, kTabTitles[static_cast<std::size_t>(t)],
            active ? 255 : 185, active ? 255 : 198, active ? 255 : 220, 255);
    }

    if (menu_tab_ < 2) {
        const int count = current_tab_item_count();
        for (int i = 0; i < count; ++i) {
            const float y = m.row_y0 + static_cast<float>(i) * m.row_step;
            const bool selected = (i == menu_cursor_);
            if (selected) {
                fill_rect(m.row_x, y, m.row_w, m.row_h, 52, 82, 138, 235);
                stroke_rect(m.row_x, y, m.row_w, m.row_h, 155, 200, 255, 255);
            } else {
                fill_rect(m.row_x, y, m.row_w, m.row_h, 22, 28, 44, 190);
            }

            const char *label = menu_tab_ == 0 ? kTab0Labels[static_cast<std::size_t>(i)]
                                               : kTab1Labels[static_cast<std::size_t>(i)];
            draw_text(m.row_x + 8.0f, y + 3.0f, label,
                selected ? 255 : 210, selected ? 255 : 220, selected ? 255 : 235, 255);

            char val_buf[72]{};
            if (menu_tab_ == 0) {
                switch (i) {
                case 0: std::snprintf(val_buf, sizeof(val_buf), "< %s >", gpu_backend_label(settings_.gpu_backend)); break;
                case 1: std::snprintf(val_buf, sizeof(val_buf), "< %s >", internal_res_label(settings_.internal_scale)); break;
                case 2: {
                    const std::size_t cnt = active_backend_ >= 2 ? sdl_gpu_.hd_texture_count() : d3d11_gpu_.hd_texture_count();
                    if (!settings_.hd_textures) {
                        std::snprintf(val_buf, sizeof(val_buf), "< Off >");
                    } else if (cnt > 0u) {
                        std::snprintf(val_buf, sizeof(val_buf), "< On (Built-in + %zu PNG) >", cnt);
                    } else {
                        std::snprintf(val_buf, sizeof(val_buf), "< On (Built-in 2x HD) >");
                    }
                    break;
                }
                case 3: std::snprintf(val_buf, sizeof(val_buf), "< %s >", xbrz_label(settings_.xbrz_scale)); break;
                case 4: std::snprintf(val_buf, sizeof(val_buf), "< %s >", shader_label(settings_.shader_preset)); break;
                case 5: std::snprintf(val_buf, sizeof(val_buf), "< %s >", kResolutions[static_cast<std::size_t>(settings_.resolution_index)].label); break;
                case 6: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.fullscreen ? "Fullscreen" : "Windowed"); break;
                case 7: std::snprintf(val_buf, sizeof(val_buf), "< %s >", scaling_label(settings_.scaling_mode)); break;
                case 8: std::snprintf(val_buf, sizeof(val_buf), "< %s >", upscaler_label(settings_.texture_filter)); break;
                case 9: std::snprintf(val_buf, sizeof(val_buf), "< %s >", frame_gen_label(settings_.frame_gen)); break;
                case 10: std::snprintf(val_buf, sizeof(val_buf), "< %s >", framerate_label(settings_.framerate_mode)); break;
                case 11: std::snprintf(val_buf, sizeof(val_buf), "[Restore Defaults]"); break;
                case 12: std::snprintf(val_buf, sizeof(val_buf), "[Save & Back]"); break;
                default: break;
                }
            } else {
                switch (i) {
                case 0: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.sim_speed_mode == 0 ? "1.0x Normal (30Hz)" : "Unlocked Speed"); break;
                case 1: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.vsync ? "On" : "Off"); break;
                case 2: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.show_fps_hud ? "On" : "Off"); break;
                case 3: std::snprintf(val_buf, sizeof(val_buf), "< %s >", prompt_style_label(settings_.prompt_style, input_.detected_controller_family())); break;
                case 4: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.show_control_hints ? "On" : "Off"); break;
                case 5: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.audio_quality == 1 ? "Hi-Fi (Clean)" : "Standard"); break;
                case 6: std::snprintf(val_buf, sizeof(val_buf), "< %d%% >", settings_.master_volume); break;
                case 7: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.muted ? "Muted" : "Active"); break;
                case 8: std::snprintf(val_buf, sizeof(val_buf), "< %s >", autosave_mode_label(settings_.autosave_mode)); break;
                case 9: std::snprintf(val_buf, sizeof(val_buf), "< %s >", autosave_resume_label(settings_.autosave_resume)); break;
                case 10: std::snprintf(val_buf, sizeof(val_buf), "< %s >", settings_.discord_rpc ? "Active" : "Off"); break;
                case 11: std::snprintf(val_buf, sizeof(val_buf), "[Save State Now]"); break;
                case 12: {
                    const bool use_quick = (desktop_load_slot_ == 1 && quicksave_info_.valid) ||
                                           (!autosave_info_.valid && quicksave_info_.valid);
                    const SaveStateInfo &picked = use_quick ? quicksave_info_ : autosave_info_;
                    if (!picked.valid) {
                        std::snprintf(val_buf, sizeof(val_buf), "[No Save Found]");
                    } else {
                        const std::string ts = format_savestate_timestamp(picked.timestamp_epoch);
                        std::snprintf(val_buf, sizeof(val_buf), "< %s %s >", use_quick ? "Quick" : "Auto", ts.c_str());
                    }
                    break;
                }
                case 13: std::snprintf(val_buf, sizeof(val_buf), "[Save & Back]"); break;
                default: break;
                }
            }
            draw_text(m.row_x + 170.0f, y + 3.0f, val_buf,
                selected ? 255 : 170, selected ? 235 : 210, selected ? 130 : 255, 255);
        }
    } else if (menu_tab_ == 2) {
        // Tab 2: Custom Keyboard + Controller Mapping (scrollable 10 rows + Reset + Back)
        for (int row = 0; row < kControlsVisibleRows; ++row) {
            const int act_idx = controls_scroll_ + row;
            if (act_idx >= kGameActionCount) break;
            const float y = m.row_y0 + static_cast<float>(row) * m.row_step;
            const bool selected = (menu_cursor_ == act_idx);
            const auto action = static_cast<GameAction>(act_idx);

            if (selected) {
                fill_rect(m.row_x, y, m.row_w, m.row_h, 46, 74, 126, 235);
                stroke_rect(m.row_x, y, m.row_w, m.row_h, 140, 190, 255, 255);
            } else {
                fill_rect(m.row_x, y, m.row_w, m.row_h, 22, 28, 44, 190);
            }

            draw_text(m.row_x + 8.0f, y + 3.0f, InputManager::action_prompt_name(action, prompt_fam),
                selected ? 255 : 210, selected ? 255 : 220, selected ? 255 : 235, 255);

            const bool cap_k = (capturing_action_ == act_idx && !capturing_pad_);
            const bool cap_p = (capturing_action_ == act_idx && capturing_pad_);
            const std::string k_txt = cap_k ? "[Press Key..]" :
                ("Key:" + InputManager::key_label(settings_.controls.key_primary[static_cast<std::size_t>(act_idx)]));
            const std::string p_txt = cap_p ? "[Press Btn..]" :
                ("Pad:" + InputManager::pad_label(settings_.controls.pad_button[static_cast<std::size_t>(act_idx)], prompt_fam));

            const bool hl_k = selected && controls_col_ == 0;
            const bool hl_p = selected && controls_col_ == 1;
            draw_text(m.row_x + 174.0f, y + 3.0f, k_txt.c_str(),
                cap_k ? 255 : (hl_k ? 255 : 175), cap_k ? 180 : (hl_k ? 240 : 215), cap_k ? 80 : (hl_k ? 130 : 255), 255);
            draw_text(m.row_x + 300.0f, y + 3.0f, p_txt.c_str(),
                cap_p ? 255 : (hl_p ? 255 : 175), cap_p ? 180 : (hl_p ? 240 : 215), cap_p ? 80 : (hl_p ? 130 : 255), 255);
        }

        const float reset_y = m.row_y0 + static_cast<float>(kControlsVisibleRows) * m.row_step;
        const float back_y = m.row_y0 + static_cast<float>(kControlsVisibleRows + 1) * m.row_step;
        const bool sel_rst = (menu_cursor_ == kGameActionCount);
        const bool sel_bck = (menu_cursor_ == kGameActionCount + 1);
        fill_rect(m.row_x, reset_y, m.row_w, m.row_h, sel_rst ? 52 : 22, sel_rst ? 82 : 28, sel_rst ? 138 : 44, sel_rst ? 235 : 190);
        if (sel_rst) stroke_rect(m.row_x, reset_y, m.row_w, m.row_h, 155, 200, 255, 255);
        draw_text(m.row_x + 8.0f, reset_y + 3.0f, "Reset Controls", sel_rst ? 255 : 210, sel_rst ? 255 : 220, sel_rst ? 255 : 235, 255);
        draw_text(m.row_x + 174.0f, reset_y + 3.0f, "[Restore Default Bindings]", sel_rst ? 255 : 170, sel_rst ? 235 : 210, sel_rst ? 130 : 255, 255);

        fill_rect(m.row_x, back_y, m.row_w, m.row_h, sel_bck ? 52 : 22, sel_bck ? 82 : 28, sel_bck ? 138 : 44, sel_bck ? 235 : 190);
        if (sel_bck) stroke_rect(m.row_x, back_y, m.row_w, m.row_h, 155, 200, 255, 255);
        draw_text(m.row_x + 8.0f, back_y + 3.0f, "Resume Game", sel_bck ? 255 : 210, sel_bck ? 255 : 220, sel_bck ? 255 : 235, 255);
        draw_text(m.row_x + 174.0f, back_y + 3.0f, "[Save & Back]", sel_bck ? 255 : 170, sel_bck ? 235 : 210, sel_bck ? 130 : 255, 255);
    } else {
        // Tab 3: Built-in Cheats + Imported PSP CWCheats
        const auto &cws = cheats_.cwcheats();
        const int total = CheatEngine::kBuiltinCount + static_cast<int>(cws.size());
        for (int row = 0; row < kCheatsVisibleRows; ++row) {
            const int idx = cheats_scroll_ + row;
            if (idx >= total) break;
            const float y = m.row_y0 + static_cast<float>(row) * m.row_step;
            const bool selected = (menu_cursor_ == idx);
            fill_rect(m.row_x, y, m.row_w, m.row_h,
                selected ? 52 : 22, selected ? 82 : 28, selected ? 138 : 44, selected ? 235 : 190);
            if (selected) stroke_rect(m.row_x, y, m.row_w, m.row_h, 155, 200, 255, 255);

            std::string label;
            bool is_on = false;
            if (idx < CheatEngine::kBuiltinCount) {
                label = CheatEngine::builtin_label(idx);
                is_on = cheats_.builtin_enabled(idx);
            } else {
                const auto &cw = cws[static_cast<std::size_t>(idx - CheatEngine::kBuiltinCount)];
                label = cw.name;
                if (label.size() > 28u) label = label.substr(0u, 25u) + "...";
                if (cw.has_code_patch) label += " [ASM*]";
                is_on = cw.enabled;
            }
            draw_text(m.row_x + 8.0f, y + 3.0f, label.c_str(),
                selected ? 255 : 210, selected ? 255 : 220, selected ? 255 : 235, 255);
            draw_text(m.row_x + 292.0f, y + 3.0f, is_on ? "< On >" : "< Off >",
                is_on ? 120 : (selected ? 255 : 170), is_on ? 245 : (selected ? 235 : 210), is_on ? 160 : (selected ? 130 : 255), 255);
        }

        const float tools_y = m.row_y0 + static_cast<float>(kCheatsVisibleRows) * m.row_step;
        const float back_y = m.row_y0 + static_cast<float>(kCheatsVisibleRows + 1) * m.row_step;
        const bool sel_tools = (menu_cursor_ == total);
        const bool sel_bck = (menu_cursor_ == total + 1);
        fill_rect(m.row_x, tools_y, m.row_w, m.row_h, sel_tools ? 52 : 22, sel_tools ? 82 : 28, sel_tools ? 138 : 44, sel_tools ? 235 : 190);
        if (sel_tools) stroke_rect(m.row_x, tools_y, m.row_w, m.row_h, 155, 200, 255, 255);
        char cw_stat[48]{};
        std::snprintf(cw_stat, sizeof(cw_stat), "PSP CWCheats (%zu)", cws.size());
        draw_text(m.row_x + 8.0f, tools_y + 3.0f, cw_stat, sel_tools ? 255 : 210, sel_tools ? 255 : 220, sel_tools ? 255 : 235, 255);
        draw_text(m.row_x + 206.0f, tools_y + 3.0f, "< Disable All | Reload >", sel_tools ? 255 : 170, sel_tools ? 235 : 210, sel_tools ? 130 : 255, 255);

        fill_rect(m.row_x, back_y, m.row_w, m.row_h, sel_bck ? 52 : 22, sel_bck ? 82 : 28, sel_bck ? 138 : 44, sel_bck ? 235 : 190);
        if (sel_bck) stroke_rect(m.row_x, back_y, m.row_w, m.row_h, 155, 200, 255, 255);
        draw_text(m.row_x + 8.0f, back_y + 3.0f, "Resume Game", sel_bck ? 255 : 210, sel_bck ? 255 : 220, sel_bck ? 255 : 235, 255);
        draw_text(m.row_x + 206.0f, back_y + 3.0f, "[Save & Back]", sel_bck ? 255 : 170, sel_bck ? 235 : 210, sel_bck ? 130 : 255, 255);
    }

    draw_text(m.panel_x + 16.0f, m.panel_y + m.panel_h - 14.0f,
        menu_tab_ == 2 ? "Left/Right: Key|Pad  Enter/Click: Bind  Esc: Cancel"
                       : (menu_tab_ == 3 ? "Enter/Click: Toggle  Put .ini in game/cheats/<ID>.ini"
                                         : "Tab: Switch Tab  Arrows: Move  Click/Enter: Edit"),
        170, 185, 210, 255);

    if (backend_kind == 1) d3d11_gpu_.flush_overlay();
    else if (backend_kind >= 2) sdl_gpu_.flush_overlay();
    else SDL_SetRenderScale(renderer_, 1.0f, 1.0f);
#endif
}

bool SdlHost::render_and_present_pixels(const std::uint32_t *src_rgba) {
#if defined(__3DS__)
    if (headless_ || src_rgba == nullptr) return false;
    ctr_host_present_rgba(src_rgba, static_cast<int>(kPspWidth), static_cast<int>(kPspHeight));
    return true;
#elif !defined(P2_HAS_SDL3)
    (void)src_rgba;
    return false;
#else
    if (renderer_ == nullptr || texture_ == nullptr || src_rgba == nullptr) return false;

    int out_w = 960;
    int out_h = 544;
    SDL_GetRenderOutputSize(renderer_, &out_w, &out_h);
    SDL_FRect dst{};
    SDL_FRect src_crop{};
    bool has_crop = false;
    if (settings_.scaling_mode == 2) {
        dst = {0.0f, 0.0f, static_cast<float>(out_w), static_cast<float>(out_h)};
    } else if (settings_.scaling_mode == 3) {
        dst = {0.0f, 0.0f, static_cast<float>(out_w), static_cast<float>(out_h)};
        const float target_aspect = static_cast<float>(kPspWidth) / static_cast<float>(kPspHeight);
        const float win_aspect = out_h > 0 ? static_cast<float>(out_w) / static_cast<float>(out_h) : target_aspect;
        has_crop = true;
        if (win_aspect > target_aspect) {
            const float keep_v = target_aspect / win_aspect;
            src_crop = {0.0f, (1.0f - keep_v) * 0.5f, 1.0f, keep_v};
        } else {
            const float keep_u = win_aspect / target_aspect;
            src_crop = {(1.0f - keep_u) * 0.5f, 0.0f, keep_u, 1.0f};
        }
    } else if (settings_.scaling_mode == 1 && out_w >= static_cast<int>(kPspWidth) && out_h >= static_cast<int>(kPspHeight)) {
        const int scale = std::max(1, std::min(out_w / static_cast<int>(kPspWidth), out_h / static_cast<int>(kPspHeight)));
        dst.w = static_cast<float>(kPspWidth * static_cast<std::uint32_t>(scale));
        dst.h = static_cast<float>(kPspHeight * static_cast<std::uint32_t>(scale));
        dst.x = (static_cast<float>(out_w) - dst.w) * 0.5f;
        dst.y = (static_cast<float>(out_h) - dst.h) * 0.5f;
    } else {
        const float target_aspect = static_cast<float>(kPspWidth) / static_cast<float>(kPspHeight);
        const float win_aspect = out_h > 0 ? static_cast<float>(out_w) / static_cast<float>(out_h) : target_aspect;
        if (win_aspect > target_aspect) {
            dst.h = static_cast<float>(out_h);
            dst.w = dst.h * target_aspect;
            dst.x = (static_cast<float>(out_w) - dst.w) * 0.5f;
            dst.y = 0.0f;
        } else {
            dst.w = static_cast<float>(out_w);
            dst.h = dst.w / target_aspect;
            dst.x = 0.0f;
            dst.y = (static_cast<float>(out_h) - dst.h) * 0.5f;
        }
    }

    SDL_Texture *present_tex = texture_;
    const int dst_px_w = std::clamp(static_cast<int>(std::lround(dst.w)), 1, static_cast<int>(kPspWidth * 2u));
    const int dst_px_h = std::clamp(static_cast<int>(std::lround(dst.h)), 1, static_cast<int>(kPspHeight * 2u));
    const bool use_fsr = (settings_.texture_filter >= 2) &&
        (dst_px_w > static_cast<int>(kPspWidth) || dst_px_h > static_cast<int>(kPspHeight));
    if (use_fsr) {
        if (fsr_texture_ == nullptr || fsr_tex_w_ != dst_px_w || fsr_tex_h_ != dst_px_h) {
            if (fsr_texture_ != nullptr) SDL_DestroyTexture(fsr_texture_);
            fsr_texture_ = SDL_CreateTexture(
                renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, dst_px_w, dst_px_h);
            fsr_tex_w_ = dst_px_w;
            fsr_tex_h_ = dst_px_h;
            if (fsr_texture_ != nullptr) SDL_SetTextureScaleMode(fsr_texture_, SDL_SCALEMODE_LINEAR);
        }
        if (fsr_texture_ != nullptr) {
            const float sharp = settings_.texture_filter == 3 ? 0.90f : 0.55f;
            fsr_.upscale(src_rgba, static_cast<int>(kPspWidth), static_cast<int>(kPspHeight),
                fsr_rgba_, dst_px_w, dst_px_h, sharp);
            SDL_UpdateTexture(fsr_texture_, nullptr, fsr_rgba_.data(), dst_px_w * static_cast<int>(sizeof(std::uint32_t)));
            present_tex = fsr_texture_;
        }
    }
    if (present_tex == texture_) {
        SDL_UpdateTexture(texture_, nullptr, src_rgba, static_cast<int>(kPspWidth * sizeof(std::uint32_t)));
    }

    SDL_FRect tex_src{};
    const SDL_FRect *src_ptr = nullptr;
    if (has_crop) {
        float tw = static_cast<float>(present_tex == fsr_texture_ ? fsr_tex_w_ : static_cast<int>(kPspWidth));
        float th = static_cast<float>(present_tex == fsr_texture_ ? fsr_tex_h_ : static_cast<int>(kPspHeight));
        tex_src = {src_crop.x * tw, src_crop.y * th, src_crop.w * tw, src_crop.h * th};
        src_ptr = &tex_src;
    }

    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
    SDL_RenderClear(renderer_);
    SDL_RenderTexture(renderer_, present_tex, src_ptr, &dst);
    render_overlay(0);
    const FrameTiming timing(TimingPhase::Present);
    return SDL_RenderPresent(renderer_);
#endif
}

bool SdlHost::render_and_present_hw(float interp_t, int frame_gen_mode, bool allow_vsync, bool scheduled) {
#if defined(__3DS__)
    (void)interp_t;
    (void)frame_gen_mode;
    (void)allow_vsync;
    (void)scheduled;
    return false;
#else
    if (active_backend_ >= 2) {
        sdl_gpu_.render_scene_pass(interp_t, frame_gen_mode);
        render_overlay(2);
        maybe_dump_hw_frame();
        const FrameTiming timing(TimingPhase::Present);
        return sdl_gpu_.present(allow_vsync, scheduled);
    }
    d3d11_gpu_.render_scene_pass(interp_t, frame_gen_mode);
    render_overlay(1);
    maybe_dump_hw_frame();
    const FrameTiming timing(TimingPhase::Present);
    return d3d11_gpu_.present(allow_vsync, scheduled);
#endif
}

void SdlHost::record_display_frame(bool submitted) {
    ++fps_frames_;
    if (submitted) ++fps_submitted_;
    const auto now = DisplaySchedule::Clock::now();
    const double elapsed_s = std::chrono::duration<double>(now - fps_window_start_).count();
    if (elapsed_s >= 0.5) {
        const auto display_frames = fps_frames_;
        const auto submitted_frames = fps_submitted_;
#if defined(P2_ANDROID_APP)
        measured_fps_ = static_cast<double>(submitted_frames) / elapsed_s;
#else
        measured_fps_ = static_cast<double>(display_frames) / elapsed_s;
#endif
        fps_frames_ = 0u;
        fps_submitted_ = 0u;
        fps_window_start_ = now;
        update_title();
        if (log_display_) {
            std::cout << "[sdl] fps=" << measured_fps_ << " lock_30hz=" << lock_30hz_
                      << " frames=" << presented_frames_ << " displayed=" << display_frames
                      << " submitted=" << submitted_frames << " seconds=" << elapsed_s
                      << " backend=" << active_backend_ << " frame_gen=" << settings_.frame_gen << '\n';
        }
    }
}

void SdlHost::emit_display_frame(float interpolation, bool allow_vsync, bool scheduled) {
#if defined(__3DS__)
    (void)interpolation;
    (void)allow_vsync;
    (void)scheduled;
#else
    const FrameTiming timing(TimingPhase::Render);
    if (active_backend_ != 0) {
        record_display_frame(render_and_present_hw(interpolation, settings_.frame_gen, allow_vsync, scheduled));
    } else {
        if (renderer_ == nullptr || texture_ == nullptr || latched_frame_rgba_.empty()) return;
        const auto *pixels = latched_frame_rgba_.data();
        if (have_prev_frame_ && interpolation < 0.999f) {
            if (settings_.frame_gen == 1) {
                interpolator_.synthesize(prev_frame_rgba_.data(), pixels, static_cast<int>(kPspWidth),
                    static_cast<int>(kPspHeight), interpolation, interp_rgba_);
                pixels = interp_rgba_.data();
            } else if (settings_.frame_gen == 2) {
                blend_frames_rgba(prev_frame_rgba_.data(), pixels, latched_frame_rgba_.size(), interpolation, interp_rgba_);
                pixels = interp_rgba_.data();
            }
        }
        record_display_frame(render_and_present_pixels(pixels));
    }
#endif
}

std::optional<DisplaySchedule::Time> SdlHost::service_display_tick() {
    if (!active() || !have_latched_scene_ || !lock_30hz_ || settings_.sim_speed_mode != 0) return std::nullopt;
    const auto due = display_schedule_.next();
    if (!due || *due > DisplaySchedule::Clock::now()) return due;

    pump_events();
    if (last_pad_.quit_requested || !lock_30hz_ || settings_.sim_speed_mode != 0) return std::nullopt;
    const auto period = DisplaySchedule::Period{static_cast<std::int64_t>(1'000'000.0 / target_hz_)};
    if (const auto slot = display_schedule_.take_due(DisplaySchedule::Clock::now(), period)) {
        constexpr auto guest_period = DisplaySchedule::Period{33'333};
        emit_display_frame(display_schedule_.interpolation(*slot, period, guest_period), settings_.vsync, true);
    }
    return display_schedule_.next();
}

void SdlHost::present_frame(const psprecomp::GuestMemory &memory, std::uint32_t fb_addr, std::uint32_t stride,
    std::uint32_t format, std::uint32_t sync) {
    FrameTiming::report(headless_);
    const FrameTiming timing(TimingPhase::Render);
    pump_events(true);
    if (memory_ != nullptr) cheats_.apply(*memory_);
    if (fb_addr == 0u || stride == 0u) {
        last_fb_addr_ = 0u;
        last_fb_was_sync0_ = false;
        ++black_frame_streak_;
        if (log_display_ && presented_frames_ < 30u) {
            std::cout << "[display] blank addr=0x" << std::hex << fb_addr << std::dec
                      << " stride=" << stride << " fmt=" << format << " sync=" << sync << "\n";
        }
        return;
    }

    const std::uint32_t norm_addr = fb_addr & 0x1FFFFFFFu;
    if (sync != 0u && last_fb_was_sync0_ && norm_addr == last_fb_addr_) {
        last_fb_was_sync0_ = false;
        return;
    }
    last_fb_addr_ = norm_addr;
    last_fb_stride_ = stride;
    last_fb_format_ = format;
    last_fb_was_sync0_ = (sync == 0u);

    ++presented_frames_;
    // Count only new guest buffers. A scheduled repeat or an interpolated
    // presentation can mask a stalled simulation in the display FPS counter.
    static const bool trace_guest_frames = std::getenv("P2_LOG_FRAME_TIMING") != nullptr;
    if (trace_guest_frames) {
        static thread_local FrameTiming::Clock::time_point previous{};
        const auto now = FrameTiming::Clock::now();
        const auto interval = presented_frames_ > 1u ? now - previous : FrameTiming::Clock::duration::zero();
        previous = now;
        std::cout << "[guest-frame] frame=" << presented_frames_ << " vb=" << kernel().vblank_count()
                  << " interval_us=" << std::chrono::duration_cast<std::chrono::microseconds>(interval).count()
                  << '\n';
    }
    const bool hw_active = (active_backend_ > 0);
    std::size_t non_black = 0u;
#if defined(__3DS__)
    if (!hw_active && (!headless_ || !dump_frame_path_.empty())) {
#else
    if (!hw_active && (texture_ != nullptr || !dump_frame_path_.empty())) {
#endif
        gpu_.extract_framebuffer_rgba(memory, fb_addr, stride, format, frame_rgba_);
        for (const std::uint32_t px : frame_rgba_) {
            if ((px & 0x00FFFFFFu) != 0u) ++non_black;
        }
        black_frame_streak_ = non_black == 0u ? black_frame_streak_ + 1u : 0u;
        if (!dump_frame_path_.empty() || log_display_) maybe_dump_frame(non_black);
    } else if (hw_active) {
        black_frame_streak_ = 0u;
    }
    if (log_display_ && (presented_frames_ <= 30u || (presented_frames_ % 60u) == 0u)) {
        std::cout << "[display] #" << presented_frames_ << " addr=0x" << std::hex << fb_addr << std::dec
                  << " stride=" << stride << " fmt=" << format << " sync=" << sync
                  << " non_black=";
        if (hw_active) std::cout << "unchecked";
        else std::cout << non_black;
        std::cout << '\n';
    }

#if defined(__3DS__)
    (void)sync;
    if (!headless_) {
        if (active_backend_ == 4) {
            ctr_gpu_.present(fb_addr);
            ctr_host_note_hw_frame();
            record_display_frame(true);
        } else if (!frame_rgba_.empty()) {
            record_display_frame(render_and_present_pixels(frame_rgba_.data()));
        }
    }
#elif !defined(P2_HAS_SDL3)
    (void)sync;
#else
    if (!hw_active && (renderer_ == nullptr || texture_ == nullptr)) return;

    const auto fallback = [&]() {
        gpu_.extract_framebuffer_rgba(memory, fb_addr, stride, format, frame_rgba_);
        return frame_rgba_.data();
    };
    if (active_backend_ >= 2) {
        sdl_gpu_.begin_display_frame(fb_addr, fallback);
    } else if (active_backend_ == 1) {
        d3d11_gpu_.begin_display_frame(fb_addr, fallback);
    }

    if (!hw_active) {
        prev_frame_rgba_.swap(latched_frame_rgba_);
        latched_frame_rgba_ = frame_rgba_;
        have_prev_frame_ = prev_frame_rgba_.size() == latched_frame_rgba_.size();
        if (have_prev_frame_ && target_hz_ > 30.0 && settings_.frame_gen == 1 &&
            lock_30hz_ && settings_.sim_speed_mode == 0) {
            interpolator_.prepare_motion(prev_frame_rgba_.data(), latched_frame_rgba_.data(),
                static_cast<int>(kPspWidth), static_cast<int>(kPspHeight));
        }
    }
    have_latched_scene_ = true;
    if (lock_30hz_ && settings_.sim_speed_mode == 0) {
        display_schedule_.latch(DisplaySchedule::Clock::now());
        (void)service_display_tick();
    } else {
        emit_display_frame(1.0f, false, false);
    }
#endif
}

void SdlHost::update_title() {
#if defined(P2_HAS_SDL3)
    if (window_ == nullptr) return;
    int win_w = 960;
    int win_h = 544;
    SDL_GetWindowSize(window_, &win_w, &win_h);
    char buf[256];
    const char *sim_tag = settings_.sim_speed_mode == 0 ? "1.0x Sim" : "Fast Sim";
    std::string gfx_tag;
    if (active_backend_ > 0) {
        gfx_tag = std::string(gpu_backend_tag(active_backend_)) + " " + std::to_string(settings_.internal_scale) + "x";
        if (settings_.xbrz_scale >= 2) gfx_tag += " + 2D";
    } else {
        gfx_tag = settings_.texture_filter >= 2 ? "SW + FSR1" : "SW";
    }
    std::snprintf(buf, sizeof(buf), "%s | %.1f FPS (%s, %s, %s) | %dx%d | [F1] Settings | %s%s",
        base_title_.c_str(), measured_fps_, framerate_title_tag(settings_.framerate_mode),
        sim_tag, gfx_tag.c_str(), win_w, win_h, input_.active_controller_summary().c_str(),
        input_.mouse_analog_enabled() ? " [MouseStick]" : "");
    SDL_SetWindowTitle(window_, buf);

    discord_presence().update_activity(base_title_, "", "PC Port");
#endif
}

void SdlHost::queue_audio(const std::int16_t *pcm_stereo, std::size_t frames) {
    queue_channel_audio(0u, pcm_stereo, frames);
}

void SdlHost::queue_channel_audio(std::size_t channel, const std::int16_t *pcm_stereo, std::size_t frames) {
#if defined(__3DS__)
    if (!headless_) ctr_host_queue_audio(channel, pcm_stereo, frames);
    return;
#endif
    if (audio_stream_ == nullptr || pcm_stereo == nullptr || frames == 0u) return;
    const std::int64_t now_ms = steady_now_ms();
    const std::size_t ch = channel < kAudioChannels ? channel : 0u;
    if (frames > AudioRing::kCapacityFrames) {
        pcm_stereo += (frames - AudioRing::kCapacityFrames) * 2u;
        frames = AudioRing::kCapacityFrames;
    }
    std::lock_guard<std::mutex> lock(audio_mutex_);
    AudioRing &ring = audio_rings_[ch];
    // Large soft cap avoids abrupt drops on normal frame jitter; overflow drops only if critically behind.
    constexpr std::size_t kHardLatencyFrames = 35280u; // ~800 ms
    std::size_t dropped = 0u;
    if (ring.count + frames > kHardLatencyFrames) {
        const std::size_t target_keep = 8820u; // ~200 ms after catch-up
        if (ring.count > target_keep) {
            dropped = ring.count - target_keep;
            ring.read_pos = (ring.read_pos + dropped) % AudioRing::kCapacityFrames;
            ring.count -= dropped;
            ring.fade_gain = 0.0f; // smooth fade-in prevents step pop after catch-up
        }
    }
    static const bool trace_sync = (std::getenv("P2_TRACE_AUDIO_SYNC") != nullptr);
    if (trace_sync && ch == 1u) {
        static std::int64_t prev_ms = 0;
        static int logs = 0;
        const std::int64_t dt = (prev_ms > 0) ? (now_ms - prev_ms) : 0;
        prev_ms = now_ms;
        if (logs < 80 || dt > 70 || dropped > 0u || ring.count < 512u) {
            ++logs;
            std::cout << "[audio-sync] push ch=1 dt=" << dt << "ms pre=" << ring.count
                      << " frames=" << frames << " drop=" << dropped << " t=" << now_ms << "\n";
        }
    }
    for (std::size_t i = 0u; i < frames; ++i) {
        const std::size_t dst = ring.write_pos * 2u;
        ring.pcm[dst] = pcm_stereo[i * 2u];
        ring.pcm[dst + 1u] = pcm_stereo[i * 2u + 1u];
        ring.write_pos = (ring.write_pos + 1u) % AudioRing::kCapacityFrames;
    }
    ring.count += frames;
    ring.last_push_ms = now_ms;
}

void SdlHost::mix_audio_stream(SDL_AudioStream *stream, int additional_bytes) {
#if !defined(P2_HAS_SDL3)
    (void)stream; (void)additional_bytes;
#else
    if (stream == nullptr || additional_bytes <= 0) return;
    // Output stream runs at guest native 44100 Hz float32 stereo (8 bytes per frame);
    // SDL_AudioStream's SIMD sinc resampler handles conversion to OS device rate cleanly.
    std::size_t remaining = static_cast<std::size_t>((additional_bytes + 7) / 8);
    constexpr std::size_t kChunk = 512u;
    std::array<float, kChunk * 2u> mix{};
    const std::int64_t now_ms = steady_now_ms();
    static const bool trace_sync = (std::getenv("P2_TRACE_AUDIO_SYNC") != nullptr);

    while (remaining > 0u) {
        const std::size_t chunk = remaining < kChunk ? remaining : kChunk;
        mix.fill(0.0f);
        float vol_scale = 1.0f;
        int quality = 1;
        {
            std::lock_guard<std::mutex> lock(audio_mutex_);
            vol_scale = audio_muted_ ? 0.0f : (static_cast<float>(master_volume_) / 100.0f);
            quality = audio_quality_;

            for (std::size_t ch = 0u; ch < kAudioChannels; ++ch) {
                AudioRing &ring = audio_rings_[ch];
                if (ring.count == 0u && ring.fade_gain <= 0.001f) {
                    ring.was_active = false;
                    ring.hold_l = 0.0f;
                    ring.hold_r = 0.0f;
                    continue;
                }

                // Never under-clock (step < 1.0) during normal playback; gently trim only if buffered latency grows high.
                const double step = (ring.count > 10000u) ? 1.006 : 1.0;

                for (std::size_t i = 0u; i < chunk; ++i) {
                    if (ring.count == 0u) {
                        if (trace_sync && ch == 1u && ring.was_active) {
                            std::cout << "[audio-sync] UNDERRUN ch=1 at sample=" << i << "/" << chunk
                                      << " since_push=" << (now_ms - ring.last_push_ms) << "ms\n";
                        }
                        ring.fade_gain = std::max(0.0f, ring.fade_gain - (1.0f / 64.0f));
                        if (ring.fade_gain > 0.0f) {
                            mix[i * 2u] += ring.hold_l * ring.fade_gain;
                            mix[i * 2u + 1u] += ring.hold_r * ring.fade_gain;
                        } else {
                            ring.hold_l = 0.0f;
                            ring.hold_r = 0.0f;
                            ring.was_active = false;
                        }
                        continue;
                    }

                    if (!ring.was_active) {
                        ring.was_active = true;
                        ring.frac_pos = 0.0;
                    }
                    if (ring.fade_gain < 1.0f) {
                        ring.fade_gain = std::min(1.0f, ring.fade_gain + (1.0f / 64.0f));
                    }

                    const std::size_t src0 = (ring.read_pos % AudioRing::kCapacityFrames) * 2u;
                    const std::size_t src1 = (ring.count > 1u)
                        ? (((ring.read_pos + 1u) % AudioRing::kCapacityFrames) * 2u)
                        : src0;
                    const float l0 = static_cast<float>(ring.pcm[src0]) / 32768.0f;
                    const float r0 = static_cast<float>(ring.pcm[src0 + 1u]) / 32768.0f;
                    const float l1 = static_cast<float>(ring.pcm[src1]) / 32768.0f;
                    const float r1 = static_cast<float>(ring.pcm[src1 + 1u]) / 32768.0f;
                    const float t = (step != 1.0) ? static_cast<float>(ring.frac_pos) : 0.0f;
                    const float sl = l0 + (l1 - l0) * t;
                    const float sr = r0 + (r1 - r0) * t;

                    ring.hold_l = sl;
                    ring.hold_r = sr;
                    mix[i * 2u] += sl * ring.fade_gain;
                    mix[i * 2u + 1u] += sr * ring.fade_gain;

                    ring.frac_pos += step;
                    while (ring.frac_pos >= 1.0 && ring.count > 0u) {
                        ring.frac_pos -= 1.0;
                        ring.read_pos = (ring.read_pos + 1u) % AudioRing::kCapacityFrames;
                        --ring.count;
                    }
                }
            }
        }

        for (std::size_t i = 0u; i < chunk; ++i) {
            float l = mix[i * 2u] * vol_scale;
            float r = mix[i * 2u + 1u] * vol_scale;
            if (quality >= 1) {
                const float dl = l - dc_prev_in_l_ + 0.996f * dc_prev_out_l_;
                const float dr = r - dc_prev_in_r_ + 0.996f * dc_prev_out_r_;
                dc_prev_in_l_ = l;
                dc_prev_out_l_ = dl;
                dc_prev_in_r_ = r;
                dc_prev_out_r_ = dr;
                l = dl;
                r = dr;
                if (std::abs(l) > 0.80f) {
                    const float excess = std::abs(l) - 0.80f;
                    l = std::copysign(0.80f + 0.20f * std::tanh(excess / 0.20f), l);
                }
                if (std::abs(r) > 0.80f) {
                    const float excess = std::abs(r) - 0.80f;
                    r = std::copysign(0.80f + 0.20f * std::tanh(excess / 0.20f), r);
                }
            }
            mix[i * 2u] = std::clamp(l, -1.0f, 1.0f);
            mix[i * 2u + 1u] = std::clamp(r, -1.0f, 1.0f);
        }

        SDL_PutAudioStreamData(stream, mix.data(), static_cast<int>(chunk * 2u * sizeof(float)));
        remaining -= chunk;
    }
#endif
}

void SdlHost::set_master_volume(int percent) noexcept {
    std::lock_guard<std::mutex> lock(audio_mutex_);
    master_volume_ = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
}

void SdlHost::set_muted(bool muted) noexcept {
    std::lock_guard<std::mutex> lock(audio_mutex_);
    audio_muted_ = muted;
}

} // namespace p2_psp
