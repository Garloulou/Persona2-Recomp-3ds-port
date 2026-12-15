#include "p2_input.hpp"

#if defined(P2_HAS_SDL3)
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <unordered_map>

namespace p2_psp {
namespace {

constexpr float kStickDeadzone = 0.18f;

float normalize_axis(std::int16_t raw) noexcept {
    const float v = raw < 0 ? static_cast<float>(raw) / 32768.0f : static_cast<float>(raw) / 32767.0f;
    return std::abs(v) < kStickDeadzone ? 0.0f : std::clamp(v, -1.0f, 1.0f);
}

std::uint8_t to_psp_axis(float normalized) noexcept {
    return static_cast<std::uint8_t>(std::clamp(128.0f + normalized * 127.0f, 0.0f, 255.0f));
}

} // namespace

#if !defined(P2_HAS_SDL3)

ControlBindings ControlBindings::defaults() noexcept { return ControlBindings{}; }
struct InputManager::Impl {};
InputManager::~InputManager() { shutdown(); }
void InputManager::initialize(bool) {}
void InputManager::shutdown() { delete impl_; impl_ = nullptr; }
void InputManager::scan_existing_controllers() {}
void InputManager::open_device(std::uint32_t) {}
void InputManager::close_device(std::uint32_t) {}
void InputManager::handle_sdl_event(const SDL_Event &, SDL_Window *) {}
PadSnapshot InputManager::poll(SDL_Window *) { return PadSnapshot{}; }
std::string InputManager::active_controller_summary() const { return "Headless"; }
ControllerFamily InputManager::detected_controller_family() const { return ControllerFamily::Psp; }
int InputManager::try_capture_binding_event(const SDL_Event &, bool, int &) { return 0; }
const char *InputManager::action_base_name(GameAction a) noexcept { (void)a; return ""; }
const char *InputManager::action_prompt_name(GameAction a, ControllerFamily) noexcept { (void)a; return ""; }
std::string InputManager::key_label(int) { return "None"; }
std::string InputManager::pad_label(int, ControllerFamily) { return "None"; }
const char *InputManager::family_name(ControllerFamily) noexcept { return "PSP"; }

#else

ControlBindings ControlBindings::defaults() noexcept {
    ControlBindings b{};
    b.key_primary.fill(0);
    b.key_secondary.fill(0);
    b.pad_button.fill(pad_code::kUnbound);

    b.key_primary[static_cast<int>(GameAction::Cross)] = SDL_SCANCODE_J;
    b.key_secondary[static_cast<int>(GameAction::Cross)] = SDL_SCANCODE_RETURN;
    b.key_primary[static_cast<int>(GameAction::Circle)] = SDL_SCANCODE_K;
    b.key_secondary[static_cast<int>(GameAction::Circle)] = SDL_SCANCODE_ESCAPE;
    b.key_primary[static_cast<int>(GameAction::Square)] = SDL_SCANCODE_U;
    b.key_secondary[static_cast<int>(GameAction::Square)] = SDL_SCANCODE_C;
    b.key_primary[static_cast<int>(GameAction::Triangle)] = SDL_SCANCODE_I;
    b.key_secondary[static_cast<int>(GameAction::Triangle)] = SDL_SCANCODE_V;
    b.key_primary[static_cast<int>(GameAction::LTrigger)] = SDL_SCANCODE_Q;
    b.key_secondary[static_cast<int>(GameAction::LTrigger)] = SDL_SCANCODE_LEFTBRACKET;
    b.key_primary[static_cast<int>(GameAction::RTrigger)] = SDL_SCANCODE_E;
    b.key_secondary[static_cast<int>(GameAction::RTrigger)] = SDL_SCANCODE_RIGHTBRACKET;
    b.key_primary[static_cast<int>(GameAction::Start)] = SDL_SCANCODE_SPACE;
    b.key_primary[static_cast<int>(GameAction::Select)] = SDL_SCANCODE_TAB;
    b.key_secondary[static_cast<int>(GameAction::Select)] = SDL_SCANCODE_RSHIFT;
    b.key_primary[static_cast<int>(GameAction::DpadUp)] = SDL_SCANCODE_UP;
    b.key_primary[static_cast<int>(GameAction::DpadDown)] = SDL_SCANCODE_DOWN;
    b.key_primary[static_cast<int>(GameAction::DpadLeft)] = SDL_SCANCODE_LEFT;
    b.key_primary[static_cast<int>(GameAction::DpadRight)] = SDL_SCANCODE_RIGHT;
    b.key_primary[static_cast<int>(GameAction::AnalogUp)] = SDL_SCANCODE_W;
    b.key_primary[static_cast<int>(GameAction::AnalogDown)] = SDL_SCANCODE_S;
    b.key_primary[static_cast<int>(GameAction::AnalogLeft)] = SDL_SCANCODE_A;
    b.key_primary[static_cast<int>(GameAction::AnalogRight)] = SDL_SCANCODE_D;

    b.pad_button[static_cast<int>(GameAction::Cross)] = SDL_GAMEPAD_BUTTON_SOUTH;
    b.pad_button[static_cast<int>(GameAction::Circle)] = SDL_GAMEPAD_BUTTON_EAST;
    b.pad_button[static_cast<int>(GameAction::Square)] = SDL_GAMEPAD_BUTTON_WEST;
    b.pad_button[static_cast<int>(GameAction::Triangle)] = SDL_GAMEPAD_BUTTON_NORTH;
    b.pad_button[static_cast<int>(GameAction::LTrigger)] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
    b.pad_button[static_cast<int>(GameAction::RTrigger)] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    b.pad_button[static_cast<int>(GameAction::Start)] = SDL_GAMEPAD_BUTTON_START;
    b.pad_button[static_cast<int>(GameAction::Select)] = SDL_GAMEPAD_BUTTON_BACK;
    b.pad_button[static_cast<int>(GameAction::DpadUp)] = SDL_GAMEPAD_BUTTON_DPAD_UP;
    b.pad_button[static_cast<int>(GameAction::DpadDown)] = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
    b.pad_button[static_cast<int>(GameAction::DpadLeft)] = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
    b.pad_button[static_cast<int>(GameAction::DpadRight)] = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
    b.pad_button[static_cast<int>(GameAction::AnalogUp)] = pad_code::kLeftStickUp;
    b.pad_button[static_cast<int>(GameAction::AnalogDown)] = pad_code::kLeftStickDown;
    b.pad_button[static_cast<int>(GameAction::AnalogLeft)] = pad_code::kLeftStickLeft;
    b.pad_button[static_cast<int>(GameAction::AnalogRight)] = pad_code::kLeftStickRight;
    return b;
}

struct InputManager::Impl {
    std::unordered_map<SDL_JoystickID, SDL_Gamepad *> gamepads;
    std::unordered_map<SDL_JoystickID, SDL_Joystick *> joysticks;
};

InputManager::~InputManager() {
    shutdown();
}

void InputManager::initialize(bool headless) {
    if (impl_ == nullptr) impl_ = new Impl();
    if (headless) return;
    scan_existing_controllers();
}

void InputManager::shutdown() {
    if (impl_ == nullptr) return;
    for (auto &[id, pad] : impl_->gamepads) { (void)id; SDL_CloseGamepad(pad); }
    for (auto &[id, joy] : impl_->joysticks) { (void)id; SDL_CloseJoystick(joy); }
    impl_->gamepads.clear();
    impl_->joysticks.clear();
    delete impl_;
    impl_ = nullptr;
}

void InputManager::scan_existing_controllers() {
    if (impl_ == nullptr) return;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    if (ids == nullptr) return;
    for (int i = 0; i < count; ++i) open_device(ids[i]);
    SDL_free(ids);
}

void InputManager::open_device(std::uint32_t instance_id) {
    if (impl_ == nullptr) return;
    const auto id = static_cast<SDL_JoystickID>(instance_id);
    if (SDL_IsGamepad(id)) {
        if (impl_->gamepads.contains(id)) return;
        if (SDL_Gamepad *pad = SDL_OpenGamepad(id)) {
            impl_->gamepads.emplace(id, pad);
            const char *name = SDL_GetGamepadName(pad);
            std::cout << "[input] Gamepad connected: " << (name != nullptr ? name : "Unknown")
                      << " (" << family_name(detected_controller_family()) << ")\n";
        }
        return;
    }
    if (impl_->joysticks.contains(id)) return;
    if (SDL_Joystick *joy = SDL_OpenJoystick(id)) {
        impl_->joysticks.emplace(id, joy);
        const char *name = SDL_GetJoystickName(joy);
        std::cout << "[input] Generic controller connected: " << (name != nullptr ? name : "Unknown") << "\n";
    }
}

void InputManager::close_device(std::uint32_t instance_id) {
    if (impl_ == nullptr) return;
    const auto id = static_cast<SDL_JoystickID>(instance_id);
    if (auto it = impl_->gamepads.find(id); it != impl_->gamepads.end()) {
        SDL_CloseGamepad(it->second);
        impl_->gamepads.erase(it);
        std::cout << "[input] Gamepad disconnected\n";
    }
    if (auto it = impl_->joysticks.find(id); it != impl_->joysticks.end()) {
        SDL_CloseJoystick(it->second);
        impl_->joysticks.erase(it);
        std::cout << "[input] Generic controller disconnected\n";
    }
}

ControllerFamily InputManager::detected_controller_family() const {
    if (impl_ == nullptr || impl_->gamepads.empty()) {
        if (impl_ != nullptr && !impl_->joysticks.empty()) {
            const char *n = SDL_GetJoystickName(impl_->joysticks.begin()->second);
            std::string s = n != nullptr ? n : "";
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (s.find("nintendo") != std::string::npos || s.find("switch") != std::string::npos || s.find("joy-con") != std::string::npos)
                return ControllerFamily::NintendoSwitch;
            if (s.find("playstation") != std::string::npos || s.find("dualshock") != std::string::npos || s.find("dualsense") != std::string::npos)
                return ControllerFamily::PlayStation;
            if (s.find("xbox") != std::string::npos) return ControllerFamily::Xbox;
            return ControllerFamily::Xbox;
        }
        return ControllerFamily::Keyboard;
    }

    SDL_Gamepad *pad = impl_->gamepads.begin()->second;
    const SDL_GamepadType type = SDL_GetGamepadType(pad);
    switch (type) {
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE:
        return ControllerFamily::Xbox;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return ControllerFamily::PlayStation;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return ControllerFamily::NintendoSwitch;
    default: {
        const char *n = SDL_GetGamepadName(pad);
        std::string s = n != nullptr ? n : "";
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (s.find("dualsense") != std::string::npos || s.find("dualshock") != std::string::npos ||
            s.find("ps4") != std::string::npos || s.find("ps5") != std::string::npos || s.find("sony") != std::string::npos) {
            return ControllerFamily::PlayStation;
        }
        if (s.find("nintendo") != std::string::npos || s.find("switch") != std::string::npos || s.find("pro controller") != std::string::npos) {
            return ControllerFamily::NintendoSwitch;
        }
        return ControllerFamily::Xbox;
    }
    }
}

void InputManager::handle_sdl_event(const SDL_Event &event, SDL_Window *window) {
    switch (event.type) {
    case SDL_EVENT_QUIT:
        quit_requested_ = true;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_JOYSTICK_ADDED:
        open_device(event.gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
    case SDL_EVENT_JOYSTICK_REMOVED:
        close_device(event.gdevice.which);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.y > 0.0f) wheel_up_frames_ = 4;
        else if (event.wheel.y < 0.0f) wheel_down_frames_ = 4;
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (mouse_analog_) {
            mouse_accum_dx_ = std::clamp(mouse_accum_dx_ + event.motion.xrel * 0.05f, -1.0f, 1.0f);
            mouse_accum_dy_ = std::clamp(mouse_accum_dy_ + event.motion.yrel * 0.05f, -1.0f, 1.0f);
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (!event.key.repeat) {
            if (event.key.scancode == SDL_SCANCODE_F11) toggle_fullscreen_ = true;
            if (event.key.scancode == SDL_SCANCODE_F5) toggle_30hz_lock_ = true;
            if (event.key.scancode == SDL_SCANCODE_M) {
                mouse_analog_ = !mouse_analog_;
                mouse_accum_dx_ = 0.0f;
                mouse_accum_dy_ = 0.0f;
                if (window != nullptr) SDL_SetWindowRelativeMouseMode(window, mouse_analog_);
                std::cout << "[input] Mouse analog mode: " << (mouse_analog_ ? "ON" : "OFF") << "\n";
            }
        }
        break;
    default:
        break;
    }
}

int InputManager::try_capture_binding_event(const SDL_Event &event, bool capture_pad, int &out_code) {
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        if (event.key.key == SDLK_ESCAPE) return -1;
        if (!capture_pad && event.key.scancode > 0 && event.key.scancode != SDL_SCANCODE_F1 &&
            event.key.scancode != SDL_SCANCODE_F10) {
            out_code = static_cast<int>(event.key.scancode);
            return 1;
        }
    }
    if (capture_pad) {
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
            out_code = static_cast<int>(event.gbutton.button);
            return 1;
        }
        if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            const float v = normalize_axis(event.gaxis.value);
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER && event.gaxis.value > 16000) {
                out_code = pad_code::kLeftTrigger;
                return 1;
            }
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER && event.gaxis.value > 16000) {
                out_code = pad_code::kRightTrigger;
                return 1;
            }
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX && std::abs(v) > 0.65f) {
                out_code = v < 0.0f ? pad_code::kLeftStickLeft : pad_code::kLeftStickRight;
                return 1;
            }
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY && std::abs(v) > 0.65f) {
                out_code = v < 0.0f ? pad_code::kLeftStickUp : pad_code::kLeftStickDown;
                return 1;
            }
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTX && std::abs(v) > 0.65f) {
                out_code = v < 0.0f ? pad_code::kRightStickLeft : pad_code::kRightStickRight;
                return 1;
            }
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHTY && std::abs(v) > 0.65f) {
                out_code = v < 0.0f ? pad_code::kRightStickUp : pad_code::kRightStickDown;
                return 1;
            }
        }
    }
    return 0;
}

