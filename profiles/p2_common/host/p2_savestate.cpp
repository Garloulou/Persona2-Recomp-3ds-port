#include "p2_savestate.hpp"

#include "p2_binary_io.hpp"
#include "p2_hle.hpp"
#include "p2_kernel.hpp"
#include "p2_sas_core.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace p2_psp {
namespace {

constexpr std::uint32_t kStateMagic = 0x54533250u; // "P2ST"
constexpr std::uint32_t kStateVersion = 1u;
constexpr std::size_t kMaxRawStateBytes = 128u * 1024u * 1024u;

[[nodiscard]] std::string normalize_id(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        if (std::isalnum(static_cast<unsigned char>(ch))) {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
        }
    }
    return out;
}

[[nodiscard]] std::uint64_t fnv1a_64(const std::uint8_t *data, std::size_t size) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 1099511628211ull;
    }
    return h;
}

[[nodiscard]] bool write_atomic_file(const std::filesystem::path &path, const std::vector<std::uint8_t> &bytes,
    const std::filesystem::path *rotate_backup) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        if (!bytes.empty() && !out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
            return false;
        }
        out.flush();
        if (!out) return false;
    }
    if (rotate_backup != nullptr && !rotate_backup->empty() && std::filesystem::is_regular_file(path, ec)) {
        std::filesystem::remove(*rotate_backup, ec);
        std::filesystem::rename(path, *rotate_backup, ec);
        if (ec) {
            std::filesystem::copy_file(path, *rotate_backup, std::filesystem::copy_options::overwrite_existing, ec);
        }
    }
    std::filesystem::remove(path, ec);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::copy_file(tmp, path, std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(tmp, ec);
        if (ec) return false;
    }
    return true;
}

struct WireHeader {
    std::uint32_t magic{kStateMagic};
    std::uint32_t version{kStateVersion};
    std::int64_t timestamp_epoch{};
    std::uint64_t vblank_count{};
    std::uint64_t uncompressed_size{};
    std::uint64_t payload_hash{};
    std::array<char, 16> disc_id{};
    std::array<char, 8> profile_id{};
};

void copy_ascii(std::array<char, 16> &dst, std::string_view src) noexcept {
    dst.fill(0);
    const std::size_t n = std::min(dst.size() - 1u, src.size());
    std::copy_n(src.data(), n, dst.data());
}

void copy_ascii(std::array<char, 8> &dst, std::string_view src) noexcept {
    dst.fill(0);
    const std::size_t n = std::min(dst.size() - 1u, src.size());
    std::copy_n(src.data(), n, dst.data());
}

std::string read_ascii(const char *buf, std::size_t cap) {
    std::size_t n = 0u;
    while (n < cap && buf[n] != '\0') ++n;
    return std::string(buf, n);
}

} // namespace

std::vector<std::uint8_t> compress_rle_blocks(const std::vector<std::uint8_t> &raw) {
    BinaryWriter out;
    out.reserve(std::max<std::size_t>(1024u, raw.size() / 4u));
    const std::size_t n = raw.size();
    std::size_t i = 0u;
    while (i < n) {
        // Scan for long uniform byte runs (>= 16 identical bytes) which dominate PSP RAM/VRAM.
        const std::size_t lit_start = i;
        while (i < n) {
            std::size_t run = 1u;
            const std::uint8_t b = raw[i];
            while (i + run < n && raw[i + run] == b && run < 0x7FFFFFFFu) {
                // Step by 8-byte words once aligned for high throughput on zeroed regions.
                if (run >= 16u && i + run + 8u <= n) {
                    const std::uint64_t pat = static_cast<std::uint64_t>(b) * 0x0101010101010101ull;
                    std::uint64_t word = 0u;
                    std::memcpy(&word, raw.data() + i + run, 8u);
                    if (word == pat) {
                        run += 8u;
                        continue;
                    }
                }
                ++run;
            }
            if (run >= 16u) {
                if (i > lit_start) {
                    out.write_pod<std::uint8_t>(0x00u);
                    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(i - lit_start));
                    out.write_bytes(raw.data() + lit_start, i - lit_start);
                }
                out.write_pod<std::uint8_t>(0x80u);
                out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(run));
                out.write_pod<std::uint8_t>(b);
                i += run;
                break;
            }
            i += run;
            if (i == n) {
                out.write_pod<std::uint8_t>(0x00u);
                out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(i - lit_start));
                out.write_bytes(raw.data() + lit_start, i - lit_start);
            }
        }
    }
    return out.take();
}

