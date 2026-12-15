#include "p2_cheats.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <unordered_set>

namespace p2_psp {
namespace {

constexpr std::uint32_t kCwCheatRamBase = 0x08800000u;

// Verified in profiles/p2is/generated (ULUS-10584 AOT corpus):
// Character array starts at 0x08E3CA6C (stride 84, 7 slots): +0 flags, +16 CurHP, +18 MaxHP, +20 CurSP, +22 MaxSP.
constexpr std::uint32_t kIsPartyBase = 0x08E3CA6Cu;
constexpr std::uint32_t kIsPartyStride = 84u;
constexpr std::uint32_t kIsPartySlots = 7u;
constexpr std::uint32_t kIsMoneyAddr = 0x08E3AC2Cu;
constexpr std::uint32_t kIsItemStart = 0x08E3AC35u;
constexpr std::uint32_t kIsItemEnd = 0x08E3AEF4u;
constexpr std::uint32_t kIsConsumableStart = 0x08E3ACA8u;
constexpr std::uint32_t kIsConsumableEnd = 0x08E3ACF3u;
constexpr std::uint32_t kIsEncounterGaugeAddr = 0x08E36BF4u;
constexpr std::uint32_t kIsBattleExpPoolAddr = 0x08E69810u;

// Verified in profiles/p2ep/generated (ULJM-06081 / NPJH-50581 AOT corpus):
// Menu party array at 0x08EE9368 (stride 84, 7 slots) and Battle party array at 0x08F1BA78 (stride 84, 5 slots).
constexpr std::uint32_t kEpPartyBase = 0x08EE9368u;
constexpr std::uint32_t kEpPartyStride = 84u;
constexpr std::uint32_t kEpPartySlots = 7u;
constexpr std::uint32_t kEpBattleBase = 0x08F1BA78u;
constexpr std::uint32_t kEpBattleStride = 84u;
constexpr std::uint32_t kEpBattleSlots = 5u;
constexpr std::uint32_t kEpMoneyAddr = 0x08EE7448u;
constexpr std::uint32_t kEpItemStart = 0x08EE744Cu;
constexpr std::uint32_t kEpItemEnd = 0x08EE76E0u;
constexpr std::uint32_t kEpTarotAddr = 0x08EE77D6u;
constexpr std::uint32_t kEpTarotCount = 23u;
constexpr std::uint32_t kEpIncenseAddr = 0x08EE7804u;
constexpr std::uint32_t kEpIncenseEnd = 0x08EE7844u;
constexpr std::uint32_t kEpSkillCardAddr = 0x08EE7844u;
constexpr std::uint32_t kEpSkillCardEnd = 0x08EE78D6u;
constexpr std::uint32_t kEpEncounterGaugeAddr = 0x08EE22A4u;
constexpr std::uint32_t kEpBattleExpPoolAddr = 0x08F1CD8Cu;

constexpr std::uint32_t kMaxMoneyValue = 99999999u;
constexpr std::uint32_t kExpMultiplier = 8u;
constexpr std::uint32_t kMaxExpBatch = 999999u;

[[nodiscard]] std::string trim_ws(std::string_view s) {
    std::size_t b = 0u;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1u]))) --e;
    return std::string(s.substr(b, e - b));
}

[[nodiscard]] std::string normalize_disc_id(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        if (std::isalnum(static_cast<unsigned char>(ch))) {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
        }
    }
    return out;
}

[[nodiscard]] std::string format_hyphen_disc_id(std::string_view norm) {
    if (norm.size() == 9u) {
        return std::string(norm.substr(0u, 4u)) + "-" + std::string(norm.substr(4u));
    }
    return std::string(norm);
}

[[nodiscard]] bool parse_hex_u32(std::string_view token, std::uint32_t &out) noexcept {
    if (token.empty()) return false;
    if (token.size() >= 2u && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        token.remove_prefix(2u);
    } else if (token[0] == '$') {
        token.remove_prefix(1u);
    }
    if (token.empty() || token.size() > 8u) return false;
    std::uint32_t acc = 0u;
    for (const char ch : token) {
        acc <<= 4u;
        if (ch >= '0' && ch <= '9') acc |= static_cast<std::uint32_t>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') acc |= static_cast<std::uint32_t>(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') acc |= static_cast<std::uint32_t>(ch - 'A' + 10);
        else return false;
    }
    out = acc;
    return true;
}

[[nodiscard]] std::uint32_t resolve_psp_addr(std::uint32_t raw_offset) noexcept {
    const std::uint32_t masked = raw_offset & 0x0FFFFFFFu;
    return (masked >= kCwCheatRamBase) ? masked : (kCwCheatRamBase + (masked & 0x01FFFFFFu));
}

[[nodiscard]] bool can_access_ram(const psprecomp::GuestMemory &mem, std::uint32_t addr, std::uint32_t size) noexcept {
    const std::uint32_t canon = psprecomp::GuestMemory::canonical(addr);
    if (canon < psprecomp::GuestMemory::kPhysicalBase) return false;
    const std::uint32_t offset = canon - psprecomp::GuestMemory::kPhysicalBase;
    return offset <= mem.size() && size <= (mem.size() - offset);
}

[[nodiscard]] bool can_write_data_ram(const psprecomp::GuestMemory &mem, std::uint32_t addr, std::uint32_t size,
    std::uint32_t data_segment_start) noexcept {
    const std::uint32_t canon = psprecomp::GuestMemory::canonical(addr);
    return canon >= data_segment_start && can_access_ram(mem, canon, size);
}