PadSnapshot InputManager::poll(SDL_Window *window) {
    (void)window;
    PadSnapshot snap{};
    snap.quit_requested = quit_requested_;
    snap.toggle_fullscreen = toggle_fullscreen_;
    snap.toggle_30hz_lock = toggle_30hz_lock_;
    toggle_fullscreen_ = false;
    toggle_30hz_lock_ = false;

    float stick_x = 0.0f;
    float stick_y = 0.0f;

    const auto eval_pad_code = [&](SDL_Gamepad *pad, int code, float &axis_val) -> bool {
        if (code < 0) return false;
        if (code < 100) {
            const bool pressed = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(code));
            axis_val = pressed ? 1.0f : 0.0f;
            return pressed;
        }
        switch (code) {
        case pad_code::kLeftTrigger:
            axis_val = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 10000 ? 1.0f : 0.0f;
            return axis_val > 0.0f;
        case pad_code::kRightTrigger:
            axis_val = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 10000 ? 1.0f : 0.0f;
            return axis_val > 0.0f;
        case pad_code::kLeftStickLeft:
            axis_val = std::max(0.0f, -normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX)));
            return axis_val > 0.0f;
        case pad_code::kLeftStickRight:
            axis_val = std::max(0.0f, normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX)));
            return axis_val > 0.0f;
        case pad_code::kLeftStickUp:
            axis_val = std::max(0.0f, -normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY)));
            return axis_val > 0.0f;
        case pad_code::kLeftStickDown:
            axis_val = std::max(0.0f, normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY)));
            return axis_val > 0.0f;
        case pad_code::kRightStickLeft:
            axis_val = std::max(0.0f, -normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX)));
            return axis_val > 0.0f;
        case pad_code::kRightStickRight:
            axis_val = std::max(0.0f, normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX)));
            return axis_val > 0.0f;
        case pad_code::kRightStickUp:
            axis_val = std::max(0.0f, -normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY)));
            return axis_val > 0.0f;
        case pad_code::kRightStickDown:
            axis_val = std::max(0.0f, normalize_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY)));
            return axis_val > 0.0f;
        default:
            return false;
        }
    };

    const auto apply_action = [&](int act_idx, float strength) {
        if (strength <= 0.0f) return;
        switch (static_cast<GameAction>(act_idx)) {
        case GameAction::Cross: snap.buttons |= psp_button::kCross; break;
        case GameAction::Circle: snap.buttons |= psp_button::kCircle; break;
        case GameAction::Square: snap.buttons |= psp_button::kSquare; break;
        case GameAction::Triangle: snap.buttons |= psp_button::kTriangle; break;
        case GameAction::LTrigger: snap.buttons |= psp_button::kLTrigger; break;
        case GameAction::RTrigger: snap.buttons |= psp_button::kRTrigger; break;
        case GameAction::Start: snap.buttons |= psp_button::kStart; break;
        case GameAction::Select: snap.buttons |= psp_button::kSelect; break;
        case GameAction::DpadUp: snap.buttons |= psp_button::kUp; break;
        case GameAction::DpadDown: snap.buttons |= psp_button::kDown; break;
        case GameAction::DpadLeft: snap.buttons |= psp_button::kLeft; break;
        case GameAction::DpadRight: snap.buttons |= psp_button::kRight; break;
        case GameAction::AnalogUp: if (strength > std::abs(stick_y)) stick_y = -strength; break;
        case GameAction::AnalogDown: if (strength > std::abs(stick_y)) stick_y = strength; break;
        case GameAction::AnalogLeft: if (strength > std::abs(stick_x)) stick_x = -strength; break;
        case GameAction::AnalogRight: if (strength > std::abs(stick_x)) stick_x = strength; break;
        default: break;
        }
    };

    if (impl_ != nullptr) {
        for (const auto &[id, pad] : impl_->gamepads) {
            (void)id;
            for (int a = 0; a < kGameActionCount; ++a) {
                float str = 0.0f;
                if (eval_pad_code(pad, bindings_.pad_button[static_cast<std::size_t>(a)], str)) {
                    apply_action(a, str);
                }
            }
            // Triggers always assist L/R if left/right shoulders are bound at defaults.
            if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 10000 &&
                bindings_.pad_button[static_cast<int>(GameAction::LTrigger)] == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) {
                snap.buttons |= psp_button::kLTrigger;
            }
            if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 10000 &&
                bindings_.pad_button[static_cast<int>(GameAction::RTrigger)] == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
                snap.buttons |= psp_button::kRTrigger;
            }
        }

        for (const auto &[id, joy] : impl_->joysticks) {
            (void)id;
            const int nbtn = SDL_GetNumJoystickButtons(joy);
            if (nbtn > 0 && SDL_GetJoystickButton(joy, 0)) snap.buttons |= psp_button::kCross;
            if (nbtn > 1 && SDL_GetJoystickButton(joy, 1)) snap.buttons |= psp_button::kCircle;
            if (nbtn > 2 && SDL_GetJoystickButton(joy, 2)) snap.buttons |= psp_button::kSquare;
            if (nbtn > 3 && SDL_GetJoystickButton(joy, 3)) snap.buttons |= psp_button::kTriangle;
            if (nbtn > 4 && SDL_GetJoystickButton(joy, 4)) snap.buttons |= psp_button::kLTrigger;
            if (nbtn > 5 && SDL_GetJoystickButton(joy, 5)) snap.buttons |= psp_button::kRTrigger;
            if (nbtn > 6 && SDL_GetJoystickButton(joy, 6)) snap.buttons |= psp_button::kSelect;
            if (nbtn > 7 && SDL_GetJoystickButton(joy, 7)) snap.buttons |= psp_button::kStart;
            if (SDL_GetNumJoystickHats(joy) > 0) {
                const Uint8 hat = SDL_GetJoystickHat(joy, 0);
                if ((hat & SDL_HAT_UP) != 0) snap.buttons |= psp_button::kUp;
                if ((hat & SDL_HAT_DOWN) != 0) snap.buttons |= psp_button::kDown;
                if ((hat & SDL_HAT_LEFT) != 0) snap.buttons |= psp_button::kLeft;
                if ((hat & SDL_HAT_RIGHT) != 0) snap.buttons |= psp_button::kRight;
            }
            if (SDL_GetNumJoystickAxes(joy) >= 2) {
                const float ax = normalize_axis(SDL_GetJoystickAxis(joy, 0));
                const float ay = normalize_axis(SDL_GetJoystickAxis(joy, 1));
                if (std::abs(ax) > std::abs(stick_x)) stick_x = ax;
                if (std::abs(ay) > std::abs(stick_y)) stick_y = ay;
            }
        }
    }

    const bool *keys = SDL_GetKeyboardState(nullptr);
    if (keys != nullptr) {
        for (int a = 0; a < kGameActionCount; ++a) {
            const int sc1 = bindings_.key_primary[static_cast<std::size_t>(a)];
            const int sc2 = bindings_.key_secondary[static_cast<std::size_t>(a)];
            const bool hit = (sc1 > 0 && sc1 < SDL_SCANCODE_COUNT && keys[sc1]) ||
                             (sc2 > 0 && sc2 < SDL_SCANCODE_COUNT && keys[sc2]);
            if (hit) apply_action(a, 1.0f);
        }
    }

    const SDL_MouseButtonFlags mouse = SDL_GetMouseState(nullptr, nullptr);
    if ((mouse & SDL_BUTTON_LMASK) != 0) snap.buttons |= psp_button::kCross;
    if ((mouse & SDL_BUTTON_RMASK) != 0) snap.buttons |= psp_button::kCircle;
    if ((mouse & SDL_BUTTON_MMASK) != 0) snap.buttons |= psp_button::kTriangle;
    if ((mouse & SDL_BUTTON_X1MASK) != 0) snap.buttons |= psp_button::kLTrigger;
    if ((mouse & SDL_BUTTON_X2MASK) != 0) snap.buttons |= psp_button::kRTrigger;
    if (wheel_up_frames_ > 0) { --wheel_up_frames_; snap.buttons |= psp_button::kUp; }
    if (wheel_down_frames_ > 0) { --wheel_down_frames_; snap.buttons |= psp_button::kDown; }
    if (mouse_analog_) {
        if (std::abs(mouse_accum_dx_) > std::abs(stick_x)) stick_x = mouse_accum_dx_;
        if (std::abs(mouse_accum_dy_) > std::abs(stick_y)) stick_y = mouse_accum_dy_;
        mouse_accum_dx_ *= 0.85f;
        mouse_accum_dy_ *= 0.85f;
    }

    snap.lx = to_psp_axis(stick_x);
    snap.ly = to_psp_axis(stick_y);
    return snap;
}

