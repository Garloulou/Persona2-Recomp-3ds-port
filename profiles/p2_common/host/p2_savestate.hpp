#pragma once

#include "p2_ge_state.hpp"
#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace p2_psp {

struct SaveStateInfo {
    bool valid{false};
    std::string disc_id;
    std::string profile_id;
    std::int64_t timestamp_epoch{};
    std::uint64_t vblank_count{};
};

[[nodiscard]] std::vector<std::uint8_t> compress_rle_blocks(const std::vector<std::uint8_t> &raw);
[[nodiscard]] bool decompress_rle_blocks(
    const std::uint8_t *src, std::size_t src_size, std::size_t expected_size, std::vector<std::uint8_t> &out);

[[nodiscard]] bool snapshot_environment_safe();

[[nodiscard]] bool capture_savestate_file(
    const psprecomp::Runtime &runtime,
    const gpu::GeState &ge,
    std::string_view disc_id,
    std::string_view profile_id,
    const std::filesystem::path &target_path,
    const std::filesystem::path *rotate_backup = nullptr);

[[nodiscard]] SaveStateInfo inspect_savestate_file(const std::filesystem::path &path);

[[nodiscard]] bool restore_savestate_file(
    psprecomp::Runtime &runtime,
    gpu::GeState &ge,
    std::string_view expected_disc_id,
    std::string_view expected_profile_id,
    const std::filesystem::path &path,
    std::string &error_out,
    SaveStateInfo *info_out = nullptr);

[[nodiscard]] std::string format_savestate_timestamp(std::int64_t epoch);

} // namespace p2_psp
