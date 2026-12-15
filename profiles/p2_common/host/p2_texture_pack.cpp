#include "p2_texture_pack.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

#if defined(P2_HAS_SDL3)
#include <SDL3/SDL.h>
#endif

#if defined(P2_ANDROID_APP)
#include <atomic>
#include <memory>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 4096
#include "../../mhp3rd/third_party/stb_image.h"
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#endif

namespace p2_psp::gpu {
namespace {

// Self-contained XXH32 & XXH64 matching standard xxHash / PPSSPP texture hashing.
constexpr std::uint32_t kXxh32Prime1 = 0x9E3779B1u;
constexpr std::uint32_t kXxh32Prime2 = 0x85EBCA77u;
constexpr std::uint32_t kXxh32Prime3 = 0xC2B2AE3Du;
constexpr std::uint32_t kXxh32Prime4 = 0x27D4EB2Fu;
constexpr std::uint32_t kXxh32Prime5 = 0x165667B1u;

constexpr std::uint64_t kXxh64Prime1 = 0x9E3779B185EBCA87ull;
constexpr std::uint64_t kXxh64Prime2 = 0xC2B2AE3D27D4EB4Full;
constexpr std::uint64_t kXxh64Prime3 = 0x165667B19E3779F9ull;
constexpr std::uint64_t kXxh64Prime4 = 0x85EBCA77C2B2AE63ull;
constexpr std::uint64_t kXxh64Prime5 = 0x27D4EB2F165667C5ull;

[[nodiscard]] inline std::uint32_t read_u32(const std::uint8_t *p) noexcept {
    std::uint32_t v{};
    std::memcpy(&v, p, 4);
    return v;
}

[[nodiscard]] inline std::uint64_t read_u64(const std::uint8_t *p) noexcept {
    std::uint64_t v{};
    std::memcpy(&v, p, 8);
    return v;
}

[[nodiscard]] std::uint32_t xxh32(const void *input, std::size_t len, std::uint32_t seed = 0u) noexcept {
    const auto *p = static_cast<const std::uint8_t *>(input);
    const auto *const end = p + len;
    std::uint32_t h32{};
    if (len >= 16u) {
        const auto *const limit = end - 16u;
        std::uint32_t v1 = seed + kXxh32Prime1 + kXxh32Prime2;
        std::uint32_t v2 = seed + kXxh32Prime2;
        std::uint32_t v3 = seed;
        std::uint32_t v4 = seed - kXxh32Prime1;
        do {
            v1 = std::rotl(v1 + read_u32(p) * kXxh32Prime2, 13) * kXxh32Prime1; p += 4;
            v2 = std::rotl(v2 + read_u32(p) * kXxh32Prime2, 13) * kXxh32Prime1; p += 4;
            v3 = std::rotl(v3 + read_u32(p) * kXxh32Prime2, 13) * kXxh32Prime1; p += 4;
            v4 = std::rotl(v4 + read_u32(p) * kXxh32Prime2, 13) * kXxh32Prime1; p += 4;
        } while (p <= limit);
        h32 = std::rotl(v1, 1) + std::rotl(v2, 7) + std::rotl(v3, 12) + std::rotl(v4, 18);
    } else {
        h32 = seed + kXxh32Prime5;
    }
    h32 += static_cast<std::uint32_t>(len);
    while (p + 4 <= end) {
        h32 = std::rotl(h32 + read_u32(p) * kXxh32Prime3, 17) * kXxh32Prime4;
        p += 4;
    }
    while (p < end) {
        h32 = std::rotl(h32 + (*p) * kXxh32Prime5, 11) * kXxh32Prime1;
        ++p;
    }
    h32 ^= h32 >> 15;
    h32 *= kXxh32Prime2;
    h32 ^= h32 >> 13;
    h32 *= kXxh32Prime3;
    h32 ^= h32 >> 16;
    return h32;
}

[[nodiscard]] inline std::uint64_t xxh64_round(std::uint64_t acc, std::uint64_t input) noexcept {
    acc += input * kXxh64Prime2;
    acc = std::rotl(acc, 31);
    acc *= kXxh64Prime1;
    return acc;
}

[[nodiscard]] inline std::uint64_t xxh64_merge_round(std::uint64_t acc, std::uint64_t val) noexcept {
    val = xxh64_round(0u, val);
    acc ^= val;
    acc = acc * kXxh64Prime1 + kXxh64Prime4;
    return acc;
}

[[nodiscard]] std::uint64_t xxh64(const void *input, std::size_t len, std::uint64_t seed = 0ull) noexcept {
    const auto *p = static_cast<const std::uint8_t *>(input);
    const auto *const end = p + len;
    std::uint64_t h64{};
    if (len >= 32u) {
        const auto *const limit = end - 32u;
        std::uint64_t v1 = seed + kXxh64Prime1 + kXxh64Prime2;
        std::uint64_t v2 = seed + kXxh64Prime2;
        std::uint64_t v3 = seed;
        std::uint64_t v4 = seed - kXxh64Prime1;
        do {
            v1 = xxh64_round(v1, read_u64(p)); p += 8;
            v2 = xxh64_round(v2, read_u64(p)); p += 8;
            v3 = xxh64_round(v3, read_u64(p)); p += 8;
            v4 = xxh64_round(v4, read_u64(p)); p += 8;
        } while (p <= limit);
        h64 = std::rotl(v1, 1) + std::rotl(v2, 7) + std::rotl(v3, 12) + std::rotl(v4, 18);
        h64 = xxh64_merge_round(h64, v1);
        h64 = xxh64_merge_round(h64, v2);
        h64 = xxh64_merge_round(h64, v3);
        h64 = xxh64_merge_round(h64, v4);
    } else {
        h64 = seed + kXxh64Prime5;
    }
    h64 += static_cast<std::uint64_t>(len);
    while (p + 8 <= end) {
        h64 ^= xxh64_round(0u, read_u64(p));
        h64 = std::rotl(h64, 27) * kXxh64Prime1 + kXxh64Prime4;
        p += 8;
    }
    while (p + 4 <= end) {
        h64 ^= static_cast<std::uint64_t>(read_u32(p)) * kXxh64Prime1;
        h64 = std::rotl(h64, 23) * kXxh64Prime2 + kXxh64Prime3;
        p += 4;
    }
    while (p < end) {
        h64 ^= static_cast<std::uint64_t>(*p) * kXxh64Prime5;
        h64 = std::rotl(h64, 11) * kXxh64Prime1;
        ++p;
    }
    h64 ^= h64 >> 33;
    h64 *= kXxh64Prime2;
    h64 ^= h64 >> 29;
    h64 *= kXxh64Prime3;
    h64 ^= h64 >> 32;
    return h64;
}

[[nodiscard]] std::string to_lower_trim(std::string s) {
    std::size_t b = 0u;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1u]))) --e;
    s = s.substr(b, e - b);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