std::string InputManager::active_controller_summary() const {
    if (impl_ == nullptr) return "Headless";
    if (!impl_->gamepads.empty()) {
        const char *name = SDL_GetGamepadName(impl_->gamepads.begin()->second);
        return name != nullptr ? name : "Gamepad";
    }
    if (!impl_->joysticks.empty()) {
        const char *name = SDL_GetJoystickName(impl_->joysticks.begin()->second);
        return name != nullptr ? name : "Controller";
    }
    return "Keyboard+Mouse";
}

const char *InputManager::family_name(ControllerFamily family) noexcept {
    switch (family) {
    case ControllerFamily::PlayStation: return "DualSense / DualShock";
    case ControllerFamily::Xbox: return "Xbox Controller";
    case ControllerFamily::NintendoSwitch: return "Nintendo Switch";
    case ControllerFamily::Keyboard: return "Keyboard + Mouse";
    case ControllerFamily::Psp: return "PSP Original";
    case ControllerFamily::Auto:
    default: return "Auto (Detected)";
    }
}

const char *InputManager::action_base_name(GameAction action) noexcept {
    switch (action) {
    case GameAction::Cross: return "Confirm (Cross)";
    case GameAction::Circle: return "Cancel (Circle)";
    case GameAction::Square: return "Action (Square)";
    case GameAction::Triangle: return "Menu (Triangle)";
    case GameAction::LTrigger: return "L Shoulder";
    case GameAction::RTrigger: return "R Shoulder";
    case GameAction::Start: return "Start / Pause";
    case GameAction::Select: return "Select";
    case GameAction::DpadUp: return "D-Pad Up";
    case GameAction::DpadDown: return "D-Pad Down";
    case GameAction::DpadLeft: return "D-Pad Left";
    case GameAction::DpadRight: return "D-Pad Right";
    case GameAction::AnalogUp: return "Analog Up";
    case GameAction::AnalogDown: return "Analog Down";
    case GameAction::AnalogLeft: return "Analog Left";
    case GameAction::AnalogRight: return "Analog Right";
    default: return "";
    }
}

