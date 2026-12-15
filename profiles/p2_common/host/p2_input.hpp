#pragma once

#include <array>
#include <cstdint>
#include <string>

struct SDL_Window;
union SDL_Event;

namespace p2_psp {

namespace psp_button {
inline constexpr std::uint32_t kSelect = 0x000001u;
inline constexpr std::uint32_t kStart = 0x000008u;
inline constexpr std::uint32_t kUp = 0x000010u;
inline constexpr std::uint32_t kRight = 0x000020u;
inline constexpr std::uint32_t kDown = 0x000040u;
inline constexpr std::uint32_t kLeft = 0x000080u;
inline constexpr std::uint32_t kLTrigger = 0x000100u;
inline constexpr std::uint32_t kRTrigger = 0x000200u;
inline constexpr std::uint32_t kTriangle = 0x001000u;
inline constexpr std::uint32_t kCircle = 0x002000u;
inline constexpr std::uint32_t kCross = 0x004000u;
inline constexpr std::uint32_t kSquare = 0x008000u;
} // namespace psp_button

enum class ControllerFamily : int {
    Auto = 0,
    PlayStation = 1,
    Xbox = 2,
    NintendoSwitch = 3,
    Keyboard = 4,
    Psp = 5,
};

enum class GameAction : int {
    Cross = 0,
    Circle,
    Square,
    Triangle,
    LTrigger,
    RTrigger,
    Start,
    Select,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    AnalogUp,
    AnalogDown,
    AnalogLeft,
    AnalogRight,
    Count,
};

inline constexpr int kGameActionCount = static_cast<int>(GameAction::Count);

// Special pad_code values >= 100 represent triggers/axes; >= 0 and < 100 are SDL_GamepadButton.
namespace pad_code {
inline constexpr int kUnbound = -1;
inline constexpr int kLeftTrigger = 100;
inline constexpr int kRightTrigger = 101;
inline constexpr int kLeftStickLeft = 102;
inline constexpr int kLeftStickRight = 103;
inline constexpr int kLeftStickUp = 104;
inline constexpr int kLeftStickDown = 105;
inline constexpr int kRightStickLeft = 106;
inline constexpr int kRightStickRight = 107;
inline constexpr int kRightStickUp = 108;
inline constexpr int kRightStickDown = 109;
} // namespace pad_code

struct ControlBindings {
    std::array<int, kGameActionCount> key_primary{};
    std::array<int, kGameActionCount> key_secondary{};
    std::array<int, kGameActionCount> pad_button{};

    static ControlBindings defaults() noexcept;
};

struct PadSnapshot {
    std::uint32_t buttons{};
    std::uint8_t lx{0x80u};
    std::uint8_t ly{0x80u};
    bool quit_requested{};
    bool toggle_fullscreen{};
    bool toggle_30hz_lock{};
};

class InputManager {
public:
    ~InputManager();

    void initialize(bool headless);
    void shutdown();

    void set_bindings(const ControlBindings &bindings) noexcept { bindings_ = bindings; }
    [[nodiscard]] const ControlBindings &bindings() const noexcept { return bindings_; }

    void handle_sdl_event(const SDL_Event &event, SDL_Window *window);
    [[nodiscard]] PadSnapshot poll(SDL_Window *window);
    [[nodiscard]] std::string active_controller_summary() const;
    [[nodiscard]] ControllerFamily detected_controller_family() const;
    [[nodiscard]] bool mouse_analog_enabled() const noexcept { return mouse_analog_; }

    // Attempts to capture a key scancode (`capture_pad == false`) or gamepad binding (`capture_pad == true`)
    // from an incoming SDL_Event. Returns 1 if captured into `out_code`, -1 if cancelled (`Esc`), 0 otherwise.
    [[nodiscard]] static int try_capture_binding_event(const SDL_Event &event, bool capture_pad, int &out_code);

    [[nodiscard]] static const char *action_base_name(GameAction action) noexcept;
    [[nodiscard]] static const char *action_prompt_name(GameAction action, ControllerFamily family) noexcept;
    [[nodiscard]] static std::string key_label(int scancode);
    [[nodiscard]] static std::string pad_label(int code, ControllerFamily family);
    [[nodiscard]] static const char *family_name(ControllerFamily family) noexcept;

private:
    void scan_existing_controllers();
    void open_device(std::uint32_t instance_id);
    void close_device(std::uint32_t instance_id);

    struct Impl;
    Impl *impl_{};
    ControlBindings bindings_{ControlBindings::defaults()};
    bool mouse_analog_{};
    int wheel_up_frames_{};
    int wheel_down_frames_{};
    bool quit_requested_{};
    bool toggle_fullscreen_{};
    bool toggle_30hz_lock_{};
    float mouse_accum_dx_{};
    float mouse_accum_dy_{};
};

} // namespace p2_psp