[[nodiscard]] std::uint32_t texture_data_bytes(const TextureState &tex) noexcept {
    const std::uint32_t stride = tex.buffer_width != 0u ? tex.buffer_width : tex.width;
    const std::uint32_t h = tex.height;
    switch (tex.format) {
    case TextureFormat::Clut4: return (stride * h) / 2u;
    case TextureFormat::Clut8: return stride * h;
    case TextureFormat::Rgba5650:
    case TextureFormat::Rgba5551:
    case TextureFormat::Rgba4444:
    case TextureFormat::Clut16: return stride * h * 2u;
    case TextureFormat::Rgba8888:
    case TextureFormat::Clut32: return stride * h * 4u;
    case TextureFormat::Dxt1: return ((tex.width + 3u) / 4u) * ((tex.height + 3u) / 4u) * 8u;
    case TextureFormat::Dxt3:
    case TextureFormat::Dxt5: return ((tex.width + 3u) / 4u) * ((tex.height + 3u) / 4u) * 16u;
    default: return stride * h * 2u;
    }
}

[[nodiscard]] std::uint32_t log2_pow2(std::uint32_t v) noexcept {
    std::uint32_t r = 0u;
    while (v > 1u) {
        v >>= 1u;
        ++r;
    }
    return r;
}

[[nodiscard]] std::string hex16(std::uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return std::string(buf);
}

[[nodiscard]] std::string hex8(std::uint32_t v) {
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08x", static_cast<unsigned int>(v));
    return std::string(buf);
}

