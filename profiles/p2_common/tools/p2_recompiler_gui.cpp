#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>

#include "p2_iso.hpp"
#include "psprecomp/sha256.hpp"
#include "save_data/param_sfo.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kWinW = 920;
constexpr int kWinH = 760;

// Persona 2 dark obsidian + crimson + gold theme palette
constexpr COLORREF kColBg = RGB(18, 18, 25);
constexpr COLORREF kColCard = RGB(28, 28, 39);
constexpr COLORREF kColInputBg = RGB(21, 21, 30);
constexpr COLORREF kColLogBg = RGB(14, 14, 20);
constexpr COLORREF kColBorder = RGB(56, 56, 76);
constexpr COLORREF kColCrimson = RGB(196, 30, 58);
constexpr COLORREF kColCrimsonHover = RGB(222, 46, 76);
constexpr COLORREF kColCrimsonPress = RGB(154, 22, 44);
constexpr COLORREF kColSecBtn = RGB(44, 44, 62);
constexpr COLORREF kColSecBtnHover = RGB(60, 60, 82);
constexpr COLORREF kColGold = RGB(229, 181, 79);
constexpr COLORREF kColText = RGB(240, 240, 246);
constexpr COLORREF kColMuted = RGB(164, 166, 186);
constexpr COLORREF kColGreen = RGB(74, 222, 128);
constexpr COLORREF kColRed = RGB(248, 113, 113);

enum ControlId : int {
    kIdRadioP2Is = 1001,
    kIdRadioP2Ep = 1002,
    kIdEditDump = 1003,
    kIdBtnBrowseDump = 1004,
    kIdLblIsoInfo = 1005,
    kIdEditDecrypt = 1006,
    kIdBtnBrowseDecrypt = 1007,
    kIdEditSdl = 1008,
    kIdBtnBrowseSdl = 1009,
    kIdComboOpt = 1010,
    kIdComboJobs = 1011,
    kIdChkForceRegen = 1012,
    kIdChkCleanCfg = 1013,
    kIdChkSmoke = 1014,
    kIdLblTools = 1015,
    kIdBtnBuild = 1016,
    kIdBtnCancel = 1017,
    kIdBtnLaunch = 1018,
    kIdBtnOpenOut = 1019,
    kIdBtnToolsHelp = 1020,
    kIdProgress = 1021,
    kIdLblStage = 1022,
    kIdEditLog = 1023,
    kIdBtnImportSaves = 1024,
    kIdBtnOptionalMods = 1025,
};

constexpr UINT kMsgAppendLog = WM_APP + 1;
constexpr UINT kMsgProgress = WM_APP + 2;
constexpr UINT kMsgBuildFinished = WM_APP + 3;

struct IsoMetadata {
    bool valid{false};
    bool is_elf{false};
    bool encrypted_eboot{false};
    std::string disc_id;
    std::string title;
    std::string suggested_profile;
    std::string message;
};

struct ToolchainInfo {
    fs::path exe_dir;
    fs::path source_root;
    fs::path cmake_exe;
    fs::path ninja_exe;
    fs::path gxx_exe;
    fs::path ccache_exe;
    fs::path pspdecrypt_exe;
    fs::path sdl3_prefix;
    fs::path ucrt64_prefix;
    fs::path ffmpeg_prefix;
    bool has_ffmpeg{false};
};

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        needed = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (needed <= 0) return {};
        std::wstring out(static_cast<std::size_t>(needed), L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
        return out;
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

fs::path current_exe_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0) return fs::current_path();
    return fs::path(buf).parent_path();
}

std::wstring get_env_w(const wchar_t *name) {
    const DWORD len = GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) return {};
    std::wstring out(len, L'\0');
    GetEnvironmentVariableW(name, out.data(), len);
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

bool is_file_ok(const fs::path &p) {
    std::error_code ec;
    return !p.empty() && fs::is_regular_file(p, ec);
}

bool is_dir_ok(const fs::path &p) {
    std::error_code ec;
    return !p.empty() && fs::is_directory(p, ec);
}

fs::path find_in_candidates(const std::vector<fs::path> &candidates, const wchar_t *exe_name = nullptr) {
    for (const auto &c : candidates) {
        if (is_file_ok(c)) return c;
    }
    if (exe_name != nullptr) {
        wchar_t found[MAX_PATH * 4]{};
        if (SearchPathW(nullptr, exe_name, nullptr, static_cast<DWORD>(std::size(found)), found, nullptr) > 0) {
            return fs::path(found);
        }
    }
    return {};
}

std::string read_le_str(const std::vector<std::uint8_t> &buf, std::size_t off, std::size_t len) {
    if (off >= buf.size()) return {};
    const std::size_t end = std::min(buf.size(), off + len);
    std::string s(reinterpret_cast<const char *>(buf.data() + off), end - off);
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

std::uint16_t read_u16(const std::vector<std::uint8_t> &b, std::size_t o) {
    return static_cast<std::uint16_t>(b[o]) | (static_cast<std::uint16_t>(b[o + 1]) << 8u);
}

std::uint32_t read_u32(const std::vector<std::uint8_t> &b, std::size_t o) {
    return static_cast<std::uint32_t>(b[o]) | (static_cast<std::uint32_t>(b[o + 1]) << 8u) |
           (static_cast<std::uint32_t>(b[o + 2]) << 16u) | (static_cast<std::uint32_t>(b[o + 3]) << 24u);
}

bool parse_param_sfo(const std::vector<std::uint8_t> &data, std::string &disc_id, std::string &title) {
    if (data.size() < 20u || data[0] != 0x00 || data[1] != 'P' || data[2] != 'S' || data[3] != 'F') return false;
    const std::uint32_t key_table = read_u32(data, 8);
    const std::uint32_t data_table = read_u32(data, 12);
    const std::uint32_t count = read_u32(data, 16);
    if (20ull + static_cast<std::uint64_t>(count) * 16ull > data.size()) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t e = 20u + static_cast<std::size_t>(i) * 16u;
        const std::uint16_t k_off = read_u16(data, e);
        const std::uint32_t used_len = read_u32(data, e + 4);
        const std::uint32_t v_off = read_u32(data, e + 12);
        const std::size_t k_start = static_cast<std::size_t>(key_table) + k_off;
        if (k_start >= data.size()) continue;
        std::size_t k_end = k_start;
        while (k_end < data.size() && data[k_end] != 0) ++k_end;
        const std::string key(reinterpret_cast<const char *>(data.data() + k_start), k_end - k_start);
        const std::size_t v_start = static_cast<std::size_t>(data_table) + v_off;
        if (key == "DISC_ID") disc_id = read_le_str(data, v_start, used_len);
        if (key == "TITLE") title = read_le_str(data, v_start, used_len);
    }
    return !disc_id.empty() || !title.empty();
}

std::string normalize_id(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '-' || c == ' ') continue;
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string_view profile_for_disc_id(std::string_view id) {
    const std::string norm = normalize_id(id);
    if (norm == "ULUS10584" || norm == "ULES01557" || norm == "NPJH50329" || norm == "ULJM05759") return "p2is";
    if (norm == "NPJH50581" || norm == "ULJM06081") return "p2ep";
    return {};
}

struct SaveImportResult {
    unsigned copied{};
    unsigned existing{};
};

SaveImportResult import_psp_saves(fs::path source, const fs::path &destination, std::string_view profile) {
    if (fs::is_directory(source / "PSP" / "SAVEDATA")) source /= fs::path("PSP") / "SAVEDATA";
    else if (fs::is_directory(source / "SAVEDATA")) source /= "SAVEDATA";
    const char *data_name = profile == "p2is" ? "P2PTUMI.SAV" : "P2PBATU.SAV";
    std::vector<fs::path> folders;
    if (fs::is_regular_file(source / "PARAM.SFO")) folders.push_back(source);
    else for (const auto &entry : fs::directory_iterator(source)) folders.push_back(entry.path());
    fs::create_directories(destination);
    SaveImportResult result;
    for (const auto &folder : folders) {
        const auto name = wide_to_utf8(folder.filename().wstring());
        if (name.size() < 9 || profile_for_disc_id(name.substr(0, 9)) != profile ||
            name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos ||
            !fs::is_directory(folder) || fs::is_symlink(folder)) continue;
        const auto metadata = folder / "PARAM.SFO";
        const auto data = folder / data_name;
        if (!fs::is_regular_file(metadata) || fs::is_symlink(metadata) || fs::file_size(metadata) > 65536 ||
            !fs::is_regular_file(data) || fs::is_symlink(data)) continue;
        std::ifstream input(metadata, std::ios::binary);
        const std::vector<std::uint8_t> bytes(std::istreambuf_iterator<char>(input), {});
        const auto sfo = mhp3rd::savedata::ParamSfo::parse(bytes);
        if (!sfo || sfo->string("SAVEDATA_DIRECTORY").value_or(name) != name) continue;
        const auto target = destination / folder.filename();
        if (fs::exists(target) || fs::is_symlink(target)) {
            ++result.existing;
            continue;
        }
        const auto staged = destination / (".p2-import-" + std::to_string(GetCurrentProcessId()) + "-" + name);
        if (!fs::create_directory(staged)) throw std::runtime_error("Could not create a staging folder for " + name);
        try {
            for (const auto &entry : fs::directory_iterator(folder)) {
                if (entry.is_regular_file() && !entry.is_symlink() && entry.path().filename() != ".p2_meta.txt")
                    fs::copy_file(entry.path(), staged / entry.path().filename());
            }
            fs::rename(staged, target);
        } catch (...) {
            std::error_code error;
            fs::remove_all(staged, error);
            throw;
        }
        ++result.copied;
    }
    return result;
}

