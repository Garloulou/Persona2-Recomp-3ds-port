#include "p2_discord_rpc.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace p2_psp {
namespace {

std::string json_escape(const std::string &in) {
    std::string out;
    out.reserve(in.size() + 8u);
    for (unsigned char c : in) {
        switch (c) {
        case '\"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20u) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

bool is_numeric_app_id(const std::string &id) {
    if (id.size() < 15u || id.size() > 24u) return false;
    for (unsigned char c : id) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

} // namespace

DiscordPresence &discord_presence() {
    // Never destroyed: SdlHost (created first, destroyed last) calls discord_presence().shutdown()
    // from its destructor. A plain function-local static would already be gone at that point.
    static DiscordPresence *instance = new DiscordPresence();
    return *instance;
}

DiscordPresence::~DiscordPresence() {
    shutdown();
}

void DiscordPresence::start(std::string app_id, std::string game_title, std::string large_image_key) {
    shutdown();
    std::lock_guard<std::mutex> lock(mutex_);
    if (const char *env_id = std::getenv("P2_DISCORD_APP_ID"); env_id != nullptr && env_id[0] != '\0') {
        app_id_ = env_id;
    } else if (!app_id.empty()) {
        app_id_ = std::move(app_id);
    }
    game_title_ = std::move(game_title);
    large_image_key_ = large_image_key.empty() ? "cover" : std::move(large_image_key);
    if (details_.empty()) details_ = game_title_;
    if (small_text_.empty()) small_text_ = "Persona 2 PC Port";
    start_timestamp_ = static_cast<std::int64_t>(std::time(nullptr));
    stop_ = false;
    dirty_ = true;
    running_ = true;
    worker_ = std::thread(&DiscordPresence::worker_loop, this);
}

void DiscordPresence::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    running_ = false;
    connected_ = false;
}

void DiscordPresence::set_enabled(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (enabled_ == enabled) return;
        enabled_ = enabled;
        dirty_ = true;
    }
    cv_.notify_all();
}

void DiscordPresence::set_app_id(std::string app_id) {
    if (const char *env_id = std::getenv("P2_DISCORD_APP_ID"); env_id != nullptr && env_id[0] != '\0') {
        app_id = env_id;
    }
    if (app_id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (app_id_ == app_id) return;
        app_id_ = std::move(app_id);
        close_pipe_unlocked();
        dirty_ = true;
    }
    cv_.notify_all();
}

void DiscordPresence::update_activity(std::string details, std::string state, std::string small_text) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (details_ == details && state_ == state && small_text_ == small_text) return;
        details_ = std::move(details);
        state_ = std::move(state);
        small_text_ = std::move(small_text);
        dirty_ = true;
    }
    cv_.notify_all();
}

bool DiscordPresence::has_app_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return is_numeric_app_id(app_id_);
}

void DiscordPresence::close_pipe_unlocked() {
#if defined(_WIN32)
    if (pipe_handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(pipe_handle_));
        pipe_handle_ = nullptr;
    }
#endif
    connected_ = false;
}

bool DiscordPresence::send_frame_unlocked(std::uint32_t opcode, const std::string &json_payload) {
#if !defined(_WIN32)
    (void)opcode;
    (void)json_payload;
    return false;
#else
    if (pipe_handle_ == nullptr) return false;
    const std::uint32_t header[2] = {opcode, static_cast<std::uint32_t>(json_payload.size())};
    DWORD written = 0;
    if (!WriteFile(static_cast<HANDLE>(pipe_handle_), header, sizeof(header), &written, nullptr) ||
        written != sizeof(header)) {
        close_pipe_unlocked();
        return false;
    }
    if (!json_payload.empty()) {
        if (!WriteFile(static_cast<HANDLE>(pipe_handle_), json_payload.data(),
                static_cast<DWORD>(json_payload.size()), &written, nullptr) ||
            written != static_cast<DWORD>(json_payload.size())) {
            close_pipe_unlocked();
            return false;
        }
    }
    return true;
#endif
}