[[nodiscard]] bool is_hex_string(const std::string &s) {
    if (s.empty()) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

// PPSSPP replacement keys are independent of the legacy native dump format below.
// `rows` is the number of texture lines PPSSPP hashed (0: the full height).
[[nodiscard]] std::array<std::string, 8> replacement_keys(const GuestMemory &memory, const TextureState &tex,
    bool reduced, std::uint32_t rows = 0u) {
    if (tex.width == 0u || tex.height == 0u) return {};
    if (rows == 0u || rows > tex.height) rows = tex.height;
    const auto stride_pixels = tex.buffer_width != 0u ? tex.buffer_width : tex.width;
    const auto bits = texture_data_bytes(tex) * 8u / (stride_pixels * tex.height);
    if (bits == 0u) return {};
    const auto address = tex.address & 0x0FFFFFF0u;
    const auto stride_bytes = stride_pixels * bits / 8u;
    const auto row_bytes = tex.width * bits / 8u;
    constexpr std::uint64_t seed = 0xBACD7814u;
    std::uint32_t hash{};
    if (stride_pixels <= tex.width) {
        const auto bytes = (stride_bytes * (rows - 1u) + row_bytes) / (reduced ? 2u : 1u);
        const auto *data = memory.raw_pointer(address, bytes);
        if (data == nullptr || bytes == 0u) return {};
        hash = static_cast<std::uint32_t>(xxh64(data, bytes, seed));
    } else {
        const auto bytes = row_bytes / (reduced ? 2u : 1u);
        const auto *data = memory.raw_pointer(address, stride_bytes * (rows - 1u) + bytes);
        if (data == nullptr || bytes == 0u) return {};
        for (std::uint32_t row = 0u; row < rows; ++row)
            hash = (hash * 11u) ^ static_cast<std::uint32_t>(xxh64(data + row * stride_bytes, bytes, seed));
    }
    const auto dimensions = (log2_pow2(tex.height) << 8u) | log2_pow2(tex.width);
    std::uint32_t low = dimensions;
    if (tex.format == TextureFormat::Clut4 || tex.format == TextureFormat::Clut8 ||
        tex.format == TextureFormat::Clut16 || tex.format == TextureFormat::Clut32) {
        const auto entry_bytes = tex.clut_format == 3u ? 4u : 2u;
        const auto base_bytes = ((tex.clut_format_word >> 16u) & 0x1Fu) * 16u * entry_bytes;
        const auto bytes = std::min(tex.clut_load_bytes + base_bytes, tex.clut_max_bytes);
        const auto *palette = bytes == 0u ? nullptr : memory.raw_pointer(tex.clut_address & 0x0FFFFFF0u, bytes);
        const std::uint8_t empty_palette{};
        low ^= xxh32(palette != nullptr ? palette : &empty_palette, palette != nullptr ? bytes : 0u, 0xC0108888u)
            ^ tex.clut_format_word;
    }
    const auto high = static_cast<std::uint64_t>(address) << 32u;
    const auto data = hex8(hash);
    return {hex16(high | low) + data, hex16(low) + data, hex16(high) + data, hex16(0u) + data,
        hex16(high | low) + hex8(0u), hex16(low) + hex8(0u), hex16(high) + hex8(0u), data};
}

} // namespace