const char *InputManager::action_prompt_name(GameAction action, ControllerFamily family) noexcept {
    if (family == ControllerFamily::Xbox) {
        switch (action) {
        case GameAction::Cross: return "A (Confirm)";
        case GameAction::Circle: return "B (Cancel)";
        case GameAction::Square: return "X (Action)";
        case GameAction::Triangle: return "Y (Menu)";
        case GameAction::LTrigger: return "LB";
        case GameAction::RTrigger: return "RB";
        case GameAction::Start: return "Menu";
        case GameAction::Select: return "View";
        default: break;
        }
    } else if (family == ControllerFamily::NintendoSwitch) {
        switch (action) {
        case GameAction::Cross: return "B (Confirm)";
        case GameAction::Circle: return "A (Cancel)";
        case GameAction::Square: return "Y (Action)";
        case GameAction::Triangle: return "X (Menu)";
        case GameAction::LTrigger: return "L";
        case GameAction::RTrigger: return "R";
        case GameAction::Start: return "+ (Plus)";
        case GameAction::Select: return "- (Minus)";
        default: break;
        }
    } else if (family == ControllerFamily::PlayStation) {
        switch (action) {
        case GameAction::Cross: return "Cross (X)";
        case GameAction::Circle: return "Circle (O)";
        case GameAction::Square: return "Square";
        case GameAction::Triangle: return "Triangle";
        case GameAction::LTrigger: return "L1";
        case GameAction::RTrigger: return "R1";
        case GameAction::Start: return "Options";
        case GameAction::Select: return "Share";
        default: break;
        }
    }
    return action_base_name(action);
}