[[nodiscard]] std::string strip_comment(std::string_view line) {
    for (std::size_t i = 0u; i < line.size(); ++i) {
        if (line[i] == ';' || line[i] == '#') return std::string(line.substr(0u, i));
        if (line[i] == '/' && (i + 1u) < line.size() && line[i + 1u] == '/') return std::string(line.substr(0u, i));
    }
    return std::string(line);
}

void write_ram8(psprecomp::GuestMemory &mem, std::uint32_t addr, std::uint8_t val, std::uint32_t data_start) noexcept {
    if (can_write_data_ram(mem, addr, 1u, data_start)) mem.store8(addr, val);
}

void write_ram16(psprecomp::GuestMemory &mem, std::uint32_t addr, std::uint16_t val, std::uint32_t data_start) noexcept {
    if ((addr & 1u) == 0u && can_write_data_ram(mem, addr, 2u, data_start)) {
        mem.store16(addr, val);
    } else if (can_write_data_ram(mem, addr, 2u, data_start)) {
        mem.store8(addr, static_cast<std::uint8_t>(val & 0xFFu));
        mem.store8(addr + 1u, static_cast<std::uint8_t>((val >> 8u) & 0xFFu));
    }
}

void write_ram32(psprecomp::GuestMemory &mem, std::uint32_t addr, std::uint32_t val, std::uint32_t data_start) noexcept {
    if ((addr & 3u) == 0u && can_write_data_ram(mem, addr, 4u, data_start)) {
        mem.store32(addr, val);
    } else if (can_write_data_ram(mem, addr, 4u, data_start)) {
        mem.store8(addr, static_cast<std::uint8_t>(val & 0xFFu));
        mem.store8(addr + 1u, static_cast<std::uint8_t>((val >> 8u) & 0xFFu));
        mem.store8(addr + 2u, static_cast<std::uint8_t>((val >> 16u) & 0xFFu));
        mem.store8(addr + 3u, static_cast<std::uint8_t>((val >> 24u) & 0xFFu));
    }
}

[[nodiscard]] std::uint16_t read_ram16(const psprecomp::GuestMemory &mem, std::uint32_t addr) noexcept {
    if ((addr & 1u) == 0u) return mem.load16(addr);
    return static_cast<std::uint16_t>(mem.load8(addr)) |
           (static_cast<std::uint16_t>(mem.load8(addr + 1u)) << 8u);
}

[[nodiscard]] std::uint32_t read_ram32(const psprecomp::GuestMemory &mem, std::uint32_t addr) noexcept {
    if ((addr & 3u) == 0u) return mem.load32(addr);
    return static_cast<std::uint32_t>(mem.load8(addr)) |
           (static_cast<std::uint32_t>(mem.load8(addr + 1u)) << 8u) |
           (static_cast<std::uint32_t>(mem.load8(addr + 2u)) << 16u) |
           (static_cast<std::uint32_t>(mem.load8(addr + 3u)) << 24u);
}

[[nodiscard]] std::vector<std::string> accepted_ids_for_profile(CheatProfile profile, std::string_view raw_disc) {
    std::vector<std::string> ids;
    const auto push_id = [&](std::string_view v) {
        const std::string norm = normalize_disc_id(v);
        if (!norm.empty() && std::find(ids.begin(), ids.end(), norm) == ids.end()) {
            ids.push_back(norm);
        }
    };
    push_id(raw_disc);
    if (profile == CheatProfile::InnocentSin) {
        push_id("ULUS10584");
        push_id("ULES01557");
        push_id("ULJM05759");
        push_id("NPJH50329");
    } else if (profile == CheatProfile::EternalPunishment) {
        push_id("NPJH50581");
        push_id("ULJM06081");
    }
    return ids;
}

[[nodiscard]] std::string detect_iso_disc_id(const std::filesystem::path &iso_path) {
    std::error_code ec;
    if (iso_path.empty() || !std::filesystem::is_regular_file(iso_path, ec)) return {};
    std::ifstream in(iso_path, std::ios::binary);
    if (!in) return {};
    // PSP ISO 9660 primary volume descriptor lives at LBA 16 (offset 0x8000); UMD product ID also sits in PVD/UMD header.
    in.seekg(16LL * 2048LL);
    std::array<char, 2048> pvd{};
    if (!in.read(pvd.data(), static_cast<std::streamsize>(pvd.size()))) return {};
    if (pvd[0] != 1 || std::string_view(pvd.data() + 1, 5) != "CD001") return {};
    // Scan first 1 MB in small bounded chunks only for ULUS/ULES/ULJM/NPJH prefix if PVD volume ID is generic.
    const std::string vol(pvd.data() + 40, 32);
    for (const auto prefix : {"ULUS", "ULES", "ULJM", "NPJH"}) {
        const auto pos = vol.find(prefix);
        if (pos != std::string::npos && pos + 9 <= vol.size()) {
            std::string candidate;
            for (std::size_t i = pos; i < vol.size() && candidate.size() < 9; ++i) {
                if (std::isalnum(static_cast<unsigned char>(vol[i]))) candidate.push_back(vol[i]);
            }
            if (candidate.size() == 9) return candidate;
        }
    }
    return {};
}

} // namespace