void compute_texture_pack_keys(const GuestMemory &memory, const TextureState &tex, std::string &full_key_xxh64,
    std::string &ignore_addr_key, std::string &data_hash_key, std::string &clut_data_key) {
    const std::uint32_t bytes = texture_data_bytes(tex);
    std::uint32_t data_hash = 0u;
    if (bytes > 0u && tex.address != 0u && memory.contains(tex.address, bytes)) {
        if (const std::uint8_t *ptr = memory.raw_pointer(tex.address, bytes)) {
            const std::uint64_t h64 = xxh64(ptr, bytes);
            data_hash = static_cast<std::uint32_t>(h64 ^ (h64 >> 32u));
        }
    }
    std::uint32_t clut_hash = 0u;
    const bool is_clut = tex.format == TextureFormat::Clut4 || tex.format == TextureFormat::Clut8 ||
                         tex.format == TextureFormat::Clut16 || tex.format == TextureFormat::Clut32;
    if (is_clut && tex.clut_address != 0u) {
        const std::uint32_t cbytes = tex.clut_max_bytes != 0u ? tex.clut_max_bytes
                                     : (tex.format == TextureFormat::Clut4 ? 32u : 512u);
        if (memory.contains(tex.clut_address, cbytes)) {
            if (const std::uint8_t *cptr = memory.raw_pointer(tex.clut_address, cbytes)) {
                clut_hash = xxh32(cptr, cbytes, 0xC001D00Du);
            }
        }
    }
    const std::uint32_t dim_word = (log2_pow2(tex.height) << 8u) | log2_pow2(tex.width);
    const std::uint32_t low_word = (clut_hash ^ dim_word) | (static_cast<std::uint32_t>(tex.format) << 16u);
    const std::uint64_t full_cache = (static_cast<std::uint64_t>(tex.address & 0x0FFFFFFFu) << 32u) | low_word;
    const std::uint64_t no_addr_cache = static_cast<std::uint64_t>(low_word);

    data_hash_key = hex8(data_hash);
    clut_data_key = hex8(clut_hash ^ data_hash);
    ignore_addr_key = hex16(no_addr_cache) + data_hash_key;
    full_key_xxh64 = hex16(full_cache) + data_hash_key;
}

TexturePackManager::~TexturePackManager() {
    shutdown();
}

void TexturePackManager::initialize(const std::string &game_title, const std::filesystem::path &mods_dir) {
    shutdown();
    std::error_code ec;
    std::filesystem::path base = std::filesystem::current_path(ec);
#if defined(P2_HAS_SDL3)
    if (const char *sdl_base = SDL_GetBasePath(); sdl_base != nullptr && sdl_base[0] != '\0') {
        base = std::filesystem::path(sdl_base);
    }
#endif
    textures_root_ = base / "textures";
    dump_root_ = textures_root_ / "dump";
    dump_enabled_ = (std::getenv("P2_DUMP_TEXTURES") != nullptr);

    hash_map_.clear();
    entries_.clear();
    dumped_keys_.clear();
    tall_cache_.clear();

    // Scan <exe_dir>/textures and optional user Documents/Persona2/textures (with game-ID subfolders).
    auto scan_with_subfolders = [this, &game_title](const std::filesystem::path &dir) {
        scan_directory_root(dir);
        if (game_title.find("Innocent Sin") != std::string::npos) {
            scan_directory_root(dir / "ULUS10584");
        } else if (game_title.find("Eternal Punishment") != std::string::npos) {
            scan_directory_root(dir / "NPJH50581");
            scan_directory_root(dir / "ULUS10585");
        }
    };
    scan_with_subfolders(textures_root_);
    if (const char *user_home = std::getenv("USERPROFILE"); user_home != nullptr && user_home[0] != '\0') {
        scan_with_subfolders(std::filesystem::path(user_home) / "Documents" / "Persona2" / "textures");
    } else if (const char *unix_home = std::getenv("HOME"); unix_home != nullptr && unix_home[0] != '\0') {
        scan_with_subfolders(std::filesystem::path(unix_home) / "Documents" / "Persona2" / "textures");
    }
    if (game_title.find("Innocent Sin") != std::string::npos) {
        for (const char *id : {"308752", "451629", "376821"}) scan_mod(mods_dir / id);
    } else if (game_title.find("Eternal Punishment") != std::string::npos) {
        for (const char *id : {"ep-ppsspp", "489695"}) scan_mod(mods_dir / id);
    }

    if (!hash_map_.empty()) {
        stop_workers_ = false;
        const std::size_t worker_count = 2u;
        for (std::size_t i = 0; i < worker_count; ++i) {
            workers_.emplace_back([this]() { worker_loop(); });
        }
        std::cout << "[texpack] Loaded " << hash_map_.size() << " HD texture mappings from "
                  << textures_root_.string() << "\n";
#if defined(P2_ANDROID_APP)
        SDL_Log("Persona 2 HD textures: %zu mappings loaded", hash_map_.size());
#endif
    }
    initialized_ = true;
}