std::string InputManager::key_label(int scancode) {
    if (scancode <= 0 || scancode >= SDL_SCANCODE_COUNT) return "None";
    const char *n = SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode));
    return (n != nullptr && n[0] != '\0') ? std::string(n) : ("Key#" + std::to_string(scancode));
}

std::string InputManager::pad_label(int code, ControllerFamily family) {
    if (code < 0) return "None";
    switch (code) {
    case SDL_GAMEPAD_BUTTON_SOUTH:
        return family == ControllerFamily::Xbox ? "A" : (family == ControllerFamily::NintendoSwitch ? "B" : "Cross");
    case SDL_GAMEPAD_BUTTON_EAST:
        return family == ControllerFamily::Xbox ? "B" : (family == ControllerFamily::NintendoSwitch ? "A" : "Circle");
    case SDL_GAMEPAD_BUTTON_WEST:
        return family == ControllerFamily::Xbox ? "X" : (family == ControllerFamily::NintendoSwitch ? "Y" : "Square");
    case SDL_GAMEPAD_BUTTON_NORTH:
        return family == ControllerFamily::Xbox ? "Y" : (family == ControllerFamily::NintendoSwitch ? "X" : "Triangle");
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
        return family == ControllerFamily::Xbox ? "LB" : (family == ControllerFamily::NintendoSwitch ? "L" : "L1");
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        return family == ControllerFamily::Xbox ? "RB" : (family == ControllerFamily::NintendoSwitch ? "R" : "R1");
    case SDL_GAMEPAD_BUTTON_START:
        return family == ControllerFamily::Xbox ? "Menu" : (family == ControllerFamily::NintendoSwitch ? "+" : "Options");
    case SDL_GAMEPAD_BUTTON_BACK:
        return family == ControllerFamily::Xbox ? "View" : (family == ControllerFamily::NintendoSwitch ? "-" : "Share");
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "D-Up";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "D-Down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "D-Left";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "D-Right";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "L3";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "R3";
    case pad_code::kLeftTrigger: return (family == ControllerFamily::Xbox) ? "LT" : (family == ControllerFamily::NintendoSwitch ? "ZL" : "L2");
    case pad_code::kRightTrigger: return (family == ControllerFamily::Xbox) ? "RT" : (family == ControllerFamily::NintendoSwitch ? "ZR" : "R2");
    case pad_code::kLeftStickUp: return "LS Up";
    case pad_code::kLeftStickDown: return "LS Down";
    case pad_code::kLeftStickLeft: return "LS Left";
    case pad_code::kLeftStickRight: return "LS Right";
    case pad_code::kRightStickUp: return "RS Up";
    case pad_code::kRightStickDown: return "RS Down";
    case pad_code::kRightStickLeft: return "RS Left";
    case pad_code::kRightStickRight: return "RS Right";
    default:
        if (const char *n = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(code))) return std::string(n);
        return "Btn#" + std::to_string(code);
    }
}

#endif

} // namespace p2_psp