void CheatEngine::configure(const std::filesystem::path &game_dir, const std::filesystem::path &exe_dir,
    std::string_view disc_id, std::uint32_t data_segment_start) {
    game_dir_ = game_dir;
    exe_dir_ = exe_dir;
    data_segment_start_ = data_segment_start != 0u ? data_segment_start : 0x08BD0000u;

    const std::string detected = !game_dir.empty() ? detect_iso_disc_id(game_dir / "disc.iso") : std::string{};
    const std::string primary = !detected.empty() ? detected : std::string(disc_id);
    const std::string norm = normalize_disc_id(primary);
    disc_id_ = format_hyphen_disc_id(norm);

    if (norm == "ULUS10584" || norm == "ULES01557" || norm == "ULJM05759" || norm == "NPJH50329") {
        profile_ = CheatProfile::InnocentSin;
    } else if (norm == "NPJH50581" || norm == "ULJM06081") {
        profile_ = CheatProfile::EternalPunishment;
    } else {
        const std::string fallback = normalize_disc_id(disc_id);
        if (fallback == "ULUS10584" || fallback == "ULES01557" || fallback == "ULJM05759" || fallback == "NPJH50329") {
            profile_ = CheatProfile::InnocentSin;
        } else if (fallback == "NPJH50581" || fallback == "ULJM06081") {
            profile_ = CheatProfile::EternalPunishment;
        } else {
            profile_ = CheatProfile::Unknown;
        }
    }
    reload_cwcheats();
}

void CheatEngine::reload_cwcheats() {
    std::unordered_set<std::string> prev_enabled;
    std::unordered_set<std::string> prev_disabled;
    for (const auto &c : cwcheats_) {
        if (c.enabled) prev_enabled.insert(c.name);
        else prev_disabled.insert(c.name);
    }

    cwcheats_.clear();
    loaded_files_.clear();
    const auto ids = accepted_ids_for_profile(profile_, disc_id_);

    std::vector<std::filesystem::path> candidates;
    const auto add_search_dir = [&](const std::filesystem::path &base) {
        if (base.empty()) return;
        for (const auto &id : ids) {
            const std::string hyphen = format_hyphen_disc_id(id);
            candidates.push_back(base / "cheats" / (hyphen + ".ini"));
            candidates.push_back(base / "cheats" / (id + ".ini"));
            candidates.push_back(base / "Cheats" / (hyphen + ".ini"));
            candidates.push_back(base / "Cheats" / (id + ".ini"));
        }
        candidates.push_back(base / "cheats" / "cheats.ini");
        candidates.push_back(base / "cheats.ini");
        candidates.push_back(base / "cheat.db");
    };

    add_search_dir(game_dir_);
    add_search_dir(game_dir_ / "ms0" / "PSP");
    if (!game_dir_.empty()) {
        candidates.push_back(game_dir_ / "ms0" / "seplugins" / "cwcheat" / "cheat.db");
        candidates.push_back(game_dir_ / "ms0" / "seplugins" / "cwcheat" / "cheatpops.db");
    }
    add_search_dir(exe_dir_);

    std::unordered_set<std::string> seen_paths;
    std::unordered_set<std::string> seen_names;
    for (const auto &path : candidates) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) continue;
#if defined(__3DS__)
        const std::string key = path.lexically_normal().string();
#else
        const std::string key = std::filesystem::weakly_canonical(path, ec).string();
#endif
        if (!key.empty() && !seen_paths.insert(key).second) continue;

        std::ifstream in(path, std::ios::binary);
        if (!in) continue;
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto parsed = parse_cwcheat_text(text, ids, data_segment_start_);
        if (parsed.empty()) continue;

        loaded_files_.push_back(path.string());
        for (auto &entry : parsed) {
            if (!seen_names.insert(entry.name).second) continue;
            if (prev_enabled.count(entry.name)) entry.enabled = true;
            else if (prev_disabled.count(entry.name)) entry.enabled = false;
            if (entry.has_code_patch) {
                std::cout << "[cheats] Note: '" << entry.name << "' targets read-only MIPS code; "
                          << "AOT host skips .text patches and applies guest RAM writes only.\n";
            }
            cwcheats_.push_back(std::move(entry));
        }
    }
}

bool CheatEngine::builtin_enabled(int index) const noexcept {
    switch (index) {
    case 0: return builtins_.inf_hp;
    case 1: return builtins_.inf_sp;
    case 2: return builtins_.no_encounters;
    case 3: return builtins_.quick_exp;
    case 4: return builtins_.max_money;
    case 5: return builtins_.inf_held_items;
    case 6: return builtins_.max_consumables;
    default: return false;
    }
}

void CheatEngine::set_builtin_enabled(int index, bool enabled) noexcept {
    switch (index) {
    case 0: builtins_.inf_hp = enabled; break;
    case 1: builtins_.inf_sp = enabled; break;
    case 2: builtins_.no_encounters = enabled; break;
    case 3: builtins_.quick_exp = enabled; break;
    case 4: builtins_.max_money = enabled; break;
    case 5: builtins_.inf_held_items = enabled; break;
    case 6: builtins_.max_consumables = enabled; break;
    default: break;
    }
}

void CheatEngine::toggle_builtin(int index) noexcept {
    set_builtin_enabled(index, !builtin_enabled(index));
}

const char *CheatEngine::builtin_label(int index) noexcept {
    switch (index) {
    case 0: return "Infinite HP (Party)";
    case 1: return "Infinite SP (Party)";
    case 2: return "No Random Encounters";
    case 3: return "Quick EXP (8x Battle)";
    case 4: return "Max Money (Yen)";
    case 5: return "Inf Held Items (99)";
    case 6: return "Max Consumables/Cards";
    default: return "";
    }
}