void TexturePackManager::scan_mod(const std::filesystem::path &root) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return;
    // Overlay-only packs ship replacements using the base pack's relative filenames.
    for (auto &entry : entries_) {
        if (!entry.relative_path.empty() && std::filesystem::is_regular_file(root / entry.relative_path, ec))
            entry.path = root / entry.relative_path;
    }
    scan_directory_root(root);
    std::cout << "[texpack] Installed mod: " << root.filename().string() << "\n";
}

void TexturePackManager::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_workers_ = true;
        decode_queue_.clear();
    }
    cv_.notify_all();
    for (auto &t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
    hash_map_.clear();
    tall_cache_.clear();
    entries_.clear();
    initialized_ = false;
}

void TexturePackManager::scan_directory_root(const std::filesystem::path &root) {
    std::error_code ec;
    if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) return;

    const auto ini = root / "textures.ini";
    if (std::filesystem::exists(ini, ec)) {
        parse_textures_ini(ini, root);
    }

    for (const auto &entry : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const auto rel = std::filesystem::relative(entry.path(), root, ec);
        if (!ec && !rel.empty() && to_lower_trim(rel.begin()->string()) == "dump") continue;
        std::string ext = to_lower_trim(entry.path().extension().string());
        if (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".bmp") continue;

        std::string stem = to_lower_trim(entry.path().stem().string());
        if (stem.size() == 24u || stem.size() == 16u || stem.size() == 8u) {
            if (!is_hex_string(stem)) continue;
        } else {
            continue;
        }
        if (hash_map_.contains(stem)) continue;
        PackEntry pe{};
        pe.path = entry.path();
        pe.relative_path = rel;
        pe.id = static_cast<std::uint64_t>(entries_.size() + 1u);
        const std::size_t idx = entries_.size();
        entries_.push_back(std::move(pe));
        hash_map_[stem] = idx;
    }
}

void TexturePackManager::parse_textures_ini(const std::filesystem::path &ini_path, const std::filesystem::path &pack_root) {
    std::ifstream in(ini_path);
    if (!in) return;
    std::string section;
    std::string line;
    std::unordered_map<std::string, std::size_t> by_file;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto hash_pos = line.find('#');
        if (hash_pos != std::string::npos) line.resize(hash_pos);
        const std::string trimmed = to_lower_trim(line);
        if (trimmed.empty() || trimmed[0] == ';') continue;
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            section = trimmed.substr(1u, trimmed.size() - 2u);
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = to_lower_trim(line.substr(0u, eq));
        std::string v = line.substr(eq + 1u);
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();

        if (section == "hashes" && !k.empty() && !v.empty()) {
            std::replace(v.begin(), v.end(), '\\', '/');
            const std::filesystem::path relative(v);
            if (relative.has_root_path() || std::find(relative.begin(), relative.end(), "..") != relative.end()) continue;
            std::filesystem::path tex_path = pack_root / relative;
            std::error_code ec;
            if (!std::filesystem::is_regular_file(tex_path, ec)) continue;
            const std::string norm_path = tex_path.generic_string();
            auto it_file = by_file.find(norm_path);
            std::size_t idx{};
            if (it_file != by_file.end()) {
                idx = it_file->second;
            } else {
                PackEntry pe{};
                pe.path = std::move(tex_path);
                pe.relative_path = relative;
                pe.id = static_cast<std::uint64_t>(entries_.size() + 1u);
                idx = entries_.size();
                entries_.push_back(std::move(pe));
                by_file.emplace(norm_path, idx);
            }
            hash_map_[k] = idx;
        }
    }
}

void TexturePackManager::worker_loop() {
#if defined(_WIN32)
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    for (;;) {
        std::size_t idx = 0u;
        std::filesystem::path file_path;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stop_workers_ || !decode_queue_.empty(); });
            if (stop_workers_) break;
            idx = decode_queue_.front();
            decode_queue_.pop_front();
            if (idx >= entries_.size()) continue;
            file_path = entries_[idx].path;
        }

        HdTextureImage decoded{};
        bool ok = load_image_rgba(file_path, decoded);