bool decompress_rle_blocks(
    const std::uint8_t *src, std::size_t src_size, std::size_t expected_size, std::vector<std::uint8_t> &out) {
    if (expected_size > kMaxRawStateBytes) return false;
    BinaryReader in(src, src_size);
    out.clear();
    out.reserve(expected_size);
    while (in.remaining() > 0u) {
        std::uint8_t tag = 0u;
        std::uint32_t count = 0u;
        if (!in.read_pod(tag) || !in.read_pod(count)) return false;
        if (out.size() + count > expected_size) return false;
        if (tag == 0x80u) {
            std::uint8_t val = 0u;
            if (!in.read_pod(val)) return false;
            out.insert(out.end(), count, val);
        } else if (tag == 0x00u) {
            const std::size_t old = out.size();
            out.resize(old + count);
            if (!in.read_bytes(out.data() + old, count)) return false;
        } else {
            return false;
        }
    }
    return in.ok() && out.size() == expected_size;
}

bool snapshot_environment_safe() {
    return kernel().snapshot_safe() && audio_codecs_snapshot_safe();
}

bool capture_savestate_file(const psprecomp::Runtime &runtime, const gpu::GeState &ge, std::string_view disc_id,
    std::string_view profile_id, const std::filesystem::path &target_path, const std::filesystem::path *rotate_backup) {
    if (!snapshot_environment_safe()) return false;
    BinaryWriter raw;
    raw.reserve(runtime.memory().size() + runtime.memory().vram_size() + 256u * 1024u);
    raw.write_pod(runtime.cpu());
    raw.write_blob(runtime.memory().bytes());
    raw.write_blob(runtime.memory().vram_bytes());
    kernel().serialize_state(raw);
    ge.serialize_state(raw);
    serialize_io_state(raw);
    serialize_media_state(raw);
    serialize_utility_state(raw);
    audio::serialize_sas_state(raw);
    serialize_audio_codecs_state(raw);

    const std::vector<std::uint8_t> raw_bytes = raw.take();
    const std::vector<std::uint8_t> compressed = compress_rle_blocks(raw_bytes);

    WireHeader hdr{};
    hdr.timestamp_epoch = static_cast<std::int64_t>(std::time(nullptr));
    hdr.vblank_count = kernel().vblank_count();
    hdr.uncompressed_size = static_cast<std::uint64_t>(raw_bytes.size());
    hdr.payload_hash = fnv1a_64(raw_bytes.data(), raw_bytes.size());
    copy_ascii(hdr.disc_id, normalize_id(disc_id));
    copy_ascii(hdr.profile_id, profile_id);

    BinaryWriter file;
    file.reserve(sizeof(hdr) + compressed.size());
    file.write_pod(hdr);
    file.write_bytes(compressed.data(), compressed.size());
    return write_atomic_file(target_path, file.data(), rotate_backup);
}

SaveStateInfo inspect_savestate_file(const std::filesystem::path &path) {
    SaveStateInfo info{};
    std::ifstream in(path, std::ios::binary);
    if (!in) return info;
    WireHeader hdr{};
    if (!in.read(reinterpret_cast<char *>(&hdr), sizeof(hdr))) return info;
    if (hdr.magic != kStateMagic || hdr.version != kStateVersion || hdr.uncompressed_size == 0u ||
        hdr.uncompressed_size > kMaxRawStateBytes) {
        return info;
    }
    info.valid = true;
    info.disc_id = read_ascii(hdr.disc_id.data(), hdr.disc_id.size());
    info.profile_id = read_ascii(hdr.profile_id.data(), hdr.profile_id.size());
    info.timestamp_epoch = hdr.timestamp_epoch;
    info.vblank_count = hdr.vblank_count;
    return info;
}