IsoMetadata inspect_dump_file(const fs::path &dump_path) {
    IsoMetadata meta;
    if (!is_file_ok(dump_path)) {
        meta.message = "File not found.";
        return meta;
    }

    std::ifstream head_in(dump_path, std::ios::binary);
    std::uint8_t magic[4]{};
    head_in.read(reinterpret_cast<char *>(magic), 4);
    if (head_in.gcount() == 4 && magic[0] == 0x7Fu && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
        meta.valid = true;
        meta.is_elf = true;
        meta.encrypted_eboot = false;
        meta.title = "Plaintext EBOOT.ELF";
        meta.message = "Valid ELF32 binary (no ISO extraction or pspdecrypt needed).";
        return meta;
    }

    try {
        p2_psp::IsoImage iso(dump_path);
        const auto sfo_entry = iso.find("PSP_GAME/PARAM.SFO");
        if (sfo_entry && !sfo_entry->directory && sfo_entry->size > 0 && sfo_entry->size < 1024u * 1024u) {
            std::vector<std::uint8_t> sfo(sfo_entry->size);
            iso.read(static_cast<std::uint64_t>(sfo_entry->lba) * p2_psp::IsoImage::kSectorSize, sfo);
            parse_param_sfo(sfo, meta.disc_id, meta.title);
        }

        const auto eboot_entry = iso.find("PSP_GAME/SYSDIR/EBOOT.BIN");
        if (!eboot_entry || eboot_entry->directory || eboot_entry->size < 16u) {
            meta.message = "ISO loaded, but /PSP_GAME/SYSDIR/EBOOT.BIN is missing.";
            return meta;
        }
        std::uint8_t eb_hdr[4]{};
        iso.read(static_cast<std::uint64_t>(eboot_entry->lba) * p2_psp::IsoImage::kSectorSize, eb_hdr);
        meta.encrypted_eboot = !(eb_hdr[0] == 0x7Fu && eb_hdr[1] == 'E' && eb_hdr[2] == 'L' && eb_hdr[3] == 'F');
        meta.suggested_profile = profile_for_disc_id(meta.disc_id);
        meta.valid = !meta.suggested_profile.empty();

        std::ostringstream oss;
        oss << "Detected: " << (meta.disc_id.empty() ? "UNKNOWN" : meta.disc_id);
        if (!meta.title.empty()) oss << "  |  " << meta.title;
        if (!meta.valid) oss << "  [Unsupported disc ID]";
        oss << (meta.encrypted_eboot ? "  [EBOOT.BIN encrypted: ~PSP]" : "  [EBOOT.BIN plaintext ELF]");
        meta.message = oss.str();
    } catch (const std::exception &ex) {
        meta.message = std::string("Invalid ISO/ELF: ") + ex.what();
    }
    return meta;
}

fs::path find_source_root(const fs::path &exe_dir) {
    const fs::path user_profile = fs::path(get_env_w(L"USERPROFILE"));
    const fs::path direct[] = {
        exe_dir / "source",
        exe_dir,
        exe_dir / "Persona2-PSP-Recomp",
        exe_dir / "Persona2-PSP-Recomp-GitHub",
        user_profile / "Desktop" / "Persona2-PSP-Recomp",
        user_profile / "Desktop" / "Persona2-PSP-Recomp-GitHub",
    };
    for (const auto &d : direct) {
        if (!d.empty() && is_file_ok(d / "CMakeLists.txt") && is_dir_ok(d / "profiles" / "p2_common")) {
            return d;
        }
    }
    fs::path probe = exe_dir;
    for (int depth = 0; depth < 5; ++depth) {
        if (is_file_ok(probe / "CMakeLists.txt") && is_dir_ok(probe / "profiles" / "p2_common")) {
            return probe;
        }
        if (!probe.has_parent_path() || probe.parent_path() == probe) break;
        probe = probe.parent_path();
    }
    return {};
}

std::wstring to_cmake_slashes(const std::wstring &s) {
    std::wstring out = s;
    std::replace(out.begin(), out.end(), L'\\', L'/');
    return out;
}

// Portable dependency folders (e.g. "SDL3", "SDL3-3.x", "ffmpeg-...-win64-gpl-shared") placed next to the
// launcher or in its parent folder. Also looks one level inside for MinGW devel archives (x86_64-w64-mingw32).
std::vector<fs::path> portable_dep_dirs(const fs::path &exe_dir, std::wstring_view prefix) {
    std::vector<fs::path> out;
    auto starts_with_ci = [&](const std::wstring &name) {
        if (name.size() < prefix.size()) return false;
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            if (std::towlower(name[i]) != std::towlower(prefix[i])) return false;
        }
        return true;
    };
    for (const fs::path &root : {exe_dir, exe_dir.parent_path()}) {
        if (!is_dir_ok(root)) continue;
        std::error_code ec;
        for (const auto &entry : fs::directory_iterator(root, ec)) {
            std::error_code ec2;
            if (!entry.is_directory(ec2) || !starts_with_ci(entry.path().filename().wstring())) continue;
            out.push_back(entry.path());
            out.push_back(entry.path() / "x86_64-w64-mingw32");
        }
    }
    return out;
}

bool is_ffmpeg_dir(const fs::path &p) {
    return is_file_ok(p / "include" / "libavcodec" / "avcodec.h") &&
           (is_file_ok(p / "lib" / "libavcodec.dll.a") || is_file_ok(p / "lib" / "avcodec.lib"));
}

ToolchainInfo discover_toolchain(const fs::path &explicit_sdl = {}, const fs::path &explicit_decrypt = {}) {
    ToolchainInfo info;
    info.exe_dir = current_exe_dir();
    info.source_root = find_source_root(info.exe_dir);

    const fs::path user_profile = fs::path(get_env_w(L"USERPROFILE"));
    const fs::path scoop = user_profile / "scoop" / "shims";
    // Also accept an MSYS2 installed next to the launcher (or in its parent folder), not only C:\msys64.
    fs::path msys_ucrt = fs::path("C:\\msys64\\ucrt64");
    for (const fs::path &root : {info.exe_dir / "msys64", info.exe_dir.parent_path() / "msys64"}) {
        if (is_file_ok(root / "ucrt64" / "bin" / "g++.exe")) {
            msys_ucrt = root / "ucrt64";
            break;
        }
    }
    const fs::path ucrt_bin = msys_ucrt / "bin";
    const fs::path prog_cmake = fs::path("C:\\Program Files\\CMake\\bin");

    info.cmake_exe = find_in_candidates({scoop / "cmake.exe", ucrt_bin / "cmake.exe", prog_cmake / "cmake.exe"}, L"cmake.exe");
    info.ninja_exe = find_in_candidates({scoop / "ninja.exe", ucrt_bin / "ninja.exe"}, L"ninja.exe");
    info.gxx_exe = find_in_candidates({ucrt_bin / "g++.exe"}, L"g++.exe");
    info.ccache_exe = find_in_candidates({scoop / "ccache.exe", ucrt_bin / "ccache.exe"}, L"ccache.exe");

    std::vector<fs::path> dec_cands;
    if (!explicit_decrypt.empty()) dec_cands.push_back(explicit_decrypt);
    dec_cands.push_back(info.exe_dir / "tools" / "pspdecrypt.exe");
    dec_cands.push_back(info.exe_dir / "pspdecrypt.exe");
    if (!info.source_root.empty()) {
        dec_cands.push_back(info.source_root.parent_path() / "deps" / "pspdecrypt" / "pspdecrypt.exe");
    }
    if (!user_profile.empty()) {
        dec_cands.push_back(user_profile / "Projects" / "deps" / "pspdecrypt" / "pspdecrypt.exe");
    }
    info.pspdecrypt_exe = find_in_candidates(dec_cands, L"pspdecrypt.exe");

    if (is_dir_ok(msys_ucrt)) {
        info.ucrt64_prefix = msys_ucrt;
    }
    std::vector<fs::path> ffmpeg_cands;
    if (!info.ucrt64_prefix.empty()) ffmpeg_cands.push_back(info.ucrt64_prefix);
    if (!info.gxx_exe.empty()) ffmpeg_cands.push_back(info.gxx_exe.parent_path().parent_path());
    for (const auto &c : portable_dep_dirs(info.exe_dir, L"ffmpeg")) ffmpeg_cands.push_back(c);
    for (const auto &c : ffmpeg_cands) {
        if (is_ffmpeg_dir(c)) {
            info.ffmpeg_prefix = c;
            info.has_ffmpeg = true;
            break;
        }
    }

    auto is_sdl_dir = [](const fs::path &p) {
        return is_file_ok(p / "cmake" / "SDL3Config.cmake") ||
               is_file_ok(p / "lib" / "cmake" / "SDL3" / "SDL3Config.cmake") ||
               is_file_ok(p / "include" / "SDL3" / "SDL.h");
    };
    if (!explicit_sdl.empty() && is_sdl_dir(explicit_sdl)) {
        info.sdl3_prefix = explicit_sdl;
    } else {
        std::vector<fs::path> sdl_cands;
        const fs::path deps_dir = user_profile / "Projects" / "deps";
        if (is_dir_ok(deps_dir)) {
            std::error_code ec;
            for (const auto &entry : fs::directory_iterator(deps_dir, ec)) {
                const std::string name = entry.path().filename().string();
                if (name.rfind("SDL3", 0) == 0 && entry.is_directory()) sdl_cands.push_back(entry.path());
            }
        }
        for (const auto &c : portable_dep_dirs(info.exe_dir, L"SDL3")) sdl_cands.push_back(c);
        if (!info.ucrt64_prefix.empty()) sdl_cands.push_back(info.ucrt64_prefix);
        for (const auto &c : sdl_cands) {
            if (is_sdl_dir(c)) {
                info.sdl3_prefix = c;
                break;
            }
        }
    }
    return info;
}