#if defined(P2_ANDROID_APP)
        // This PC pack ships a blank logo sprite. Keep the original PSP
        // sprite on Android when the supplied replacement is transparent.
        if (ok && file_path.filename() == "Persona2.png" &&
            file_path.parent_path().parent_path().filename() == "308752" &&
            std::none_of(decoded.pixels.begin(), decoded.pixels.end(),
                         [](std::uint32_t pixel) { return (pixel & 0xFF000000u) != 0u; })) {
            ok = false;
            SDL_Log("Persona 2 HD textures: using original title logo");
        }
#endif

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (idx < entries_.size()) {
                if (ok) {
                    entries_[idx].image = std::move(decoded);
                    entries_[idx].state = PackEntry::State::Ready;
                } else {
                    entries_[idx].state = PackEntry::State::Failed;
                }
            }
        }
    }
#if defined(_WIN32)
    CoUninitialize();
#endif
}

// For a 512-line texture PPSSPP hashes only max(272, highest V the draws used) lines, so a pack dumped by PPSSPP
// holds keys for some height between 272 and 511 that the full-height keys above never match. Try each of them,
// once per texture content (the result is cached, the cache is bounded).
std::size_t TexturePackManager::find_tall_texture(const GuestMemory &memory, const TextureState &tex) {
    const std::string content = replacement_keys(memory, tex, false)[0];
    if (content.empty()) return SIZE_MAX;
    if (const auto it = tall_cache_.find(content); it != tall_cache_.end()) return it->second;
    std::size_t idx = SIZE_MAX;
    for (std::uint32_t rows = 272u; rows < 512u && idx == SIZE_MAX; ++rows) {
        for (const bool reduced : {true, false}) {
            for (const auto &key : replacement_keys(memory, tex, reduced, rows)) {
                if (const auto it = hash_map_.find(key); it != hash_map_.end()) {
                    idx = it->second;
                    break;
                }
            }
            if (idx != SIZE_MAX) break;
        }
    }
    if (tall_cache_.size() >= 4096u) tall_cache_.clear();
    tall_cache_.emplace(content, idx);
    return idx;
}

const HdTextureImage *TexturePackManager::lookup_or_queue(const GuestMemory &memory, const TextureState &tex,
    std::uint64_t &out_pack_id) {
    if (!enabled_ || hash_map_.empty()) return nullptr;

    std::size_t idx = SIZE_MAX;
    for (const bool reduced : {true, false}) {
        for (const auto &key : replacement_keys(memory, tex, reduced)) {
            if (const auto it = hash_map_.find(key); it != hash_map_.end()) {
                idx = it->second;
                break;
            }
        }
        if (idx != SIZE_MAX) break;
    }
    if (idx == SIZE_MAX && tex.height == 512u) idx = find_tall_texture(memory, tex);
    if (idx == SIZE_MAX) {
        std::string full_key, ignore_addr_key, data_hash_key, clut_data_key;
        compute_texture_pack_keys(memory, tex, full_key, ignore_addr_key, data_hash_key, clut_data_key);
        for (const std::string *key : {&full_key, &ignore_addr_key, &clut_data_key, &data_hash_key}) {
            if (const auto it = hash_map_.find(*key); it != hash_map_.end()) {
                idx = it->second;
                break;
            }
        }
    }
    if (idx == SIZE_MAX) return nullptr;

    std::lock_guard<std::mutex> lock(mutex_);
    if (idx >= entries_.size()) return nullptr;
    PackEntry &pe = entries_[idx];
    if (pe.state == PackEntry::State::Ready) {
        out_pack_id = pe.id;
        return &pe.image;
    }
    if (pe.state == PackEntry::State::Unloaded) {
        if (std::getenv("P2_TRACE_TEXTURE_PACK") != nullptr)
            std::cout << "[texpack] Matched " << pe.path.string() << "\n";
        pe.state = PackEntry::State::Queued;
        decode_queue_.push_back(idx);
        cv_.notify_one();
    }
    return nullptr;
}

