#pragma once

#include "p2_kernel.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace p2_psp {

class BinaryWriter;
class BinaryReader;

using HleFunction = std::function<void(Runtime &, AllegrexContext &)>;

[[nodiscard]] inline std::uint32_t arg(const AllegrexContext &ctx, unsigned index) noexcept {
    return index < 4u ? ctx.gpr[4u + index] : ctx.gpr[8u + (index - 4u)];
}

[[nodiscard]] inline std::uint64_t arg64(const AllegrexContext &ctx, unsigned low_index) noexcept {
    return static_cast<std::uint64_t>(arg(ctx, low_index)) |
        (static_cast<std::uint64_t>(arg(ctx, low_index + 1u)) << 32u);
}

[[nodiscard]] std::string read_cstring(
    const psprecomp::GuestMemory &memory, std::uint32_t address, std::size_t max_length = 512u);
void write_cstring(
    psprecomp::GuestMemory &memory, std::uint32_t address, std::string_view text, std::size_t capacity);
void store64(psprecomp::GuestMemory &memory, std::uint32_t address, std::uint64_t value);

class HleRegistrar {
public:
    explicit HleRegistrar(Runtime &runtime);

    void add(std::string_view library, std::string_view name, HleFunction function);
    bool try_add(std::string_view library, std::string_view name, HleFunction function);
    void add_nid(std::string_view library, std::uint32_t nid, HleFunction function);
    void bind(std::string_view library, std::uint32_t nid, std::string_view name, HleFunction function);
    [[nodiscard]] bool bound(const std::string &library, std::uint32_t nid) const;
    [[nodiscard]] std::size_t count() const noexcept { return bound_.size(); }

private:
    Runtime &runtime_;
    std::map<std::pair<std::string, std::string>, std::uint32_t> nids_by_name_;
    std::set<std::pair<std::string, std::uint32_t>> bound_;
};

[[nodiscard]] bool trace_sync();
void log_sync(const std::string &message);
void log_once(const std::string &key, const std::string &message);
std::size_t read_open_file(std::uint32_t fd, std::uint64_t offset, std::uint8_t *output, std::size_t size);

void register_sysmem(HleRegistrar &hle);
void register_threadman(HleRegistrar &hle);
void register_system(HleRegistrar &hle);
void register_io(
    HleRegistrar &hle, const std::filesystem::path &game_dir, const std::filesystem::path &disc_image,
    const std::filesystem::path &memory_stick);
void register_media(HleRegistrar &hle);
void register_utility(HleRegistrar &hle, const std::filesystem::path &memory_stick);
void register_audio_codecs(HleRegistrar &hle);

void serialize_io_state(BinaryWriter &out);
[[nodiscard]] bool deserialize_io_state(BinaryReader &in);
void serialize_media_state(BinaryWriter &out);
[[nodiscard]] bool deserialize_media_state(BinaryReader &in);
void current_display_mode(std::uint32_t &fb_addr, std::uint32_t &stride, std::uint32_t &format);
void serialize_utility_state(BinaryWriter &out);
[[nodiscard]] bool deserialize_utility_state(BinaryReader &in);
[[nodiscard]] bool audio_codecs_snapshot_safe();
void serialize_audio_codecs_state(BinaryWriter &out);
[[nodiscard]] bool deserialize_audio_codecs_state(BinaryReader &in);

} // namespace p2_psp