std::string sha256_file_hex(const fs::path &p) {
    try {
        return psprecomp::sha256_file(p);
    } catch (...) {
        return {};
    }
}

std::wstring build_child_path_env(const ToolchainInfo &tc) {
    std::wstring path_val;
    auto append_dir = [&](const fs::path &d) {
        if (is_dir_ok(d)) {
            if (!path_val.empty()) path_val += L";";
            path_val += d.wstring();
        }
    };
    if (!tc.gxx_exe.empty()) append_dir(tc.gxx_exe.parent_path());
    if (!tc.cmake_exe.empty()) append_dir(tc.cmake_exe.parent_path());
    if (!tc.ninja_exe.empty()) append_dir(tc.ninja_exe.parent_path());
    if (!tc.ccache_exe.empty()) append_dir(tc.ccache_exe.parent_path());
    if (!tc.pspdecrypt_exe.empty()) append_dir(tc.pspdecrypt_exe.parent_path());
    append_dir(tc.exe_dir / "tools");
    if (!tc.ucrt64_prefix.empty()) append_dir(tc.ucrt64_prefix / "bin");
    if (!tc.ffmpeg_prefix.empty()) append_dir(tc.ffmpeg_prefix / "bin");
    if (!tc.sdl3_prefix.empty()) append_dir(tc.sdl3_prefix / "bin");
    const std::wstring cur = get_env_w(L"PATH");
    if (!cur.empty()) {
        if (!path_val.empty()) path_val += L";";
        path_val += cur;
    }
    return path_val;
}

struct AppState {
    HWND hwnd{};
    HFONT font_ui{};
    HFONT font_title{};
    HFONT font_sub{};
    HFONT font_mono{};
    HBRUSH br_bg{};
    HBRUSH br_card{};
    HBRUSH br_input{};
    HBRUSH br_log{};

    HWND r_p2is{};
    HWND r_p2ep{};
    HWND e_dump{};
    HWND b_dump{};
    HWND l_iso_info{};
    HWND e_decrypt{};
    HWND b_decrypt{};
    HWND e_sdl{};
    HWND b_sdl{};
    HWND c_opt{};
    HWND c_jobs{};
    HWND k_regen{};
    HWND k_clean{};
    HWND k_smoke{};
    HWND l_tools{};
    HWND b_build{};
    HWND b_cancel{};
    HWND b_launch{};
    HWND b_open_out{};
    HWND b_tools_help{};
    HWND b_import_saves{};
    HWND p_bar{};
    HWND l_stage{};
    HWND e_log{};

    std::atomic<bool> building{false};
    std::atomic<bool> cancel_requested{false};
    std::atomic<bool> last_build_ok{false};
    HANDLE active_job{nullptr};
    std::thread worker;
    ToolchainInfo tc;
    IsoMetadata last_iso;
    int hovered_btn_id{0};
};

AppState g_app;

void post_log(const std::string &line) {
    if (g_app.hwnd == nullptr) {
        std::cout << line << "\n";
        std::cout.flush();
        return;
    }
    auto *copy = new std::string(line);
    if (!PostMessageW(g_app.hwnd, kMsgAppendLog, 0, reinterpret_cast<LPARAM>(copy))) {
        delete copy;
    }
}

void post_progress(int pct, const std::string &stage) {
    if (g_app.hwnd == nullptr) {
        std::cout << "[" << pct << "%] " << stage << "\n";
        std::cout.flush();
        return;
    }
    auto *copy = new std::string(stage);
    if (!PostMessageW(g_app.hwnd, kMsgProgress, static_cast<WPARAM>(pct), reinterpret_cast<LPARAM>(copy))) {
        delete copy;
    }
}

std::wstring get_window_text_w(HWND h) {
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring buf(static_cast<std::size_t>(len + 1), L'\0');
    GetWindowTextW(h, buf.data(), len + 1);
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return buf;
}

std::string selected_profile() {
    return (SendMessageW(g_app.r_p2ep, BM_GETCHECK, 0, 0) == BST_CHECKED) ? "p2ep" : "p2is";
}

fs::path built_game_exe_path(const ToolchainInfo &tc, const std::string &prof) {
    if (tc.source_root.empty()) return {};
    return tc.source_root / "out" / (prof + "-win") / "bin" / (prof + ".exe");
}

void refresh_ui_state() {
    const fs::path dump_p = fs::path(get_window_text_w(g_app.e_dump));
    const fs::path dec_p = fs::path(get_window_text_w(g_app.e_decrypt));
    const fs::path sdl_p = fs::path(get_window_text_w(g_app.e_sdl));
    g_app.tc = discover_toolchain(sdl_p, dec_p);
    if (!dec_p.empty() && !is_file_ok(g_app.tc.pspdecrypt_exe) && is_file_ok(dec_p)) {
        g_app.tc.pspdecrypt_exe = dec_p;
    }
    if (get_window_text_w(g_app.e_decrypt).empty() && !g_app.tc.pspdecrypt_exe.empty()) {
        SetWindowTextW(g_app.e_decrypt, g_app.tc.pspdecrypt_exe.wstring().c_str());
    }
    if (get_window_text_w(g_app.e_sdl).empty() && !g_app.tc.sdl3_prefix.empty()) {
        SetWindowTextW(g_app.e_sdl, g_app.tc.sdl3_prefix.wstring().c_str());
    }

    const auto ok_tag = [](bool ok) { return ok ? "OK" : "MISSING"; };
    std::ostringstream oss;
    oss << "Tools:  Source " << ok_tag(!g_app.tc.source_root.empty())
        << "  |  CMake " << ok_tag(!g_app.tc.cmake_exe.empty())
        << "  |  Ninja " << ok_tag(!g_app.tc.ninja_exe.empty())
        << "  |  G++ " << ok_tag(!g_app.tc.gxx_exe.empty())
        << "  |  SDL3 " << ok_tag(!g_app.tc.sdl3_prefix.empty())
        << "  |  FFmpeg " << ok_tag(g_app.tc.has_ffmpeg)
        << "  |  pspdecrypt " << ok_tag(!g_app.tc.pspdecrypt_exe.empty());
    SetWindowTextW(g_app.l_tools, utf8_to_wide(oss.str()).c_str());

    const bool busy = g_app.building.load();
    EnableWindow(g_app.b_build, !busy);
    EnableWindow(g_app.b_cancel, busy);
    const fs::path built = built_game_exe_path(g_app.tc, selected_profile());
    EnableWindow(g_app.b_launch, !busy && is_file_ok(built));
    EnableWindow(g_app.b_open_out, !g_app.tc.source_root.empty());
    EnableWindow(g_app.b_import_saves, !busy && !g_app.tc.source_root.empty());
    (void)dump_p;
}

void refresh_buttons_only() {
    const bool busy = g_app.building.load();
    const std::string prof = selected_profile();
    const fs::path built = built_game_exe_path(g_app.tc, prof);
    EnableWindow(g_app.b_build, !busy);
    EnableWindow(g_app.b_cancel, busy);
    EnableWindow(g_app.b_launch, !busy && is_file_ok(built));
    EnableWindow(g_app.b_open_out, !g_app.tc.source_root.empty());
    EnableWindow(g_app.b_import_saves, !busy && !g_app.tc.source_root.empty());
}