void TexturePackManager::maybe_dump_texture(const GuestMemory &memory, const TextureState &tex, const std::uint32_t *rgba) {
    if (!dump_enabled_ || rgba == nullptr || tex.width == 0u || tex.height == 0u) return;
    std::string full_key, ignore_addr_key, data_hash_key, clut_data_key;
    compute_texture_pack_keys(memory, tex, full_key, ignore_addr_key, data_hash_key, clut_data_key);
    if (!dumped_keys_.insert(ignore_addr_key).second) return;

    std::error_code ec;
    std::filesystem::create_directories(dump_root_, ec);
    const std::filesystem::path out_path = dump_root_ / (ignore_addr_key + ".png");
    if (!std::filesystem::exists(out_path, ec)) {
        (void)save_image_png(out_path, static_cast<int>(tex.width), static_cast<int>(tex.height), rgba);
    }
}

bool TexturePackManager::load_image_rgba(const std::filesystem::path &path, HdTextureImage &out) {
#if defined(P2_ANDROID_APP)
    int width = 0, height = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load(path.c_str(), &width, &height, nullptr, STBI_rgb_alpha), stbi_image_free);
    if (!pixels || width <= 0 || height <= 0) return false;
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    std::memcpy(out.pixels.data(), pixels.get(), out.pixels.size() * sizeof(std::uint32_t));
    static std::atomic_flag first_image;
    if (!first_image.test_and_set(std::memory_order_relaxed))
        SDL_Log("Persona 2 HD textures: decoded %dx%d replacement", width, height);
    return true;
#elif !defined(_WIN32)
    (void)path;
    (void)out;
    return false;
#else
    IWICImagingFactory *factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || factory == nullptr) return false;

    IWICBitmapDecoder *decoder = nullptr;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    IWICBitmapFrameDecode *frame = nullptr;
    if (SUCCEEDED(hr) && decoder != nullptr) {
        hr = decoder->GetFrame(0, &frame);
    }
    IWICFormatConverter *converter = nullptr;
    if (SUCCEEDED(hr) && frame != nullptr) {
        hr = factory->CreateFormatConverter(&converter);
        if (SUCCEEDED(hr) && converter != nullptr) {
            hr = converter->Initialize(
                frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
    }

    UINT w = 0, h = 0;
    bool ok = false;
    if (SUCCEEDED(hr) && converter != nullptr && SUCCEEDED(converter->GetSize(&w, &h)) && w > 0u && h > 0u && w <= 4096u && h <= 4096u) {
        out.width = static_cast<int>(w);
        out.height = static_cast<int>(h);
        out.pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
        hr = converter->CopyPixels(nullptr, w * 4u, static_cast<UINT>(out.pixels.size() * 4u),
            reinterpret_cast<BYTE *>(out.pixels.data()));
        ok = SUCCEEDED(hr);
    }

    if (converter != nullptr) converter->Release();
    if (frame != nullptr) frame->Release();
    if (decoder != nullptr) decoder->Release();
    factory->Release();
    return ok;
#endif
}

bool TexturePackManager::save_image_png(const std::filesystem::path &path, int w, int h, const std::uint32_t *rgba) {
#if !defined(_WIN32)
    (void)path; (void)w; (void)h; (void)rgba;
    return false;
#else
    if (rgba == nullptr || w <= 0 || h <= 0) return false;
    IWICImagingFactory *factory = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || factory == nullptr) return false;

    IWICStream *stream = nullptr;
    IWICBitmapEncoder *encoder = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    IPropertyBag2 *props = nullptr;
    bool ok = false;

    hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, &props);
    if (SUCCEEDED(hr)) hr = frame->Initialize(props);
    if (SUCCEEDED(hr)) hr = frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h));
    if (SUCCEEDED(hr)) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
        hr = frame->SetPixelFormat(&fmt);
    }
    if (SUCCEEDED(hr)) {
        const UINT stride = static_cast<UINT>(w * 4);
        hr = frame->WritePixels(static_cast<UINT>(h), stride, stride * static_cast<UINT>(h),
            const_cast<BYTE *>(reinterpret_cast<const BYTE *>(rgba)));
    }
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) {
        hr = encoder->Commit();
        ok = SUCCEEDED(hr);
    }

    if (props != nullptr) props->Release();
    if (frame != nullptr) frame->Release();
    if (encoder != nullptr) encoder->Release();
    if (stream != nullptr) stream->Release();
    factory->Release();
    return ok;
#endif
}

} // namespace p2_psp::gpu
