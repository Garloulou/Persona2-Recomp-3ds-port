#pragma once

#include "psprecomp/guest_memory.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace p2_psp {

enum class CheatProfile {
    Unknown,
    InnocentSin,
    EternalPunishment,
};

struct BuiltinCheatState {
    bool inf_hp{false};
    bool inf_sp{false};
    bool no_encounters{false};
    bool quick_exp{false};
    bool max_money{false};
    bool inf_held_items{false};
    bool max_consumables{false};

    [[nodiscard]] bool any_enabled() const noexcept {
        return inf_hp || inf_sp || no_encounters || quick_exp || max_money || inf_held_items || max_consumables;
    }

    void clear() noexcept { *this = BuiltinCheatState{}; }
};

struct CwCheatLine {
    std::uint32_t addr_word{};
    std::uint32_t val_word{};
};

struct CwCheatEntry {
    std::string name;
    bool enabled{false};
    bool default_enabled{false};
    bool has_code_patch{false};
    std::vector<CwCheatLine> lines;
};

class CheatEngine {
public:
    static constexpr int kBuiltinCount = 7;

    void configure(const std::filesystem::path &game_dir, const std::filesystem::path &exe_dir,
        std::string_view disc_id, std::uint32_t data_segment_start = 0x08BD0000u);

    void reload_cwcheats();

    [[nodiscard]] CheatProfile profile() const noexcept { return profile_; }
    [[nodiscard]] const std::string &disc_id() const noexcept { return disc_id_; }
    [[nodiscard]] const std::vector<std::string> &loaded_files() const noexcept { return loaded_files_; }

    BuiltinCheatState &builtins() noexcept { return builtins_; }
    [[nodiscard]] const BuiltinCheatState &builtins() const noexcept { return builtins_; }

    [[nodiscard]] std::vector<CwCheatEntry> &cwcheats() noexcept { return cwcheats_; }
    [[nodiscard]] const std::vector<CwCheatEntry> &cwcheats() const noexcept { return cwcheats_; }

    [[nodiscard]] bool builtin_enabled(int index) const noexcept;
    void set_builtin_enabled(int index, bool enabled) noexcept;
    void toggle_builtin(int index) noexcept;
    [[nodiscard]] static const char *builtin_label(int index) noexcept;

    [[nodiscard]] bool set_cwcheat_enabled(std::string_view name, bool enabled);
    void apply_persisted_cwcheats(const std::vector<std::string> &enabled_names,
        const std::vector<std::string> &disabled_names);

    void disable_all() noexcept;
    [[nodiscard]] bool any_enabled() const noexcept;

    void apply(psprecomp::GuestMemory &memory);

    // Parses CWCheat (.ini / cheat.db) text into entries. Exposed for unit tests.
    static std::vector<CwCheatEntry> parse_cwcheat_text(std::string_view text,
        const std::vector<std::string> &accepted_disc_ids, std::uint32_t data_segment_start);

    static bool execute_cwcheat_lines(const std::vector<CwCheatLine> &lines, psprecomp::GuestMemory &memory,
        std::uint32_t data_segment_start);

private:
    void apply_p2is_builtins(psprecomp::GuestMemory &memory);
    void apply_p2ep_builtins(psprecomp::GuestMemory &memory);

    std::filesystem::path game_dir_;
    std::filesystem::path exe_dir_;
    std::string disc_id_;
    CheatProfile profile_{CheatProfile::Unknown};
    std::uint32_t data_segment_start_{0x08BD0000u};

    BuiltinCheatState builtins_{};
    std::vector<CwCheatEntry> cwcheats_;
    std::vector<std::string> loaded_files_;
    std::uint32_t last_boosted_exp_{0u};
};

} // namespace p2_psp
