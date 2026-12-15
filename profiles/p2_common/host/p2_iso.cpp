#include "p2_iso.hpp"

#include "psprecomp/common.hpp"

#include <algorithm>
#include <cctype>

namespace p2_psp {
namespace {

std::uint32_t read_le32(const std::vector<std::uint8_t> &data, std::size_t offset) {
    return static_cast<std::uint32_t>(data[offset]) | (static_cast<std::uint32_t>(data[offset + 1]) << 8u) |
        (static_cast<std::uint32_t>(data[offset + 2]) << 16u) | (static_cast<std::uint32_t>(data[offset + 3]) << 24u);
}

} // namespace

std::string path_to_utf8(const std::filesystem::path &path) {
    const std::u8string text = path.u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}

#if defined(__3DS__)
IsoImage::IsoImage(const std::filesystem::path &path) {
    const std::string utf8 = path_to_utf8(path);
    fp_ = std::fopen(utf8.c_str(), "rb");
    if (fp_ == nullptr) throw psprecomp::Error("Cannot open disc image: " + utf8);
    std::setvbuf(fp_, nullptr, _IOFBF, 32768);
    std::fseek(fp_, 0, SEEK_END);
    const long fsz = std::ftell(fp_);
    size_bytes_ = fsz > 0 ? static_cast<std::uint64_t>(fsz) : std::filesystem::file_size(path);
    std::rewind(fp_);
    std::vector<std::uint8_t> primary(kSectorSize);
    if (read(16u * kSectorSize, primary) != primary.size() || primary[1] != 'C' || primary[2] != 'D' ||
        primary[3] != '0' || primary[4] != '0' || primary[5] != '1')
        throw psprecomp::Error("Not an ISO9660 image: " + utf8);
    const std::uint32_t root_lba = read_le32(primary, 156u + 2u);
    const std::uint32_t root_size = read_le32(primary, 156u + 10u);
    entries_[""] = Entry{root_lba, root_size, true};
    scan_directory(root_lba, root_size, "", 0);
}

IsoImage::~IsoImage() {
    if (fp_ != nullptr) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
}
#else
IsoImage::IsoImage(const std::filesystem::path &path) : file_(path, std::ios::binary) {
    if (!file_) throw psprecomp::Error("Cannot open disc image: " + path_to_utf8(path));
    size_bytes_ = std::filesystem::file_size(path);
    std::vector<std::uint8_t> primary(kSectorSize);
    if (read(16u * kSectorSize, primary) != primary.size() || primary[1] != 'C' || primary[2] != 'D' ||
        primary[3] != '0' || primary[4] != '0' || primary[5] != '1')
        throw psprecomp::Error("Not an ISO9660 image: " + path_to_utf8(path));
    const std::uint32_t root_lba = read_le32(primary, 156u + 2u);
    const std::uint32_t root_size = read_le32(primary, 156u + 10u);
    entries_[""] = Entry{root_lba, root_size, true};
    scan_directory(root_lba, root_size, "", 0);
}

IsoImage::~IsoImage() = default;
#endif

std::string IsoImage::normalize(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    std::string result;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '/' && (result.empty() || result.back() == '/')) continue;
        result.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(path[i]))));
    }
    while (!result.empty() && result.back() == '/') result.pop_back();
    return result;
}

void IsoImage::scan_directory(std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth) {
    if (depth > 16) return;
    std::vector<std::uint8_t> data(size);
    if (read(static_cast<std::uint64_t>(lba) * kSectorSize, data) != data.size()) return;
    std::size_t offset = 0u;
    while (offset < data.size()) {
        const std::uint8_t length = data[offset];
        if (length == 0u) {
            offset = (offset / kSectorSize + 1u) * kSectorSize;
            continue;
        }
        if (offset + length > data.size() || length < 34u) break;
        const std::uint8_t name_length = data[offset + 32u];
        const std::uint32_t entry_lba = read_le32(data, offset + 2u);
        const std::uint32_t entry_size = read_le32(data, offset + 10u);
        const bool directory = (data[offset + 25u] & 2u) != 0u;
        std::string name(reinterpret_cast<const char *>(data.data() + offset + 33u), name_length);
        offset += length;
        if (name_length == 1u && (name[0] == '\0' || name[0] == '\1')) continue;
        if (const auto version = name.find(';'); version != std::string::npos) name.resize(version);
        const std::string full = normalize(prefix.empty() ? name : prefix + "/" + name);
        entries_[full] = Entry{entry_lba, entry_size, directory};
        if (directory) scan_directory(entry_lba, entry_size, full, depth + 1);
    }
}