void inspect_current_dump_and_update() {
    const fs::path dump_p = fs::path(get_window_text_w(g_app.e_dump));
    if (dump_p.empty()) {
        SetWindowTextW(g_app.l_iso_info, L"Select or drag & drop your legally owned Persona 2 .iso (or plaintext EBOOT.ELF).");
        g_app.last_iso = {};
        return;
    }
    g_app.last_iso = inspect_dump_file(dump_p);
    SetWindowTextW(g_app.l_iso_info, utf8_to_wide(g_app.last_iso.message).c_str());
    if (g_app.last_iso.suggested_profile == "p2is") {
        SendMessageW(g_app.r_p2is, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(g_app.r_p2ep, BM_SETCHECK, BST_UNCHECKED, 0);
        refresh_buttons_only();
    } else if (g_app.last_iso.suggested_profile == "p2ep") {
        SendMessageW(g_app.r_p2is, BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(g_app.r_p2ep, BM_SETCHECK, BST_CHECKED, 0);
        refresh_buttons_only();
    }
}

int run_process_capture(const std::wstring &cmd_line, const fs::path &work_dir, const std::wstring &child_path_env,
                        int base_pct, int span_pct, const std::string &stage_label) {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) return -1;
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    // Prepare modified environment block with PATH updated for child build tools
    if (!child_path_env.empty()) {
        SetEnvironmentVariableW(L"PATH", child_path_env.c_str());
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = cmd_line;
    const std::wstring wd = work_dir.wstring();
    const BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, wd.empty() ? nullptr : wd.c_str(), &si, &pi);
    CloseHandle(write_pipe);
    if (!ok) {
        CloseHandle(read_pipe);
        post_log("error: CreateProcess failed (" + std::to_string(GetLastError()) + "): " + wide_to_utf8(cmd_line));
        return -1;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        AssignProcessToJobObject(job, pi.hProcess);
        g_app.active_job = job;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    std::string pending;
    char buf[4096];
    DWORD bytes_read = 0;
    while (ReadFile(read_pipe, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
        if (g_app.cancel_requested.load()) break;
        pending.append(buf, bytes_read);
        std::size_t pos = 0;
        while ((pos = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            pending.erase(0, pos + 1);
            if (!line.empty()) {
                post_log(line);
                if (span_pct > 0 && line[0] == '[') {
                    const auto slash = line.find('/');
                    const auto close = line.find(']');
                    if (slash != std::string::npos && close != std::string::npos && slash < close) {
                        const int cur = std::atoi(line.substr(1, slash - 1).c_str());
                        const int tot = std::atoi(line.substr(slash + 1, close - slash - 1).c_str());
                        if (tot > 0 && cur >= 0 && cur <= tot) {
                            const int p = base_pct + (span_pct * cur) / tot;
                            post_progress(p, stage_label + " (" + std::to_string(cur) + "/" + std::to_string(tot) + ")");
                        }
                    }
                }
            }
        }
    }
    if (!pending.empty()) {
        if (pending.back() == '\r') pending.pop_back();
        post_log(pending);
    }
    CloseHandle(read_pipe);

    if (g_app.cancel_requested.load() && job != nullptr) {
        TerminateJobObject(job, 1);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    if (job != nullptr) {
        g_app.active_job = nullptr;
        CloseHandle(job);
    }
    return static_cast<int>(exit_code);
}

bool write_bytes(const fs::path &dst, const std::vector<std::uint8_t> &bytes) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

bool prepare_game_workspace(const fs::path &dump_path, const std::string &profile, const ToolchainInfo &tc,
                            const std::wstring &child_path_env) {
    const auto metadata = inspect_dump_file(dump_path);
    if (!metadata.valid || (!metadata.is_elf && metadata.suggested_profile != profile)) {
        post_log("error: The dump does not match the selected profile. " + metadata.message);
        return false;
    }
    const fs::path game_dir = tc.source_root / "profiles" / profile / "game";
    const fs::path sysdir = game_dir / "PSP_GAME" / "SYSDIR";
    const fs::path ms0_savedata = game_dir / "ms0" / "PSP" / "SAVEDATA";
    std::error_code ec;
    fs::create_directories(sysdir, ec);
    fs::create_directories(ms0_savedata, ec);

    const fs::path eboot_elf = game_dir / "EBOOT.ELF";

    std::ifstream in(dump_path, std::ios::binary);
    std::uint8_t magic[4]{};
    in.read(reinterpret_cast<char *>(magic), 4);
    in.close();
    if (magic[0] == 0x7Fu && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F') {
        if (fs::equivalent(dump_path, eboot_elf, ec)) return true;
        ec.clear();
        fs::copy_file(dump_path, eboot_elf, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            post_log("error: failed copying ELF: " + ec.message());
            return false;
        }
        post_log("Copied plaintext ELF to " + eboot_elf.string());
        return true;
    }

    p2_psp::IsoImage iso(dump_path);
    if (const auto sfo = iso.find("PSP_GAME/PARAM.SFO"); sfo && !sfo->directory) {
        std::vector<std::uint8_t> buf(sfo->size);
        iso.read(static_cast<std::uint64_t>(sfo->lba) * p2_psp::IsoImage::kSectorSize, buf);
        if (!write_bytes(game_dir / "PSP_GAME" / "PARAM.SFO", buf)) return false;
        std::string disc_id, title;
        if (parse_param_sfo(buf, disc_id, title)) {
            post_log("PARAM.SFO: DISC_ID=" + disc_id + " | TITLE=" + title);
        }
    }

    for (const auto &fname : iso.list("PSP_GAME/SYSDIR")) {
        const std::string iso_p = "PSP_GAME/SYSDIR/" + fname;
        if (const auto e = iso.find(iso_p); e && !e->directory && e->size > 0) {
            std::vector<std::uint8_t> buf(e->size);
            iso.read(static_cast<std::uint64_t>(e->lba) * p2_psp::IsoImage::kSectorSize, buf);
            if (!write_bytes(sysdir / fname, buf)) return false;
        }
    }

    const fs::path eboot_bin = sysdir / "EBOOT.BIN";
    if (!is_file_ok(eboot_bin)) {
        post_log("error: missing /PSP_GAME/SYSDIR/EBOOT.BIN inside ISO");
        return false;
    }
    post_log("EBOOT.BIN SHA-256: " + sha256_file_hex(eboot_bin));

    std::ifstream ebin_in(eboot_bin, std::ios::binary);
    std::uint8_t eb_magic[4]{};
    ebin_in.read(reinterpret_cast<char *>(eb_magic), 4);
    ebin_in.close();
    if (eb_magic[0] == 0x7Fu && eb_magic[1] == 'E' && eb_magic[2] == 'L' && eb_magic[3] == 'F') {
        fs::copy_file(eboot_bin, eboot_elf, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            post_log("error: failed copying plaintext EBOOT: " + ec.message());
            return false;
        }
        post_log("EBOOT.BIN is plaintext ELF -> copied to EBOOT.ELF");
    } else {
        if (!is_file_ok(tc.pspdecrypt_exe)) {
            post_log("error: EBOOT.BIN is ~PSP encrypted and pspdecrypt.exe was not found. Select pspdecrypt.exe and retry.");
            return false;
        }
        const std::wstring cmd = L"\"" + tc.pspdecrypt_exe.wstring() + L"\" -o \"" + eboot_elf.wstring() +
                                 L"\" \"" + eboot_bin.wstring() + L"\"";
        post_log("Decrypting EBOOT.BIN -> EBOOT.ELF...");
        if (run_process_capture(cmd, game_dir, child_path_env, 0, 0, "Decrypting EBOOT.BIN") != 0 ||
            !is_file_ok(eboot_elf)) {
            post_log("error: pspdecrypt failed to produce EBOOT.ELF");
            return false;
        }
    }
    post_log("Decrypted EBOOT.ELF SHA-256: " + sha256_file_hex(eboot_elf));

    const fs::path disc_dst = game_dir / "disc.iso";
    if (fs::equivalent(dump_path, disc_dst, ec)) {
        post_log("disc.iso already linked in game workspace.");
    } else {
        const auto staged = game_dir / ("disc.iso.tmp-" + std::to_string(GetCurrentProcessId()));
        if (!CreateHardLinkW(staged.c_str(), dump_path.c_str(), nullptr)) {
            post_log("Staging a copy of the selected ISO...");
            fs::copy_file(dump_path, staged, fs::copy_options::none, ec);
            if (ec) {
                post_log("error: failed placing disc.iso: " + ec.message());
                return false;
            }
        }
        if (!MoveFileExW(staged.c_str(), disc_dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            const DWORD error = GetLastError();
            fs::remove(staged, ec);
            post_log("error: could not replace disc.iso (Windows error " + std::to_string(error) +
                "). Close the game before changing editions.");
            return false;
        }
        post_log("Selected ISO installed in the game workspace.");
    }
    return true;
}

void run_build_worker(std::string profile, fs::path dump_path, fs::path dec_path, fs::path sdl_path,
                      int opt_idx, int jobs, bool force_regen, bool clean_cfg, bool run_smoke) {
    bool success = false;
    try {
        ToolchainInfo tc = discover_toolchain(sdl_path, dec_path);
        if (!dec_path.empty() && is_file_ok(dec_path)) tc.pspdecrypt_exe = dec_path;
        if (!sdl_path.empty() && is_dir_ok(sdl_path)) tc.sdl3_prefix = sdl_path;

        if (tc.source_root.empty()) {
            post_log("error: Cannot find source tree (CMakeLists.txt + profiles/p2_common).");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }
        if (tc.cmake_exe.empty() || tc.ninja_exe.empty() || tc.gxx_exe.empty()) {
            post_log("error: Missing build tools. CMake, Ninja, and MSYS2 UCRT64 G++ are required.");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }

        const std::wstring child_path = build_child_path_env(tc);
        const fs::path build_dir = tc.source_root / "out" / (profile + "-win");
        const fs::path profile_dir = tc.source_root / "profiles" / profile;
        const fs::path gen_dir = profile_dir / "generated";
        const fs::path ana_dir = profile_dir / "analysis";
        const fs::path elf_path = profile_dir / "game" / "EBOOT.ELF";

        post_progress(5, "[1/5] Preparing game dump...");
        if (!dump_path.empty()) {
            if (!prepare_game_workspace(dump_path, profile, tc, child_path)) {
                PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
                return;
            }
        } else if (!is_file_ok(elf_path)) {
            post_log("error: No ISO/ELF dump selected and game/EBOOT.ELF does not exist yet.");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }
        if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

        if (clean_cfg && is_dir_ok(build_dir)) {
            post_log("Cleaning existing CMake cache...");
            std::error_code ec;
            fs::remove(build_dir / "CMakeCache.txt", ec);
        }

        std::string opt_level = "g";
        if (opt_idx == 1) opt_level = "0";
        else if (opt_idx == 2) opt_level = "2";

        std::wstring prefix_paths;
        if (!tc.sdl3_prefix.empty()) prefix_paths += tc.sdl3_prefix.wstring();
        if (!tc.ucrt64_prefix.empty()) {
            if (!prefix_paths.empty()) prefix_paths += L";";
            prefix_paths += tc.ucrt64_prefix.wstring();
        }

        post_progress(15, "[2/5] Configuring CMake & building recompilation tools...");
        const std::wstring cfg_cmd =
            L"\"" + tc.cmake_exe.wstring() + L"\" -S \"" + to_cmake_slashes(tc.source_root.wstring()) + L"\" -B \"" +
            to_cmake_slashes(build_dir.wstring()) + L"\" -G Ninja -DCMAKE_BUILD_TYPE=Release" +
            L" -DPSPRECOMP_PROFILE=" + utf8_to_wide(profile) +
            L" -DPSPRECOMP_GENERATED_OPT_LEVEL=" + utf8_to_wide(opt_level) +
            L" -DPSPRECOMP_GENERATED_JOBS=" + std::to_wstring(jobs) +
            L" -DPSPRECOMP_AOT_PRODUCTION_FASTPATHS=ON" +
            L" -DPSPRECOMP_BUILD_RECOMPILER_GUI=OFF" +
            L" -DCMAKE_C_COMPILER=\"" + to_cmake_slashes((tc.gxx_exe.parent_path() / "gcc.exe").wstring()) + L"\"" +
            L" -DCMAKE_CXX_COMPILER=\"" + to_cmake_slashes(tc.gxx_exe.wstring()) + L"\"" +
            (prefix_paths.empty() ? L"" : (L" -DCMAKE_PREFIX_PATH=\"" + to_cmake_slashes(prefix_paths) + L"\"")) +
            (tc.ffmpeg_prefix.empty() ? L"" : (L" -DP2_FFMPEG_ROOT=\"" + to_cmake_slashes(tc.ffmpeg_prefix.wstring()) + L"\""));

        post_log("Configuring CMake...");
        if (run_process_capture(cfg_cmd, tc.source_root, child_path, 15, 5, "[2/5] Configuring CMake") != 0) {
            post_log("error: CMake configure failed.");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }
        if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

        const std::wstring tools_cmd =
            L"\"" + tc.cmake_exe.wstring() + L"\" --build \"" + build_dir.wstring() +
            L"\" --target psp_analyze psp_recomp -j " + std::to_wstring(std::max(2, jobs));
        if (run_process_capture(tools_cmd, tc.source_root, child_path, 20, 10, "[2/5] Building tools") != 0) {
            post_log("error: Failed building psp_analyze / psp_recomp.");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }
        if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

        post_progress(32, "[3/5] Analyzing & recompiling PSP MIPS -> C++...");
        std::error_code ec;
        fs::create_directories(ana_dir, ec);
        fs::create_directories(gen_dir, ec);

        const fs::path reg_cpp = gen_dir / "generated_registry.cpp";
        const fs::path stamp = gen_dir / "launcher-build-inputs.txt";
        const fs::path recomp = build_dir / "psp_recomp.exe";
        const auto elf_hash = sha256_file_hex(elf_path);
        const auto recompiler_hash = sha256_file_hex(recomp);
        if (elf_hash.empty() || recompiler_hash.empty()) throw std::runtime_error("Could not hash the build inputs.");
        const auto inputs = elf_hash + "\n" + recompiler_hash;
        std::ifstream previous(stamp, std::ios::binary);
        const std::string saved_inputs(std::istreambuf_iterator<char>(previous), {});
        previous.close();
        if (force_regen || !is_file_ok(reg_cpp) || saved_inputs != inputs) {
            fs::remove(stamp);
            const fs::path analyzer = build_dir / "psp_analyze.exe";
            const std::wstring ana_cmd = L"\"" + analyzer.wstring() + L"\" \"" + elf_path.wstring() + L"\" \"" +
                                         (ana_dir / "report.json").wstring() + L"\"";
            if (run_process_capture(ana_cmd, tc.source_root, child_path, 32, 0, "[3/5] Analyzing ELF") != 0) {
                post_log("error: psp_analyze failed.");
                PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
                return;
            }
            if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

            const std::wstring rec_cmd =
                L"\"" + recomp.wstring() + L"\" \"" + elf_path.wstring() + L"\" --auto \"" + gen_dir.wstring() + L"\"";
            post_log("Translating PSP MIPS functions to C++ translation units...");
            if (run_process_capture(rec_cmd, tc.source_root, child_path, 38, 0, "[3/5] Generating AOT C++") != 0) {
                post_log("error: psp_recomp failed.");
                PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
                return;
            }
            std::ofstream stamp_file(stamp, std::ios::binary | std::ios::trunc);
            if (!(stamp_file << inputs)) throw std::runtime_error("Could not record the build inputs.");
        } else {
            post_log("Reusing generated AOT C++ for this ELF and recompiler.");
        }
        if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

        post_progress(45, "[4/5] Re-configuring generated units & compiling game executable...");
        if (run_process_capture(cfg_cmd, tc.source_root, child_path, 45, 0, "[4/5] Registering AOT units") != 0) {
            post_log("error: CMake reconfigure failed after AOT generation.");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }
        if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

        const std::wstring build_cmd =
            L"\"" + tc.cmake_exe.wstring() + L"\" --build \"" + build_dir.wstring() +
            L"\" --target Yakumo -j " + std::to_wstring(std::max(4, jobs + 2));
        if (run_process_capture(build_cmd, tc.source_root, child_path, 48, 44, "[4/5] Compiling native executable") != 0) {
            post_log("error: Failed compiling Yakumo executable.");
            PostMessageW(g_app.hwnd, kMsgBuildFinished, 0, 0);
            return;
        }
        if (g_app.cancel_requested.load()) throw std::runtime_error("Cancelled by user.");

        if (run_smoke) {
            post_progress(94, "[5/5] Verifying built executable (--smoke)...");
            const fs::path exe_out = built_game_exe_path(tc, profile);
            const std::wstring smoke_cmd = L"\"" + exe_out.wstring() + L"\" --smoke";
            if (run_process_capture(smoke_cmd, exe_out.parent_path(), child_path, 94, 0, "[5/5] Smoke test") != 0) {
                post_log("warning: Smoke check returned non-zero exit code.");
            }
        }

        post_progress(100, "Done! Recompiled executable is ready to launch.");
        post_log("=== BUILD COMPLETE: " + built_game_exe_path(tc, profile).string() + " ===");
        success = true;
    } catch (const std::exception &ex) {
        post_log(std::string("Build stopped: ") + ex.what());
    }
    g_app.last_build_ok = success;
    if (g_app.hwnd != nullptr) {
        PostMessageW(g_app.hwnd, kMsgBuildFinished, success ? 1 : 0, 0);
    }
}

std::wstring open_file_dialog(HWND owner, const wchar_t *filter, const wchar_t *title) {
    wchar_t file[MAX_PATH * 4]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file));
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    return GetOpenFileNameW(&ofn) ? std::wstring(file) : std::wstring{};
}

std::wstring open_folder_dialog(HWND owner, const wchar_t *title) {
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl == nullptr) return {};
    wchar_t path[MAX_PATH * 4]{};
    const bool ok = SHGetPathFromIDListW(pidl, path) != FALSE;
    CoTaskMemFree(pidl);
    return ok ? std::wstring(path) : std::wstring{};
}

void draw_owner_button(const DRAWITEMSTRUCT *dis) {
    if (dis == nullptr) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    const int id = static_cast<int>(dis->CtlID);
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool hover = (id == g_app.hovered_btn_id);
    const bool is_primary = (id == kIdBtnBuild || id == kIdBtnLaunch);

    COLORREF fill = is_primary ? kColCrimson : kColSecBtn;
    COLORREF border = is_primary ? kColGold : kColBorder;
    COLORREF txt = kColText;
    if (disabled) {
        fill = RGB(32, 32, 42);
        border = RGB(45, 45, 58);
        txt = RGB(105, 108, 125);
    } else if (pressed) {
        fill = is_primary ? kColCrimsonPress : RGB(34, 34, 48);
    } else if (hover) {
        fill = is_primary ? kColCrimsonHover : kColSecBtnHover;
    }

    HBRUSH bg = CreateSolidBrush(kColCard);
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, is_primary ? 2 : 1, border);
    HGDIOBJ old_br = SelectObject(hdc, br);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 8, 8);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, txt);
    SelectObject(hdc, g_app.font_ui);
    const std::wstring label = get_window_text_w(dis->hwndItem);
    DrawTextW(hdc, label.c_str(), static_cast<int>(label.size()), &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void create_ui(HWND hwnd) {
    g_app.hwnd = hwnd;
    g_app.br_bg = CreateSolidBrush(kColBg);
    g_app.br_card = CreateSolidBrush(kColCard);
    g_app.br_input = CreateSolidBrush(kColInputBg);
    g_app.br_log = CreateSolidBrush(kColLogBg);

    g_app.font_ui = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.font_title = CreateFontW(-24, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.font_sub = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.font_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    auto make = [&](const wchar_t *cls, const wchar_t *txt, DWORD style, int x, int y, int w, int h, int id, HFONT f = nullptr) {
        // SS_NOPREFIX: show '&' literally in labels instead of turning it into a mnemonic underline.
        if (std::wstring_view(cls) == L"STATIC") style |= SS_NOPREFIX;
        HWND ctl = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, x, y, w, h, hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        SendMessageW(ctl, WM_SETFONT, reinterpret_cast<WPARAM>(f ? f : g_app.font_ui), TRUE);
        return ctl;
    };

    // Card 1: Profile & Game Dump Selection
    make(L"STATIC", L"1. Select Persona 2 Profile & Owned Legal Dump (.iso / EBOOT.ELF)", SS_LEFT, 32, 92, 600, 22, 0, g_app.font_sub);
    g_app.r_p2is = make(L"BUTTON", L"Persona 2: Innocent Sin", BS_AUTORADIOBUTTON | WS_GROUP, 32, 120, 255, 24, kIdRadioP2Is);
    g_app.r_p2ep = make(L"BUTTON", L"Persona 2: Eternal Punishment", BS_AUTORADIOBUTTON, 300, 120, 288, 24, kIdRadioP2Ep);
    g_app.b_import_saves = make(L"BUTTON", L"Import PSP Saves", BS_OWNERDRAW | WS_GROUP | WS_TABSTOP,
        590, 116, 149, 30, kIdBtnImportSaves);
    make(L"BUTTON", L"Optional Mods", BS_OWNERDRAW | WS_TABSTOP, 747, 116, 139, 30, kIdBtnOptionalMods);
    SetWindowTheme(g_app.r_p2is, L"", L"");
    SetWindowTheme(g_app.r_p2ep, L"", L"");
    SendMessageW(g_app.r_p2is, BM_SETCHECK, BST_CHECKED, 0);

    make(L"STATIC", L"PSP ISO / ELF:", SS_LEFT, 32, 156, 110, 22, 0);
    g_app.e_dump = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 146, 153, 622, 26, kIdEditDump);
    g_app.b_dump = make(L"BUTTON", L"Browse...", BS_OWNERDRAW, 778, 152, 108, 28, kIdBtnBrowseDump);

    g_app.l_iso_info = make(L"STATIC", L"Drag & drop your legally owned Persona 2 .iso onto this window or click Browse.",
        SS_LEFT, 146, 184, 740, 20, kIdLblIsoInfo);

    make(L"STATIC", L"pspdecrypt.exe:", SS_LEFT, 32, 214, 110, 22, 0);
    g_app.e_decrypt = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 146, 211, 622, 26, kIdEditDecrypt);
    g_app.b_decrypt = make(L"BUTTON", L"Browse...", BS_OWNERDRAW, 778, 210, 108, 28, kIdBtnBrowseDecrypt);

    make(L"STATIC", L"SDL3 Folder:", SS_LEFT, 32, 248, 110, 22, 0);
    g_app.e_sdl = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 146, 245, 622, 26, kIdEditSdl);
    g_app.b_sdl = make(L"BUTTON", L"Browse...", BS_OWNERDRAW, 778, 244, 108, 28, kIdBtnBrowseSdl);

    // Card 2: Optimization & Options
    make(L"STATIC", L"2. Build Options & Detected Toolchain", SS_LEFT, 32, 294, 420, 22, 0, g_app.font_sub);
    make(L"STATIC", L"Optimization:", SS_LEFT, 32, 324, 95, 22, 0);
    g_app.c_opt = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 132, 320, 275, 160, kIdComboOpt);
    SendMessageW(g_app.c_opt, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Balanced Fast (-Og + Hot -O2) [Recommended]"));
    SendMessageW(g_app.c_opt, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Quick Debug Compile (-O0)"));
    SendMessageW(g_app.c_opt, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Full Release (-O2 All Units - Slow)"));
    SendMessageW(g_app.c_opt, CB_SETCURSEL, 0, 0);

    make(L"STATIC", L"Jobs:", SS_LEFT, 424, 324, 44, 22, 0);
    g_app.c_jobs = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 470, 320, 65, 200, kIdComboJobs);
    for (int j = 1; j <= 16; ++j) {
        const std::wstring jw = std::to_wstring(j);
        SendMessageW(g_app.c_jobs, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(jw.c_str()));
    }
    const unsigned hw = std::thread::hardware_concurrency();
    const int def_jobs = static_cast<int>(std::clamp(hw > 0 ? hw / 2 : 4u, 2u, 6u));
    SendMessageW(g_app.c_jobs, CB_SETCURSEL, def_jobs - 1, 0);

    g_app.k_regen = make(L"BUTTON", L"Force Re-gen C++", BS_AUTOCHECKBOX, 550, 322, 138, 24, kIdChkForceRegen);
    g_app.k_clean = make(L"BUTTON", L"Clean CMake", BS_AUTOCHECKBOX, 692, 322, 108, 24, kIdChkCleanCfg);
    g_app.k_smoke = make(L"BUTTON", L"Smoke Test", BS_AUTOCHECKBOX, 804, 322, 92, 24, kIdChkSmoke);
    SetWindowTheme(g_app.k_regen, L"", L"");
    SetWindowTheme(g_app.k_clean, L"", L"");
    SetWindowTheme(g_app.k_smoke, L"", L"");
    SendMessageW(g_app.k_smoke, BM_SETCHECK, BST_CHECKED, 0);

    g_app.l_tools = make(L"STATIC", L"Scanning toolchain...", SS_LEFT, 32, 354, 854, 22, kIdLblTools);

    // Action Bar
    g_app.b_build = make(L"BUTTON", L"Prepare && Recompile", BS_OWNERDRAW, 32, 392, 220, 40, kIdBtnBuild);
    g_app.b_cancel = make(L"BUTTON", L"Cancel", BS_OWNERDRAW, 264, 392, 100, 40, kIdBtnCancel);
    g_app.b_launch = make(L"BUTTON", L"Launch Game", BS_OWNERDRAW, 376, 392, 165, 40, kIdBtnLaunch);
    g_app.b_open_out = make(L"BUTTON", L"Open Output", BS_OWNERDRAW, 553, 392, 145, 40, kIdBtnOpenOut);
    g_app.b_tools_help = make(L"BUTTON", L"Tool Setup Help", BS_OWNERDRAW, 710, 392, 176, 40, kIdBtnToolsHelp);

    // Progress + Log
    g_app.l_stage = make(L"STATIC", L"Ready. Put your owned ISO dump above and press Prepare & Recompile.",
        SS_LEFT, 32, 444, 854, 22, kIdLblStage);
    g_app.p_bar = make(PROGRESS_CLASSW, L"", PBS_SMOOTH, 32, 470, 854, 18, kIdProgress);
    SendMessageW(g_app.p_bar, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    SetWindowTheme(g_app.p_bar, L"", L"");
    SendMessageW(g_app.p_bar, PBM_SETBARCOLOR, 0, static_cast<LPARAM>(kColCrimson));
    SendMessageW(g_app.p_bar, PBM_SETBKCOLOR, 0, static_cast<LPARAM>(kColInputBg));

    g_app.e_log = make(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
        32, 498, 854, 206, kIdEditLog, g_app.font_mono);
    SendMessageW(g_app.e_log, EM_SETLIMITTEXT, 0, 0);

    DragAcceptFiles(hwnd, TRUE);
    refresh_ui_state();
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        create_ui(hwnd);
        return 0;

    case WM_DROPFILES: {
        HDROP hdrop = reinterpret_cast<HDROP>(wp);
        wchar_t path[MAX_PATH * 4]{};
        if (DragQueryFileW(hdrop, 0, path, static_cast<DWORD>(std::size(path))) > 0) {
            SetWindowTextW(g_app.e_dump, path);
            inspect_current_dump_and_update();
        }
        DragFinish(hdrop);
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT client;
        GetClientRect(hwnd, &client);
        FillRect(hdc, &client, g_app.br_bg);

        // Top crimson header banner
        RECT hdr{0, 0, client.right, 76};
        HBRUSH hbr = CreateSolidBrush(RGB(36, 14, 22));
        FillRect(hdc, &hdr, hbr);
        DeleteObject(hbr);

        RECT accent{0, 74, client.right, 77};
        HBRUSH abr = CreateSolidBrush(kColCrimson);
        FillRect(hdc, &accent, abr);
        DeleteObject(abr);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, kColText);
        SelectObject(hdc, g_app.font_title);
        RECT t_rc{28, 12, client.right - 28, 44};
        DrawTextW(hdc, L"PERSONA 2  |  PSP STATIC RECOMPILER & PC LAUNCHER", -1, &t_rc, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

        SetTextColor(hdc, kColGold);
        SelectObject(hdc, g_app.font_ui);
        RECT s_rc{28, 44, client.right - 28, 68};
        DrawTextW(hdc, L"Compile your legally owned Persona 2 UMD dump into a native 60/120 FPS FSR 1.0 Windows port",
            -1, &s_rc, DT_LEFT | DT_SINGLELINE);

        auto draw_card = [&](int x, int y, int w, int h) {
            RECT r{x, y, x + w, y + h};
            HBRUSH cbr = CreateSolidBrush(kColCard);
            HPEN cpen = CreatePen(PS_SOLID, 1, kColBorder);
            HGDIOBJ ob = SelectObject(hdc, cbr);
            HGDIOBJ op = SelectObject(hdc, cpen);
            RoundRect(hdc, r.left, r.top, r.right, r.bottom, 10, 10);
            SelectObject(hdc, ob);
            SelectObject(hdc, op);
            DeleteObject(cbr);
            DeleteObject(cpen);
        };
        draw_card(18, 84, client.right - 36, 196);
        draw_card(18, 286, client.right - 36, 98);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DRAWITEM:
        draw_owner_button(reinterpret_cast<const DRAWITEMSTRUCT *>(lp));
        return TRUE;

    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        HWND ctl = reinterpret_cast<HWND>(lp);
        const int id = GetDlgCtrlID(ctl);
        SetBkMode(hdc, OPAQUE);
        if (id == kIdEditLog) {
            SetTextColor(hdc, kColText);
            SetBkColor(hdc, kColLogBg);
            return reinterpret_cast<LRESULT>(g_app.br_log);
        }
        const bool on_bg = (id == kIdLblStage);
        SetBkColor(hdc, on_bg ? kColBg : kColCard);
        if (id == kIdLblIsoInfo) {
            SetTextColor(hdc, g_app.last_iso.valid ? kColGreen : kColMuted);
        } else if (id == kIdLblTools) {
            const bool ready = !g_app.tc.source_root.empty() && !g_app.tc.cmake_exe.empty() &&
                               !g_app.tc.ninja_exe.empty() && !g_app.tc.gxx_exe.empty() && !g_app.tc.sdl3_prefix.empty();
            SetTextColor(hdc, ready ? kColGreen : kColGold);
        } else if (id == 0) {
            SetTextColor(hdc, kColText);
        } else {
            SetTextColor(hdc, kColText);
        }
        return reinterpret_cast<LRESULT>(on_bg ? g_app.br_bg : g_app.br_card);
    }

    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetTextColor(hdc, kColText);
        SetBkColor(hdc, kColInputBg);
        return reinterpret_cast<LRESULT>(g_app.br_input);
    }

    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if ((id == kIdEditDump || id == kIdEditDecrypt || id == kIdEditSdl) && code == EN_KILLFOCUS) {
            refresh_ui_state();
            if (id == kIdEditDump) inspect_current_dump_and_update();
            return 0;
        }
        if (id == kIdRadioP2Is || id == kIdRadioP2Ep) {
            refresh_buttons_only();
            return 0;
        }
        if (id == kIdBtnBrowseDump) {
            const std::wstring p = open_file_dialog(hwnd, L"Persona 2 PSP Dump (*.iso;*.elf)\0*.iso;*.elf\0All Files (*.*)\0*.*\0",
                L"Select Your Persona 2 PSP ISO or EBOOT.ELF");
            if (!p.empty()) {
                SetWindowTextW(g_app.e_dump, p.c_str());
                inspect_current_dump_and_update();
                refresh_ui_state();
            }
            return 0;
        }
        if (id == kIdBtnBrowseDecrypt) {
            const std::wstring p = open_file_dialog(hwnd, L"pspdecrypt.exe (*.exe)\0*.exe\0All Files (*.*)\0*.*\0",
                L"Locate pspdecrypt.exe");
            if (!p.empty()) {
                SetWindowTextW(g_app.e_decrypt, p.c_str());
                refresh_ui_state();
            }
            return 0;
        }
        if (id == kIdBtnBrowseSdl) {
            const std::wstring p = open_folder_dialog(hwnd, L"Select SDL3 Dev Folder (contains cmake/SDL3Config.cmake or include/SDL3)");
            if (!p.empty()) {
                SetWindowTextW(g_app.e_sdl, p.c_str());
                refresh_ui_state();
            }
            return 0;
        }
        if (id == kIdBtnOptionalMods && !g_app.building.load()) {
            const auto script = g_app.tc.source_root / "profiles" / "p2_common" / "tools" / "p2_mods.py";
            const std::wstring params = L"\"" + script.wstring() + L"\" manager " + utf8_to_wide(selected_profile());
            if (!is_file_ok(script) ||
                reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", L"pythonw.exe", params.c_str(),
                    g_app.tc.source_root.wstring().c_str(), SW_SHOWNORMAL)) <= 32) {
                MessageBoxW(hwnd, L"Locate the recompiler source and install Python with Tkinter and PATH support.",
                    L"Optional Mods", MB_OK | MB_ICONINFORMATION);
            }
            return 0;
        }
        if (id == kIdBtnImportSaves && !g_app.building.load() && !g_app.tc.source_root.empty()) {
            const auto source = open_folder_dialog(hwnd, L"Select a PSP save slot, SAVEDATA folder, or memory stick");
            if (!source.empty()) {
                try {
                    const auto profile = selected_profile();
                    const auto destination = g_app.tc.source_root / "profiles" / profile / "game" / "ms0" / "PSP" / "SAVEDATA";
                    const auto result = import_psp_saves(source, destination, profile);
                    if (result.copied == 0 && result.existing == 0) {
                        post_log("No matching PSP save folders for the selected game.");
                    } else {
                        post_log("Imported " + std::to_string(result.copied) + " PSP save folder(s); skipped " +
                                 std::to_string(result.existing) + " occupied slot(s).");
                    }
                } catch (const std::exception &error) {
                    post_log(std::string("PSP save import failed: ") + error.what());
                }
            }
            return 0;
        }
        if (id == kIdBtnBuild) {
            if (g_app.building.load()) return 0;
            refresh_ui_state();
            if (g_app.worker.joinable()) g_app.worker.join();
            SetWindowTextW(g_app.e_log, L"");
            SendMessageW(g_app.p_bar, PBM_SETPOS, 0, 0);
            g_app.cancel_requested = false;
            g_app.building = true;
            refresh_buttons_only();

            const std::string profile = selected_profile();
            const fs::path dump_p = fs::path(get_window_text_w(g_app.e_dump));
            const fs::path dec_p = fs::path(get_window_text_w(g_app.e_decrypt));
            const fs::path sdl_p = fs::path(get_window_text_w(g_app.e_sdl));
            const int opt_idx = static_cast<int>(SendMessageW(g_app.c_opt, CB_GETCURSEL, 0, 0));
            const int jobs = static_cast<int>(SendMessageW(g_app.c_jobs, CB_GETCURSEL, 0, 0)) + 1;
            const bool regen = SendMessageW(g_app.k_regen, BM_GETCHECK, 0, 0) == BST_CHECKED;
            const bool clean = SendMessageW(g_app.k_clean, BM_GETCHECK, 0, 0) == BST_CHECKED;
            const bool smoke = SendMessageW(g_app.k_smoke, BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_app.worker = std::thread(run_build_worker, profile, dump_p, dec_p, sdl_p, opt_idx, jobs, regen, clean, smoke);
            return 0;
        }
        if (id == kIdBtnCancel) {
            g_app.cancel_requested = true;
            if (g_app.active_job != nullptr) TerminateJobObject(g_app.active_job, 1);
            return 0;
        }
        if (id == kIdBtnLaunch) {
            const fs::path exe_out = built_game_exe_path(g_app.tc, selected_profile());
            if (is_file_ok(exe_out)) {
                ShellExecuteW(hwnd, L"open", exe_out.wstring().c_str(), nullptr,
                    exe_out.parent_path().wstring().c_str(), SW_SHOWNORMAL);
            }
            return 0;
        }
        if (id == kIdBtnOpenOut) {
            const fs::path out_dir = g_app.tc.source_root / "out" / (selected_profile() + "-win") / "bin";
            const fs::path target = is_dir_ok(out_dir) ? out_dir : g_app.tc.exe_dir;
            ShellExecuteW(hwnd, L"open", L"explorer.exe", target.wstring().c_str(), nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (id == kIdBtnToolsHelp) {
            MessageBoxW(hwnd,
                L"Required Windows Build Prerequisites:\n\n"
                L"1. MSYS2 UCRT64 (C:\\msys64\\ucrt64):\n"
                L"   pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-SDL3 mingw-w64-ucrt-x86_64-ccache\n\n"
                L"2. pspdecrypt.exe (only needed if your ISO's EBOOT.BIN is encrypted ~PSP):\n"
                L"   Place pspdecrypt.exe next to this tool, in tools\\pspdecrypt.exe, or browse to it above.\n\n"
                L"3. Optional graphics tools on PATH: glslangValidator enables Vulkan; add spirv-cross and dxc for Direct3D 12.\n\n"
                L"Use Import PSP Saves with the game closed. The bundled source guide covers the Innocent Sin undub.",
                L"Persona 2 Recompiler - Tool Setup Guide", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        break;
    }

    case kMsgAppendLog: {
        std::unique_ptr<std::string> line(reinterpret_cast<std::string *>(lp));
        if (line) {
            std::wstring w = utf8_to_wide(*line) + L"\r\n";
            const int end = GetWindowTextLengthW(g_app.e_log);
            SendMessageW(g_app.e_log, EM_SETSEL, end, end);
            SendMessageW(g_app.e_log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(w.c_str()));
        }
        return 0;
    }

    case kMsgProgress: {
        std::unique_ptr<std::string> stage(reinterpret_cast<std::string *>(lp));
        SendMessageW(g_app.p_bar, PBM_SETPOS, static_cast<WPARAM>(std::clamp(static_cast<int>(wp), 0, 100)), 0);
        if (stage) SetWindowTextW(g_app.l_stage, utf8_to_wide(*stage).c_str());
        return 0;
    }

    case kMsgBuildFinished: {
        g_app.building = false;
        if (g_app.worker.joinable()) g_app.worker.join();
        refresh_buttons_only();
        if (wp == 1) {
            SendMessageW(g_app.p_bar, PBM_SETPOS, 100, 0);
            SetWindowTextW(g_app.l_stage, L"Build succeeded! Click 'Launch Game' to play (press F1 in-game for Graphics/FSR/Frame Gen).");
        } else {
            SetWindowTextW(g_app.l_stage, L"Build did not complete. Check the build log below for details.");
        }
        return 0;
    }

    case WM_CLOSE:
        if (g_app.building.load()) {
            g_app.cancel_requested = true;
            if (g_app.active_job != nullptr) TerminateJobObject(g_app.active_job, 1);
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (g_app.worker.joinable()) g_app.worker.join();
        DeleteObject(g_app.br_bg);
        DeleteObject(g_app.br_card);
        DeleteObject(g_app.br_input);
        DeleteObject(g_app.br_log);
        DeleteObject(g_app.font_ui);
        DeleteObject(g_app.font_title);
        DeleteObject(g_app.font_sub);
        DeleteObject(g_app.font_mono);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void attach_parent_console_if_cli() {
    if (GetStdHandle(STD_OUTPUT_HANDLE) == nullptr && AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::FILE *dummy = nullptr;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
        freopen_s(&dummy, "CONOUT$", "w", stderr);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int show_cmd) {
    bool smoke_ui = false;
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv != nullptr && argc > 1) {
        const std::wstring arg1 = argv[1];
        if (arg1 == L"--version") {
            attach_parent_console_if_cli();
            std::cout << "Persona2Recompiler v1.1\n";
            LocalFree(argv);
            return 0;
        }
        if (arg1 == L"--check-tools") {
            attach_parent_console_if_cli();
            const ToolchainInfo tc = discover_toolchain();
            std::cout << "source_root=" << tc.source_root.string() << "\n"
                      << "cmake=" << tc.cmake_exe.string() << "\n"
                      << "ninja=" << tc.ninja_exe.string() << "\n"
                      << "gxx=" << tc.gxx_exe.string() << "\n"
                      << "sdl3=" << tc.sdl3_prefix.string() << "\n"
                      << "ffmpeg=" << (tc.has_ffmpeg ? "yes" : "no") << "\n"
                      << "pspdecrypt=" << tc.pspdecrypt_exe.string() << "\n";
            LocalFree(argv);
            return tc.source_root.empty() ? 1 : 0;
        }
        if (arg1 == L"--inspect-iso" && argc > 2) {
            attach_parent_console_if_cli();
            const IsoMetadata meta = inspect_dump_file(fs::path(argv[2]));
            std::cout << "valid=" << (meta.valid ? "1" : "0")
                      << " disc_id=" << meta.disc_id
                      << " profile=" << meta.suggested_profile
                      << " encrypted=" << (meta.encrypted_eboot ? "1" : "0")
                      << " msg=" << meta.message << "\n";
            LocalFree(argv);
            return meta.valid ? 0 : 1;
        }
        if (arg1 == L"--import-psp-saves" && argc == 4) {
            attach_parent_console_if_cli();
            const auto profile = wide_to_utf8(argv[2]);
            const fs::path source(argv[3]);
            LocalFree(argv);
            if (profile != "p2is" && profile != "p2ep") return 1;
            try {
                const auto tc = discover_toolchain();
                if (tc.source_root.empty()) throw std::runtime_error("Could not find the bundled source tree.");
                const auto destination = tc.source_root / "profiles" / profile / "game" / "ms0" / "PSP" / "SAVEDATA";
                const auto result = import_psp_saves(source, destination, profile);
                std::cout << "copied=" << result.copied << " skipped=" << result.existing << '\n';
                return result.copied || result.existing ? 0 : 1;
            } catch (const std::exception &error) {
                std::cerr << "PSP save import failed: " << error.what() << '\n';
                return 1;
            }
        }
        if (arg1 == L"--smoke-ui") {
            smoke_ui = true;
        }
        if (arg1 == L"--cli-build" && argc > 3) {
            attach_parent_console_if_cli();
            const std::string prof = wide_to_utf8(argv[2]);
            if (prof != "p2is" && prof != "p2ep") {
                LocalFree(argv);
                return 1;
            }
            const fs::path dump_p(argv[3]);
            int opt_idx = 0;
            if (argc > 4 && std::wstring(argv[4]) == L"opt0") opt_idx = 1;
            LocalFree(argv);
            g_app.last_build_ok = false;
            run_build_worker(prof, dump_p, {}, {}, opt_idx, 6, true, false, true);
            return g_app.last_build_ok.load() ? 0 : 1;
        }
    }
    if (argv != nullptr) LocalFree(argv);

    SetProcessDPIAware();
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    const wchar_t *kClass = L"Persona2RecompilerGuiWnd";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    RECT wr{0, 0, kWinW, kWinH};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&wr, style, FALSE);
    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    const int ww = wr.right - wr.left;
    const int wh = wr.bottom - wr.top;
    HWND hwnd = CreateWindowExW(0, kClass, L"Persona 2 (PSP) - Recompiler & Launcher v1.1", style,
        std::max(0, (sw - ww) / 2), std::max(0, (sh - wh) / 2), ww, wh, nullptr, nullptr, hinst, nullptr);
    if (hwnd == nullptr) return 1;

    const BOOL dark_title = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_title, sizeof(dark_title));

    ShowWindow(hwnd, smoke_ui ? SW_HIDE : show_cmd);
    UpdateWindow(hwnd);
    if (smoke_ui) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    CoUninitialize();
    return static_cast<int>(m.wParam);
}
