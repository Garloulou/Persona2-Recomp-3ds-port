#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace p2_psp {

// Dependency-free Discord Rich Presence IPC client (\\.\pipe\discord-ipc-0..9 on Windows).
class DiscordPresence {
public:
    ~DiscordPresence();

    void start(std::string app_id, std::string game_title, std::string large_image_key);
    void shutdown();

    void set_enabled(bool enabled);
    void set_app_id(std::string app_id);
    void update_activity(std::string details, std::string state, std::string small_text);

    [[nodiscard]] bool connected() const noexcept { return connected_.load(); }
    [[nodiscard]] bool has_app_id() const;

private:
    void worker_loop();
    void clear_activity_unlocked();
    void close_pipe_unlocked();
    bool try_connect_and_handshake_unlocked();
    bool send_frame_unlocked(std::uint32_t opcode, const std::string &json_payload);
    bool read_frame_unlocked(std::uint32_t &out_opcode, std::string &out_payload);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    bool running_{false};
    bool stop_{false};
    bool enabled_{true};
    bool dirty_{false};
    std::atomic<bool> connected_{false};

    std::string app_id_;
    std::string game_title_;
    std::string large_image_key_{"cover"};
    std::string details_;
    std::string state_;
    std::string small_text_;
    std::int64_t start_timestamp_{0};
    std::uint64_t nonce_counter_{1u};

    void *pipe_handle_{nullptr}; // HANDLE on Windows (INVALID_HANDLE_VALUE represented as nullptr)
};

[[nodiscard]] DiscordPresence &discord_presence();

} // namespace p2_psp