bool CheatEngine::set_cwcheat_enabled(std::string_view name, bool enabled) {
    for (auto &c : cwcheats_) {
        if (c.name == name) {
            c.enabled = enabled;
            return true;
        }
    }
    return false;
}

void CheatEngine::apply_persisted_cwcheats(const std::vector<std::string> &enabled_names,
    const std::vector<std::string> &disabled_names) {
    for (const auto &n : enabled_names) (void)set_cwcheat_enabled(n, true);
    for (const auto &n : disabled_names) (void)set_cwcheat_enabled(n, false);
}

void CheatEngine::disable_all() noexcept {
    builtins_.clear();
    for (auto &c : cwcheats_) c.enabled = false;
    last_boosted_exp_ = 0u;
}

bool CheatEngine::any_enabled() const noexcept {
    if (builtins_.any_enabled()) return true;
    return std::any_of(cwcheats_.begin(), cwcheats_.end(), [](const CwCheatEntry &c) { return c.enabled; });
}

std::vector<CwCheatEntry> CheatEngine::parse_cwcheat_text(std::string_view text,
    const std::vector<std::string> &accepted_disc_ids, std::uint32_t data_segment_start) {
    if (text.size() >= 3u && static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu && static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3u);
    }

    std::vector<CwCheatEntry> result;
    bool section_matches = true;
    CwCheatEntry current{};
    bool has_current = false;
    std::size_t skip_payload_lines = 0u;
    bool await_ptr_ctrl = false;

    const auto flush_current = [&]() {
        if (has_current && !current.name.empty() && !current.lines.empty()) {
            result.push_back(std::move(current));
        }
        current = CwCheatEntry{};
        has_current = false;
        skip_payload_lines = 0u;
        await_ptr_ctrl = false;
    };

    std::size_t pos = 0u;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view raw_line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : (nl + 1u);

        const std::string cleaned = trim_ws(strip_comment(raw_line));
        if (cleaned.empty()) continue;

        if (cleaned.rfind("_S", 0) == 0 && (cleaned.size() == 2u || std::isspace(static_cast<unsigned char>(cleaned[2])))) {
            flush_current();
            const std::string sec_id = normalize_disc_id(trim_ws(std::string_view(cleaned).substr(2u)));
            if (accepted_disc_ids.empty() || sec_id.empty()) {
                section_matches = true;
            } else {
                section_matches = (std::find(accepted_disc_ids.begin(), accepted_disc_ids.end(), sec_id) !=
                                   accepted_disc_ids.end());
            }
            continue;
        }
        if (cleaned.rfind("_G", 0) == 0) {
            continue;
        }
        if (cleaned.rfind("_C", 0) == 0 && cleaned.size() >= 3u &&
            (cleaned[2] == '0' || cleaned[2] == '1' || cleaned[2] == '2')) {
            flush_current();
            if (!section_matches) continue;
            current.default_enabled = (cleaned[2] != '0');
            current.enabled = current.default_enabled;
            current.name = trim_ws(std::string_view(cleaned).substr(3u));
            has_current = !current.name.empty();
            continue;
        }
        if (!section_matches || !has_current) continue;

        if (cleaned.rfind("_L", 0) == 0 && cleaned.size() > 2u && std::isspace(static_cast<unsigned char>(cleaned[2]))) {
            std::string_view rest = std::string_view(cleaned).substr(2u);
            const std::string body = trim_ws(rest);
            const std::size_t sp = body.find_first_of(" \t");
            if (sp == std::string::npos) continue;
            const std::string tok_a = trim_ws(std::string_view(body).substr(0u, sp));
            const std::string tok_b = trim_ws(std::string_view(body).substr(sp + 1u));
            const std::size_t sp2 = tok_b.find_first_of(" \t");
            const std::string tok_b_first = sp2 == std::string::npos ? tok_b : tok_b.substr(0u, sp2);

            std::uint32_t w0 = 0u;
            std::uint32_t w1 = 0u;
            if (!parse_hex_u32(tok_a, w0) || !parse_hex_u32(tok_b_first, w1)) continue;

            if (await_ptr_ctrl) {
                const std::uint32_t ptr_levels = std::clamp<std::uint32_t>(w0 & 0xFFFFu, 1u, 16u);
                await_ptr_ctrl = false;
                skip_payload_lines = (ptr_levels > 1u) ? ((ptr_levels - 1u + 1u) / 2u) : 0u;
            } else if (skip_payload_lines > 0u) {
                --skip_payload_lines;
            } else {
                const std::uint32_t op = (w0 >> 28u) & 0xFu;
                if (op == 0x0u || op == 0x1u || op == 0x2u || op == 0x4u || op == 0x7u || op == 0x8u) {
                    const std::uint32_t target = resolve_psp_addr(w0 & 0x0FFFFFFFu);
                    if (target < data_segment_start) current.has_code_patch = true;
                } else if (op == 0x3u) {
                    const std::uint32_t sub = (w0 >> 20u) & 0xFFu;
                    if (w1 != 0u && resolve_psp_addr(w1 & 0x0FFFFFFFu) < data_segment_start) {
                        current.has_code_patch = true;
                    }
                    if (sub == 0x05u || sub == 0x06u) skip_payload_lines = 1u;
                }
                if (op == 0x4u || op == 0x5u || op == 0x8u) skip_payload_lines = 1u;
                else if (op == 0x6u) await_ptr_ctrl = true;
            }
            current.lines.push_back({w0, w1});
        }
    }
    flush_current();
    return result;
}