bool DiscordPresence::read_frame_unlocked(std::uint32_t &out_opcode, std::string &out_payload) {
#if !defined(_WIN32)
    (void)out_opcode;
    (void)out_payload;
    return false;
#else
    if (pipe_handle_ == nullptr) return false;
    std::uint32_t header[2]{};
    DWORD bytes_read = 0;
    if (!ReadFile(static_cast<HANDLE>(pipe_handle_), header, sizeof(header), &bytes_read, nullptr) ||
        bytes_read != sizeof(header) || header[1] > 65536u) {
        close_pipe_unlocked();
        return false;
    }
    out_opcode = header[0];
    out_payload.resize(header[1]);
    if (header[1] > 0u) {
        if (!ReadFile(static_cast<HANDLE>(pipe_handle_), out_payload.data(), header[1], &bytes_read, nullptr) ||
            bytes_read != header[1]) {
            close_pipe_unlocked();
            return false;
        }
    }
    return true;
#endif
}

bool DiscordPresence::try_connect_and_handshake_unlocked() {
#if !defined(_WIN32)
    return false;
#else
    if (pipe_handle_ != nullptr) return true;
    if (!is_numeric_app_id(app_id_)) return false;

    for (int i = 0; i < 10; ++i) {
        wchar_t pipe_name[64];
        std::swprintf(pipe_name, std::size(pipe_name), L"\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        DWORD mode = PIPE_READMODE_BYTE;
        SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
        pipe_handle_ = h;

        const std::string handshake = "{\"v\":1,\"client_id\":\"" + json_escape(app_id_) + "\"}";
        if (!send_frame_unlocked(0u, handshake)) continue;

        std::uint32_t op = 0;
        std::string resp;
        if (!read_frame_unlocked(op, resp)) continue;
        if (resp.find("\"evt\":\"ERROR\"") != std::string::npos) {
            std::cerr << "[discord] Handshake rejected: " << resp << "\n";
            close_pipe_unlocked();
            return false;
        }
        connected_ = true;
        if (std::getenv("P2_LOG_DISCORD") != nullptr) {
            std::cout << "[discord] Connected to discord-ipc-" << i << " (app_id=" << app_id_ << ")\n";
        }
        return true;
    }
    return false;
#endif
}

void DiscordPresence::clear_activity_unlocked() {
#if defined(_WIN32)
    if (pipe_handle_ == nullptr) return;
    const DWORD pid = GetCurrentProcessId();
    const std::string payload =
        "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) +
        ",\"activity\":null},\"nonce\":\"p2_" + std::to_string(nonce_counter_++) + "\"}";
    (void)send_frame_unlocked(1u, payload);
#endif
}

void DiscordPresence::worker_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
        if (!enabled_) {
            if (pipe_handle_ != nullptr) {
                clear_activity_unlocked();
                close_pipe_unlocked();
            }
            dirty_ = false;
            cv_.wait_for(lock, std::chrono::seconds(5), [&] { return stop_ || enabled_; });
            continue;
        }

        if (pipe_handle_ == nullptr) {
            if (!try_connect_and_handshake_unlocked()) {
                cv_.wait_for(lock, std::chrono::seconds(5), [&] { return stop_ || !enabled_; });
                continue;
            }
            dirty_ = true;
        }

        if (dirty_ && pipe_handle_ != nullptr) {
            dirty_ = false;
#if defined(_WIN32)
            const DWORD pid = GetCurrentProcessId();
            std::string payload =
                "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) +
                ",\"activity\":{";
            if (!details_.empty()) payload += "\"details\":\"" + json_escape(details_) + "\",";
            if (!state_.empty()) payload += "\"state\":\"" + json_escape(state_) + "\",";
            payload +=
                "\"timestamps\":{\"start\":" + std::to_string(start_timestamp_) + "}," +
                "\"assets\":{" +
                "\"large_image\":\"" + json_escape(large_image_key_) + "\"," +
                "\"large_text\":\"" + json_escape(game_title_) + "\"," +
                "\"small_text\":\"" + json_escape(small_text_) + "\"" +
                "}," +
                "\"instance\":true" +
                "}},\"nonce\":\"p2_" + std::to_string(nonce_counter_++) + "\"}";
            if (send_frame_unlocked(1u, payload)) {
                std::uint32_t op = 0;
                std::string resp;
                (void)read_frame_unlocked(op, resp);
                if (std::getenv("P2_LOG_DISCORD") != nullptr && !resp.empty()) {
                    std::cout << "[discord] SET_ACTIVITY ack (" << resp.size() << " bytes)\n";
                }
            }
#endif
        }

        cv_.wait_for(lock, std::chrono::seconds(5), [&] { return stop_ || dirty_ || !enabled_; });
    }

    if (pipe_handle_ != nullptr) {
        clear_activity_unlocked();
        close_pipe_unlocked();
    }
}

} // namespace p2_psp
