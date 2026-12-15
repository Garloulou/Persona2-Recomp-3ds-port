#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace p2_psp {

[[nodiscard]] std::string path_to_utf8(const std::filesystem::path &path);

// Read-only ISO9660 view of a PSP UMD image. Paths are case-insensitive and
// use '/' separators relative to the image root (e.g. "PSP_GAME/USRDIR/pack/P2PT_ALL.cpk").
class IsoImage {
public:
    static constexpr std::uint32_t kSectorSize = 2048u;

    struct Entry {
        std::uint32_t lba{};
        std::uint32_t size{};
        bool directory{};
    };

    explicit IsoImage(const std::filesystem::path &path);
    ~IsoImage();
    IsoImage(const IsoImage &) = delete;
    IsoImage &operator=(const IsoImage &) = delete;

    [[nodiscard]] std::optional<Entry> find(std::string path) const;
    [[nodiscard]] std::uint64_t size_bytes() const noexcept { return size_bytes_; }
    std::size_t read(std::uint64_t offset, std::span<std::uint8_t> output);
    [[nodiscard]] std::vector<std::string> list(std::string directory) const;

private:
#if defined(__3DS__)
    static constexpr std::uint64_t kCacheBlockSize = 32768u;  // 32 KB blocks
    static constexpr std::size_t kCacheMaxBlocks = 16u;       // 512 KB ISO read-ahead cache
#else
    static constexpr std::uint64_t kCacheBlockSize = 131072u; // 128 KB blocks
    static constexpr std::size_t kCacheMaxBlocks = 64u;       // 8 MB ISO read-ahead cache
#endif

    struct CacheBlock {
        std::uint64_t block_index{UINT64_MAX};
        std::uint64_t last_used{};
        std::vector<std::uint8_t> data;
    };

    void scan_directory(std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth);
    [[nodiscard]] static std::string normalize(std::string path);

#if defined(__3DS__)
    std::FILE *fp_{};
#else
    std::ifstream file_;
#endif
    std::uint64_t size_bytes_{};
    std::map<std::string, Entry> entries_;
    std::vector<CacheBlock> cache_;
    std::unordered_map<std::uint64_t, std::size_t> cache_index_;
    std::uint64_t cache_serial_{};
};

} // namespace p2_psp