bool CheatEngine::execute_cwcheat_lines(const std::vector<CwCheatLine> &lines, psprecomp::GuestMemory &memory,
    std::uint32_t data_segment_start) {
    bool wrote = false;
    for (std::size_t i = 0u; i < lines.size(); ++i) {
        const std::uint32_t w0 = lines[i].addr_word;
        const std::uint32_t w1 = lines[i].val_word;
        const std::uint32_t op = (w0 >> 28u) & 0xFu;
        const std::uint32_t addr = resolve_psp_addr(w0 & 0x0FFFFFFFu);

        switch (op) {
        case 0x0u: { // 8-bit constant write
            if (can_write_data_ram(memory, addr, 1u, data_segment_start)) {
                write_ram8(memory, addr, static_cast<std::uint8_t>(w1 & 0xFFu), data_segment_start);
                wrote = true;
            }
            break;
        }
        case 0x1u: { // 16-bit constant write
            if (can_write_data_ram(memory, addr, 2u, data_segment_start)) {
                write_ram16(memory, addr, static_cast<std::uint16_t>(w1 & 0xFFFFu), data_segment_start);
                wrote = true;
            }
            break;
        }
        case 0x2u: { // 32-bit constant write
            if (can_write_data_ram(memory, addr, 4u, data_segment_start)) {
                write_ram32(memory, addr, w1, data_segment_start);
                wrote = true;
            }
            break;
        }
        case 0x3u: { // Increment / Decrement (301/302 8-bit, 303/304 16-bit, 305/306 32-bit)
            const std::uint32_t sub = (w0 >> 20u) & 0xFFu;
            const std::uint32_t target = resolve_psp_addr(w1 & 0x0FFFFFFFu);
            if (sub == 0x01u || sub == 0x02u) {
                if (can_write_data_ram(memory, target, 1u, data_segment_start)) {
                    const std::uint8_t delta = static_cast<std::uint8_t>(w0 & 0xFFu);
                    const std::uint8_t cur = memory.load8(target);
                    write_ram8(memory, target, sub == 0x01u ? static_cast<std::uint8_t>(cur + delta)
                                                            : static_cast<std::uint8_t>(cur - delta), data_segment_start);
                    wrote = true;
                }
            } else if (sub == 0x03u || sub == 0x04u) {
                if (can_write_data_ram(memory, target, 2u, data_segment_start)) {
                    const std::uint16_t delta = static_cast<std::uint16_t>(w0 & 0xFFFFu);
                    const std::uint16_t cur = read_ram16(memory, target);
                    write_ram16(memory, target, sub == 0x03u ? static_cast<std::uint16_t>(cur + delta)
                                                             : static_cast<std::uint16_t>(cur - delta), data_segment_start);
                    wrote = true;
                }
            } else if ((sub == 0x05u || sub == 0x06u) && (i + 1u) < lines.size()) {
                const std::uint32_t delta = lines[++i].addr_word;
                if (can_write_data_ram(memory, target, 4u, data_segment_start)) {
                    const std::uint32_t cur = read_ram32(memory, target);
                    write_ram32(memory, target, sub == 0x05u ? (cur + delta) : (cur - delta), data_segment_start);
                    wrote = true;
                }
            }
            break;
        }
        case 0x4u: { // 32-bit serial patch: 4aaaaaaa xxxxyyyy + dddddddd iiiiiiii
            if ((i + 1u) >= lines.size()) break;
            const std::uint32_t count = std::min<std::uint32_t>((w1 >> 16u) & 0xFFFFu, 4096u);
            const std::uint32_t step = (w1 & 0xFFFFu) * 4u;
            std::uint32_t value = lines[i + 1u].addr_word;
            const std::uint32_t inc = lines[i + 1u].val_word;
            ++i;
            for (std::uint32_t k = 0u; k < count; ++k) {
                const std::uint32_t dst = addr + k * step;
                if (!can_write_data_ram(memory, dst, 4u, data_segment_start)) break;
                write_ram32(memory, dst, value, data_segment_start);
                value += inc;
                wrote = true;
            }
            break;
        }
        case 0x5u: { // Memory copy: 5sssssss nnnnnnnn + dddddddd 00000000
            if ((i + 1u) >= lines.size()) break;
            const std::uint32_t count = std::min<std::uint32_t>(w1, 65536u);
            const std::uint32_t dst = resolve_psp_addr(lines[i + 1u].addr_word & 0x0FFFFFFFu);
            ++i;
            if (can_access_ram(memory, addr, count) && can_write_data_ram(memory, dst, count, data_segment_start)) {
                for (std::uint32_t k = 0u; k < count; ++k) {
                    memory.store8(dst + k, memory.load8(addr + k));
                }
                if (count > 0u) wrote = true;
            }
            break;
        }
        case 0x6u: { // Pointer write: 6aaaaaaa vvvvvvvv + 000t00nn iiiiiiii ...
            if ((i + 1u) >= lines.size()) break;
            const std::uint32_t ctrl = lines[i + 1u].addr_word;
            const std::uint32_t base_off = lines[i + 1u].val_word;
            const std::uint32_t width = (ctrl >> 16u) & 0xFu; // 0:8bit, 1:16bit, 2:32bit
            const std::uint32_t ptr_levels = std::clamp<std::uint32_t>(ctrl & 0xFFFFu, 1u, 16u);
            const std::size_t extra_lines = (ptr_levels > 1u) ? ((ptr_levels - 1u + 1u) / 2u) : 0u;
            const std::size_t next_i = i + 1u + extra_lines;
            if (next_i >= lines.size()) {
                i = lines.size();
                break;
            }
            if (can_access_ram(memory, addr, 4u)) {
                std::uint32_t ptr = read_ram32(memory, addr);
                bool ok = (psprecomp::GuestMemory::canonical(ptr) >= psprecomp::GuestMemory::kPhysicalBase);
                if (ok && ptr_levels > 1u) {
                    for (std::uint32_t lvl = 1u; lvl < ptr_levels; ++lvl) {
                        const std::size_t line_idx = i + 2u + ((lvl - 1u) / 2u);
                        const std::uint32_t off = ((lvl - 1u) & 1u) == 0u ? lines[line_idx].addr_word : lines[line_idx].val_word;
                        ptr += off;
                        if (!can_access_ram(memory, ptr, 4u)) { ok = false; break; }
                        ptr = read_ram32(memory, ptr);
                        if (psprecomp::GuestMemory::canonical(ptr) < psprecomp::GuestMemory::kPhysicalBase) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (ok) {
                    ptr += base_off;
                    if (width == 0u && can_write_data_ram(memory, ptr, 1u, data_segment_start)) {
                        write_ram8(memory, ptr, static_cast<std::uint8_t>(w1 & 0xFFu), data_segment_start);
                        wrote = true;
                    } else if (width == 1u && can_write_data_ram(memory, ptr, 2u, data_segment_start)) {
                        write_ram16(memory, ptr, static_cast<std::uint16_t>(w1 & 0xFFFFu), data_segment_start);
                        wrote = true;
                    } else if (width >= 2u && can_write_data_ram(memory, ptr, 4u, data_segment_start)) {
                        write_ram32(memory, ptr, w1, data_segment_start);
                        wrote = true;
                    }
                }
            }
            i = next_i;
            break;
        }
        case 0x7u: { // Bitwise boolean write (8/16-bit OR/AND/XOR)
            const std::uint32_t mode = (w1 >> 16u) & 0xFFFFu;
            if ((mode & 1u) == 0u) { // 8-bit
                if (can_write_data_ram(memory, addr, 1u, data_segment_start)) {
                    const std::uint8_t cur = memory.load8(addr);
                    const std::uint8_t mask = static_cast<std::uint8_t>(w1 & 0xFFu);
                    const std::uint8_t next = (mode == 0u) ? (cur | mask) : (mode == 2u ? (cur & mask) : (cur ^ mask));
                    write_ram8(memory, addr, next, data_segment_start);
                    wrote = true;
                }
            } else { // 16-bit
                if (can_write_data_ram(memory, addr, 2u, data_segment_start)) {
                    const std::uint16_t cur = read_ram16(memory, addr);
                    const std::uint16_t mask = static_cast<std::uint16_t>(w1 & 0xFFFFu);
                    const std::uint16_t next = (mode == 1u) ? (cur | mask) : (mode == 3u ? (cur & mask) : (cur ^ mask));
                    write_ram16(memory, addr, next, data_segment_start);
                    wrote = true;
                }
            }
            break;
        }
        case 0x8u: { // Compressed 8/16-bit serial write: 8aaaaaaa xxxxyyyy + t0dddddd 0000iiii
            if ((i + 1u) >= lines.size()) break;
            const std::uint32_t count = std::min<std::uint32_t>((w1 >> 16u) & 0xFFFFu, 4096u);
            const std::uint32_t step = w1 & 0xFFFFu;
            const std::uint32_t d_word = lines[i + 1u].addr_word;
            const std::uint32_t i_word = lines[i + 1u].val_word;
            ++i;
            const bool is_16bit = ((d_word >> 28u) & 0xFu) != 0u;
            std::uint32_t value = d_word & (is_16bit ? 0xFFFFu : 0xFFu);
            const std::uint32_t inc = i_word & (is_16bit ? 0xFFFFu : 0xFFu);
            const std::uint32_t byte_step = is_16bit ? (step * 2u) : step;
            for (std::uint32_t k = 0u; k < count; ++k) {
                const std::uint32_t dst = addr + k * byte_step;
                if (is_16bit) {
                    if (!can_write_data_ram(memory, dst, 2u, data_segment_start)) break;
                    write_ram16(memory, dst, static_cast<std::uint16_t>(value & 0xFFFFu), data_segment_start);
                } else {
                    if (!can_write_data_ram(memory, dst, 1u, data_segment_start)) break;
                    write_ram8(memory, dst, static_cast<std::uint8_t>(value & 0xFFu), data_segment_start);
                }
                value += inc;
                wrote = true;
            }
            break;
        }
        case 0xCu: { // 32-bit equal code stopper
            if (!can_access_ram(memory, addr, 4u) || read_ram32(memory, addr) != w1) {
                return wrote;
            }
            break;
        }
        case 0xDu: { // Conditional skip: Daaaaaaa nnttvvvv
            const std::uint32_t skip = std::max<std::uint32_t>(1u, (w1 >> 24u) & 0xFFu);
            const std::uint32_t cmp_type = (w1 >> 20u) & 0xFu;
            const std::uint32_t expected = w1 & 0xFFFFu;
            bool cond = false;
            if ((cmp_type & 0x4u) != 0u) { // 8-bit comparison
                if (can_access_ram(memory, addr, 1u)) {
                    const std::uint8_t cur = memory.load8(addr);
                    const std::uint8_t exp8 = static_cast<std::uint8_t>(expected & 0xFFu);
                    switch (cmp_type & 3u) {
                    case 0u: cond = (cur == exp8); break;
                    case 1u: cond = (cur != exp8); break;
                    case 2u: cond = (cur < exp8); break;
                    case 3u: cond = (cur > exp8); break;
                    }
                }
            } else { // 16-bit comparison
                if (can_access_ram(memory, addr, 2u)) {
                    const std::uint16_t cur = read_ram16(memory, addr);
                    const std::uint16_t exp16 = static_cast<std::uint16_t>(expected);
                    switch (cmp_type & 3u) {
                    case 0u: cond = (cur == exp16); break;
                    case 1u: cond = (cur != exp16); break;
                    case 2u: cond = (cur < exp16); break;
                    case 3u: cond = (cur > exp16); break;
                    }
                }
            }
            if (!cond) i = std::min<std::size_t>(lines.size(), i + skip);
            break;
        }
        case 0xEu: { // Multi-line test: Ennvvvvv taaaaaaa
            const std::uint32_t skip = std::max<std::uint32_t>(1u, (w0 >> 20u) & 0xFFu);
            const std::uint32_t expected = w0 & 0xFFFFu;
            const std::uint32_t cmp_type = (w1 >> 28u) & 0xFu;
            const std::uint32_t target = resolve_psp_addr(w1 & 0x0FFFFFFFu);
            bool cond = false;
            if (can_access_ram(memory, target, 2u)) {
                const std::uint16_t cur = read_ram16(memory, target);
                const std::uint16_t exp16 = static_cast<std::uint16_t>(expected);
                switch (cmp_type & 3u) {
                case 0u: cond = (cur == exp16); break;
                case 1u: cond = (cur != exp16); break;
                case 2u: cond = (cur < exp16); break;
                case 3u: cond = (cur > exp16); break;
                }
            }
            if (!cond) i = std::min<std::size_t>(lines.size(), i + skip);
            break;
        }
        default:
            break;
        }
    }
    return wrote;
}

void CheatEngine::apply(psprecomp::GuestMemory &memory) {
    if (!any_enabled()) {
        last_boosted_exp_ = 0u;
        return;
    }

    if (profile_ == CheatProfile::InnocentSin) {
        apply_p2is_builtins(memory);
    } else if (profile_ == CheatProfile::EternalPunishment) {
        apply_p2ep_builtins(memory);
    }

    for (const auto &entry : cwcheats_) {
        if (entry.enabled && !entry.lines.empty()) {
            execute_cwcheat_lines(entry.lines, memory, data_segment_start_);
        }
    }
}

void CheatEngine::apply_p2is_builtins(psprecomp::GuestMemory &memory) {
    if (builtins_.inf_hp || builtins_.inf_sp) {
        for (std::uint32_t slot = 0u; slot < kIsPartySlots; ++slot) {
            const std::uint32_t base = kIsPartyBase + slot * kIsPartyStride;
            if (!can_access_ram(memory, base, 28u)) break;
            const std::uint32_t flags = read_ram32(memory, base);
            if ((flags & 17u) == 0u) continue;
            if (builtins_.inf_hp) {
                const std::uint16_t max_hp = read_ram16(memory, base + 18u);
                if (max_hp > 0u && max_hp <= 999u) {
                    write_ram16(memory, base + 16u, max_hp, data_segment_start_);
                }
            }
            if (builtins_.inf_sp) {
                const std::uint16_t max_sp = read_ram16(memory, base + 22u);
                if (max_sp > 0u && max_sp <= 999u) {
                    write_ram16(memory, base + 20u, max_sp, data_segment_start_);
                }
            }
        }
    }

    if (builtins_.no_encounters) {
        write_ram32(memory, kIsEncounterGaugeAddr, 0u, data_segment_start_);
    }

    if (builtins_.quick_exp) {
        if (can_write_data_ram(memory, kIsBattleExpPoolAddr, 4u, data_segment_start_)) {
            const std::uint32_t cur_exp = read_ram32(memory, kIsBattleExpPoolAddr);
            if (cur_exp == 0u) {
                last_boosted_exp_ = 0u;
            } else if (cur_exp != last_boosted_exp_ && cur_exp < kMaxExpBatch) {
                const std::uint32_t boosted = std::min<std::uint32_t>(cur_exp * kExpMultiplier, kMaxExpBatch);
                write_ram32(memory, kIsBattleExpPoolAddr, boosted, data_segment_start_);
                last_boosted_exp_ = boosted;
            }
        }
    } else {
        last_boosted_exp_ = 0u;
    }

    if (builtins_.max_money) {
        write_ram32(memory, kIsMoneyAddr, kMaxMoneyValue, data_segment_start_);
    }

    if (builtins_.inf_held_items && can_write_data_ram(memory, kIsItemStart, kIsItemEnd - kIsItemStart, data_segment_start_)) {
        for (std::uint32_t a = kIsItemStart; a < kIsItemEnd; ++a) {
            const std::uint8_t qty = memory.load8(a);
            if (qty > 0u && qty < 99u) memory.store8(a, 99u);
        }
    }

    if (builtins_.max_consumables &&
        can_write_data_ram(memory, kIsConsumableStart, kIsConsumableEnd - kIsConsumableStart, data_segment_start_)) {
        for (std::uint32_t a = kIsConsumableStart; a < kIsConsumableEnd; ++a) {
            if (memory.load8(a) < 99u) memory.store8(a, 99u);
        }
    }
}

void CheatEngine::apply_p2ep_builtins(psprecomp::GuestMemory &memory) {
    if (builtins_.inf_hp || builtins_.inf_sp) {
        for (std::uint32_t slot = 0u; slot < kEpPartySlots; ++slot) {
            const std::uint32_t base = kEpPartyBase + slot * kEpPartyStride;
            if (!can_access_ram(memory, base, 28u)) break;
            const std::uint32_t flags = read_ram32(memory, base);
            if ((flags & 17u) == 0u) continue;
            if (builtins_.inf_hp) {
                const std::uint16_t max_hp = read_ram16(memory, base + 18u);
                if (max_hp > 0u && max_hp <= 999u) {
                    write_ram16(memory, base + 16u, max_hp, data_segment_start_);
                }
            }
            if (builtins_.inf_sp) {
                const std::uint16_t max_sp = read_ram16(memory, base + 22u);
                if (max_sp > 0u && max_sp <= 999u) {
                    write_ram16(memory, base + 20u, max_sp, data_segment_start_);
                }
            }
        }
        // Keep active in-battle party HP/SP topped up as well.
        for (std::uint32_t slot = 0u; slot < kEpBattleSlots; ++slot) {
            const std::uint32_t base = kEpBattleBase + slot * kEpBattleStride;
            if (!can_access_ram(memory, base, 24u)) break;
            const std::uint16_t max_hp = read_ram16(memory, base + 18u);
            const std::uint16_t max_sp = read_ram16(memory, base + 22u);
            if (builtins_.inf_hp && max_hp > 0u && max_hp <= 999u) {
                const std::uint16_t cur_hp = read_ram16(memory, base + 16u);
                if (cur_hp < max_hp) write_ram16(memory, base + 16u, max_hp, data_segment_start_);
            }
            if (builtins_.inf_sp && max_sp > 0u && max_sp <= 999u) {
                const std::uint16_t cur_sp = read_ram16(memory, base + 20u);
                if (cur_sp < max_sp) write_ram16(memory, base + 20u, max_sp, data_segment_start_);
            }
        }
    }

    if (builtins_.no_encounters) {
        write_ram32(memory, kEpEncounterGaugeAddr, 0u, data_segment_start_);
    }

    if (builtins_.quick_exp) {
        if (can_write_data_ram(memory, kEpBattleExpPoolAddr, 4u, data_segment_start_)) {
            const std::uint32_t cur_exp = read_ram32(memory, kEpBattleExpPoolAddr);
            if (cur_exp == 0u) {
                last_boosted_exp_ = 0u;
            } else if (cur_exp != last_boosted_exp_ && cur_exp < kMaxExpBatch) {
                const std::uint32_t boosted = std::min<std::uint32_t>(cur_exp * kExpMultiplier, kMaxExpBatch);
                write_ram32(memory, kEpBattleExpPoolAddr, boosted, data_segment_start_);
                last_boosted_exp_ = boosted;
            }
        }
    } else {
        last_boosted_exp_ = 0u;
    }

    if (builtins_.max_money) {
        write_ram32(memory, kEpMoneyAddr, kMaxMoneyValue, data_segment_start_);
    }

    if (builtins_.inf_held_items) {
        if (can_write_data_ram(memory, kEpItemStart, kEpItemEnd - kEpItemStart, data_segment_start_)) {
            for (std::uint32_t a = kEpItemStart; a < kEpItemEnd; ++a) {
                const std::uint8_t qty = memory.load8(a);
                if (qty > 0u && qty < 99u) memory.store8(a, 99u);
            }
        }
        if (can_write_data_ram(memory, kEpTarotAddr, kEpTarotCount * 2u, data_segment_start_)) {
            for (std::uint32_t i = 0u; i < kEpTarotCount; ++i) {
                const std::uint16_t qty = read_ram16(memory, kEpTarotAddr + i * 2u);
                if (qty > 0u && qty < 999u) write_ram16(memory, kEpTarotAddr + i * 2u, 999u, data_segment_start_);
            }
        }
        if (can_write_data_ram(memory, kEpIncenseAddr, kEpSkillCardEnd - kEpIncenseAddr, data_segment_start_)) {
            for (std::uint32_t a = kEpIncenseAddr; a < kEpSkillCardEnd; ++a) {
                const std::uint8_t qty = memory.load8(a);
                if (qty > 0u && qty < 99u) memory.store8(a, 99u);
            }
        }
    }

    if (builtins_.max_consumables) {
        if (can_write_data_ram(memory, kEpTarotAddr, kEpTarotCount * 2u, data_segment_start_)) {
            for (std::uint32_t i = 0u; i < kEpTarotCount; ++i) {
                if (read_ram16(memory, kEpTarotAddr + i * 2u) < 999u) {
                    write_ram16(memory, kEpTarotAddr + i * 2u, 999u, data_segment_start_);
                }
            }
        }
        if (can_write_data_ram(memory, kEpIncenseAddr, kEpIncenseEnd - kEpIncenseAddr, data_segment_start_)) {
            for (std::uint32_t a = kEpIncenseAddr; a < kEpIncenseEnd; ++a) {
                if (memory.load8(a) < 99u) memory.store8(a, 99u);
            }
        }
        if (can_write_data_ram(memory, kEpSkillCardAddr, kEpSkillCardEnd - kEpSkillCardAddr, data_segment_start_)) {
            for (std::uint32_t a = kEpSkillCardAddr; a < kEpSkillCardEnd; ++a) {
                if (memory.load8(a) < 99u) memory.store8(a, 99u);
            }
        }
    }
}

} // namespace p2_psp
