#pragma once

#include "p2_ge_state.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace p2_psp::gpu {

struct HdTextureImage {
    int width{};
    int height{};
    std::vector<std::uint32_t> pixels; // RGBA8888 (R in low byte)
};

// Loads PPSSPP-compatible HD texture packs from <exe_dir>/textures/ (including
// textures.ini with [options]/[hashes] and direct <hash>.png files), plus optional
// P2_DUMP_TEXTURES=1 texture dumping so packs can be authored and tested easily.
class TexturePackManager {
public:
    TexturePackManager() = default;
    ~TexturePackManager();

    void initialize(const std::string &game_title, const std::filesystem::path &mods_dir);
    void shutdown();

    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool has_entries() const noexcept { return !hash_map_.empty(); }
    [[nodiscard]] std::size_t entry_count() const noexcept { return hash_map_.size(); }

    // Computes a stable PSP texture signature and looks up an HD replacement.
    // The returned image is owned by the manager and stays valid until shutdown.
    const HdTextureImage *lookup_or_queue(const GuestMemory &memory, const TextureState &tex,
        std::uint64_t &out_pack_id);

    // Dumps decoded base texture once per session when P2_DUMP_TEXTURES=1.
    void maybe_dump_texture(const GuestMemory &memory, const TextureState &tex, const std::uint32_t *rgba);

private:
    struct PackEntry {
        std::filesystem::path path;
        std::filesystem::path relative_path;
        enum class State : std::uint8_t { Unloaded, Queued, Ready, Failed } state{State::Unloaded};
        HdTextureImage image;
        std::uint64_t id{};
    };

    void scan_directory_root(const std::filesystem::path &root);
    void scan_mod(const std::filesystem::path &root);
    void parse_textures_ini(const std::filesystem::path &ini_path, const std::filesystem::path &pack_root);
    void worker_loop();
    [[nodiscard]] std::size_t find_tall_texture(const GuestMemory &memory, const TextureState &tex);

    [[nodiscard]] static bool load_image_rgba(const std::filesystem::path &path, HdTextureImage &out);
    [[nodiscard]] static bool save_image_png(const std::filesystem::path &path, int w, int h, const std::uint32_t *rgba);

    std::filesystem::path textures_root_;
    std::filesystem::path dump_root_;
    bool initialized_{false};
    bool enabled_{true};
    bool dump_enabled_{false};

    // Maps hex keys (lowercase 24-char full key, 16-char cache/addr key, or 8-char data key) -> PackEntry*
    std::unordered_map<std::string, std::size_t> hash_map_;
    std::vector<PackEntry> entries_;
    std::unordered_set<std::string> dumped_keys_;
    std::unordered_map<std::string, std::size_t> tall_cache_; // texture content -> entry (SIZE_MAX: none)

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::size_t> decode_queue_;
    std::vector<std::thread> workers_;
    bool stop_workers_{false};
};

// Computes 24-hex (cache_key16 + data_hash8) & short keys for a PSP texture.
void compute_texture_pack_keys(const GuestMemory &memory, const TextureState &tex, std::string &full_key_xxh64,
    std::string &ignore_addr_key, std::string &data_hash_key, std::string &clut_data_key);

} // namespace p2_psp::gpu