std::optional<IsoImage::Entry> IsoImage::find(std::string path) const {
    const auto found = entries_.find(normalize(std::move(path)));
    if (found == entries_.end()) return std::nullopt;
    return found->second;
}

std::size_t IsoImage::read(std::uint64_t offset, std::span<std::uint8_t> output) {
    if (offset >= size_bytes_ || output.empty()) return 0u;
    const std::size_t total = static_cast<std::size_t>(std::min<std::uint64_t>(output.size(), size_bytes_ - offset));
    if (cache_.empty()) cache_.resize(kCacheMaxBlocks);

    std::size_t copied = 0u;
    while (copied < total) {
        const std::uint64_t pos = offset + copied;
        const std::uint64_t block_idx = pos / kCacheBlockSize;
        const std::size_t in_block = static_cast<std::size_t>(pos % kCacheBlockSize);
        const std::size_t take = std::min<std::size_t>(total - copied, static_cast<std::size_t>(kCacheBlockSize) - in_block);

        ++cache_serial_;
        std::size_t slot = SIZE_MAX;
        if (const auto it = cache_index_.find(block_idx); it != cache_index_.end()) {
            slot = it->second;
        } else {
            // Find an empty or least-recently-used block slot.
            std::uint64_t oldest_tick = UINT64_MAX;
            for (std::size_t i = 0; i < cache_.size(); ++i) {
                if (cache_[i].block_index == UINT64_MAX) {
                    slot = i;
                    break;
                }
                if (cache_[i].last_used < oldest_tick) {
                    oldest_tick = cache_[i].last_used;
                    slot = i;
                }
            }
            CacheBlock &blk = cache_[slot];
            if (blk.block_index != UINT64_MAX) cache_index_.erase(blk.block_index);
            const std::uint64_t block_off = block_idx * kCacheBlockSize;
            const std::size_t read_len = static_cast<std::size_t>(std::min<std::uint64_t>(kCacheBlockSize, size_bytes_ - block_off));
            blk.data.resize(read_len);
#if defined(__3DS__)
            std::fseek(fp_, static_cast<long>(block_off), SEEK_SET);
            const std::size_t got = std::fread(blk.data.data(), 1u, read_len, fp_);
            blk.data.resize(got);
#else
            file_.clear();
            file_.seekg(static_cast<std::streamoff>(block_off));
            file_.read(reinterpret_cast<char *>(blk.data.data()), static_cast<std::streamsize>(read_len));
            blk.data.resize(static_cast<std::size_t>(file_.gcount()));
#endif
            blk.block_index = block_idx;
            cache_index_[block_idx] = slot;
        }

        CacheBlock &blk = cache_[slot];
        blk.last_used = cache_serial_;
        if (in_block >= blk.data.size()) break;
        const std::size_t avail = std::min<std::size_t>(take, blk.data.size() - in_block);
        std::copy_n(blk.data.data() + in_block, avail, output.data() + copied);
        copied += avail;
        if (avail < take) break;
    }
    return copied;
}

std::vector<std::string> IsoImage::list(std::string directory) const {
    const std::string prefix = normalize(std::move(directory));
    std::vector<std::string> names;
    for (const auto &[path, entry] : entries_) {
        (void)entry;
        if (path.empty() || path.size() <= prefix.size()) continue;
        if (!prefix.empty() && (path.compare(0, prefix.size(), prefix) != 0 || path[prefix.size()] != '/')) continue;
        const std::string rest = prefix.empty() ? path : path.substr(prefix.size() + 1u);
        if (rest.find('/') == std::string::npos) names.push_back(rest);
    }
    return names;
}

} // namespace p2_psp