bool restore_savestate_file(psprecomp::Runtime &runtime, gpu::GeState &ge, std::string_view expected_disc_id,
    std::string_view expected_profile_id, const std::filesystem::path &path, std::string &error_out,
    SaveStateInfo *info_out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        error_out = "No saved state file found.";
        return false;
    }
    const auto sz = in.tellg();
    if (sz < static_cast<std::streamoff>(sizeof(WireHeader))) {
        error_out = "Save state file is too small or corrupted.";
        return false;
    }
    in.seekg(0);
    std::vector<std::uint8_t> disk_bytes(static_cast<std::size_t>(sz));
    if (!in.read(reinterpret_cast<char *>(disk_bytes.data()), sz)) {
        error_out = "Could not read save state file.";
        return false;
    }
    WireHeader hdr{};
    std::memcpy(&hdr, disk_bytes.data(), sizeof(hdr));
    if (hdr.magic != kStateMagic || hdr.version != kStateVersion) {
        error_out = "Unsupported save state version.";
        return false;
    }
    const std::string saved_disc = read_ascii(hdr.disc_id.data(), hdr.disc_id.size());
    const std::string saved_prof = read_ascii(hdr.profile_id.data(), hdr.profile_id.size());
    const std::string want_disc = normalize_id(expected_disc_id);
    if ((!want_disc.empty() && !saved_disc.empty() && saved_disc != want_disc) ||
        (!expected_profile_id.empty() && !saved_prof.empty() && saved_prof != expected_profile_id)) {
        error_out = "Save state belongs to a different Persona 2 game or region.";
        return false;
    }

    std::vector<std::uint8_t> raw;
    if (!decompress_rle_blocks(disk_bytes.data() + sizeof(hdr), disk_bytes.size() - sizeof(hdr),
            static_cast<std::size_t>(hdr.uncompressed_size), raw)) {
        error_out = "Save state decompression failed.";
        return false;
    }
    if (fnv1a_64(raw.data(), raw.size()) != hdr.payload_hash) {
        error_out = "Save state checksum mismatch.";
        return false;
    }

    BinaryReader reader(raw.data(), raw.size());
    psprecomp::AllegrexContext next_cpu{};
    std::vector<std::uint8_t> next_ram;
    std::vector<std::uint8_t> next_vram;
    if (!reader.read_pod(next_cpu) || !reader.read_blob(next_ram, 64u * 1024u * 1024u) ||
        !reader.read_blob(next_vram, 8u * 1024u * 1024u)) {
        error_out = "Save state header payload truncated.";
        return false;
    }
    if (next_ram.size() != runtime.memory().bytes().size() ||
        next_vram.size() != runtime.memory().vram_bytes().size()) {
        error_out = "Save state RAM/VRAM size mismatch.";
        return false;
    }

    if (!kernel().deserialize_state(reader, next_cpu) || !ge.deserialize_state(reader) ||
        !deserialize_io_state(reader) || !deserialize_media_state(reader) ||
        !deserialize_utility_state(reader) || !audio::deserialize_sas_state(reader) ||
        !deserialize_audio_codecs_state(reader) || reader.remaining() != 0u) {
        error_out = "Save state subsystem restore failed.";
        return false;
    }
    runtime.memory().restore_ram_bytes(next_ram);
    runtime.memory().restore_vram_bytes(next_vram);
    runtime.cpu() = next_cpu;
    runtime.invalidate_chain_context();

    if (info_out != nullptr) {
        info_out->valid = true;
        info_out->disc_id = saved_disc;
        info_out->profile_id = saved_prof;
        info_out->timestamp_epoch = hdr.timestamp_epoch;
        info_out->vblank_count = hdr.vblank_count;
    }
    return true;
}

std::string format_savestate_timestamp(std::int64_t epoch) {
    if (epoch <= 0) return "";
    const std::time_t t = static_cast<std::time_t>(epoch);
    std::tm tm{};
#if defined(_WIN32)
    if (localtime_s(&tm, &t) != 0) return "";
#else
    if (localtime_r(&t, &tm) == nullptr) return "";
#endif
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d-%02d %02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    return std::string(buf);
}

} // namespace p2_psp
