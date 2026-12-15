#include "p2_dialog.hpp"
#include "p2_binary_io.hpp"
#include "p2_hle.hpp"
#include "p2_iso.hpp"

#include "psprecomp/common.hpp"
#include "save_data/savedata_crypto.hpp"
#include "save_data/savedata_store.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace p2_psp {
namespace {

namespace param {
constexpr std::uint32_t kMode = 0x30u;
constexpr std::uint32_t kOverwrite = 0x38u;
constexpr std::uint32_t kGameName = 0x3Cu;
constexpr std::uint32_t kSaveName = 0x4Cu;
constexpr std::uint32_t kSaveNameList = 0x60u;
constexpr std::uint32_t kFileName = 0x64u;
constexpr std::uint32_t kDataBuf = 0x74u;
constexpr std::uint32_t kDataBufSize = 0x78u;
constexpr std::uint32_t kDataSize = 0x7Cu;
constexpr std::uint32_t kTitle = 0x80u;
constexpr std::uint32_t kSavedataTitle = 0x100u;
constexpr std::uint32_t kDetail = 0x180u;
constexpr std::uint32_t kFocus = 0x5C8u;
constexpr std::uint32_t kMsFree = 0x5D0u;
constexpr std::uint32_t kMsData = 0x5D4u;
constexpr std::uint32_t kUtilityData = 0x5D8u;
constexpr std::uint32_t kKey = 0x5DCu;
} // namespace param

enum SavedataMode : std::uint32_t {
    kAutoLoad = 0,
    kAutoSave = 1,
    kLoad = 2,
    kSave = 3,
    kListLoad = 4,
    kListSave = 5,
    kListDelete = 6,
    kDelete = 7,
    kSizes = 8,
    kAutoDelete = 9,
    kSingleDelete = 10,
};

namespace save_result {
constexpr std::uint32_t kOk = 0u;
constexpr std::uint32_t kLoadNoData = 0x80110307u;
constexpr std::uint32_t kLoadBroken = 0x80110306u;
constexpr std::uint32_t kLoadParam = 0x80110308u;
constexpr std::uint32_t kDeleteNoData = 0x80110347u;
constexpr std::uint32_t kSaveAccessError = 0x80110385u;
constexpr std::uint32_t kSaveParam = 0x80110388u;
constexpr std::uint32_t kSizesNoData = 0x801103C7u;
} // namespace save_result

namespace msg {
constexpr std::uint32_t kMode = 0x34u;
constexpr std::uint32_t kErrorValue = 0x38u;
constexpr std::uint32_t kMessage = 0x3Cu;
constexpr std::uint32_t kOptions = 0x23Cu;
constexpr std::uint32_t kButtonPressed = 0x240u;
constexpr std::uint32_t kMinimumSize = 0x244u;
constexpr std::uint32_t kModeError = 0u;
constexpr std::uint32_t kOptionYesNo = 0x10u;
constexpr std::uint32_t kPressedYes = 1u;
} // namespace msg

constexpr std::uint32_t kClusterSize = 0x8000u;
constexpr std::uint32_t kFreeClusters = 0x8000u;

struct UtilityState {
    std::filesystem::path memory_stick;
    DialogLifecycle savedata_dialog;
    DialogLifecycle msg_dialog;
    DialogLifecycle install_dialog;
    DialogLifecycle screenshot_dialog;
};

UtilityState &util_state() {
    static UtilityState state;
    return state;
}

std::string save_name_at(const psprecomp::GuestMemory &memory, std::uint32_t address) {
    std::string name = read_cstring(memory, address, 20u);
    return name == "<>" ? std::string{} : name;
}

std::vector<std::string> save_name_list(const psprecomp::GuestMemory &memory, std::uint32_t list) {
    std::vector<std::string> names;
    if (list == 0u) return names;
    for (std::uint32_t i = 0; i < 64u; ++i) {
        const std::uint32_t entry = list + i * 20u;
        if (memory.load8(entry) == 0u) break;
        names.push_back(save_name_at(memory, entry));
    }
    return names;
}

std::filesystem::path save_folder(const std::string &game_name, const std::string &save_name) {
    return util_state().memory_stick / "PSP" / "SAVEDATA" / (game_name + save_name);
}

namespace psp_save = mhp3rd::savedata;

psp_save::SaveFiles psp_save_files(const psprecomp::GuestMemory &memory, std::uint32_t params,
    const std::string &game_name, const std::string &save_name, const std::string &file_name) {
    psp_save::SaveFiles files{game_name, save_name, file_name, std::nullopt};
    psp_save::Block key{};
    if (memory.load32(params) >= param::kKey + key.size()) {
        for (std::uint32_t i = 0; i < key.size(); ++i) key[i] = memory.load8(params + param::kKey + i);
        if (!psp_save::is_zero(key)) files.key = key;
    }
    return files;
}

bool valid_save_component(const std::string &value, bool allow_empty = false) {
    return (allow_empty || !value.empty()) && value != "." && value != ".." &&
        value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") == std::string::npos;
}

std::vector<std::uint8_t> read_guest(const psprecomp::GuestMemory &memory, std::uint32_t address, std::uint32_t size) {
    std::vector<std::uint8_t> bytes(size);
    for (std::uint32_t i = 0; i < size; ++i) bytes[i] = memory.load8(address + i);
    return bytes;
}

bool read_host_file(const std::filesystem::path &path, std::vector<std::uint8_t> &out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto sz = in.tellg();
    if (sz < 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    in.seekg(0);
    return !out.empty() ? static_cast<bool>(in.read(reinterpret_cast<char *>(out.data()), sz)) : true;
}

void write_size_string(psprecomp::GuestMemory &memory, std::uint32_t address, std::uint64_t kilobytes) {
    const std::string text = kilobytes >= 1024u * 1024u ? std::to_string(kilobytes / (1024u * 1024u)) + " GB"
        : kilobytes >= 1024u                            ? std::to_string(kilobytes / 1024u) + " MB"
                                                        : std::to_string(kilobytes) + " KB";
    write_cstring(memory, address, text, 8u);
}

std::uint32_t do_load(psprecomp::GuestMemory &memory, std::uint32_t params, const std::string &save_name) {
    const std::string game_name = read_cstring(memory, params + param::kGameName, 13u);
    const std::string file_name = read_cstring(memory, params + param::kFileName, 13u);
    const std::uint32_t buffer = memory.load32(params + param::kDataBuf);
    const std::uint32_t capacity = memory.load32(params + param::kDataBufSize);
    if (!valid_save_component(game_name) || !valid_save_component(save_name, true) ||
        !valid_save_component(file_name) || buffer == 0u) return save_result::kLoadParam;

    const std::filesystem::path folder = save_folder(game_name, save_name);
    const std::filesystem::path data_path = folder / file_name;
    std::vector<std::uint8_t> bytes;
    std::error_code ec;
    if (std::filesystem::is_regular_file(folder / "PARAM.SFO", ec)) {
        auto psp = psp_save::load_save(util_state().memory_stick,
            psp_save_files(memory, params, game_name, save_name, file_name));
        if (psp.status == psp_save::LoadStatus::NoData) return save_result::kLoadNoData;
        if (psp.status == psp_save::LoadStatus::Broken) {
            std::cerr << "[savedata] PSP save could not be loaded: " << psp.reason << '\n';
            return save_result::kLoadBroken;
        }
        bytes = std::move(psp.contents.data);
        write_cstring(memory, params + param::kTitle, psp.contents.title, 128u);
        write_cstring(memory, params + param::kSavedataTitle, psp.contents.savedata_title, 128u);
        write_cstring(memory, params + param::kDetail, psp.contents.detail, 1024u);
    } else {
        if (!read_host_file(data_path, bytes)) return save_result::kLoadNoData;
        std::ifstream meta(folder / ".p2_meta.txt");
        if (meta) {
            std::string title, savedata_title, detail;
            std::getline(meta, title);
            std::getline(meta, savedata_title);
            std::getline(meta, detail);
            write_cstring(memory, params + param::kTitle, title, 128u);
            write_cstring(memory, params + param::kSavedataTitle, savedata_title, 128u);
            write_cstring(memory, params + param::kDetail, detail, 1024u);
        }
    }

    const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(bytes.size(), capacity));
    memory.copy_in(buffer, std::span<const std::uint8_t>(bytes.data(), count));
    memory.store32(params + param::kDataSize, count);

    std::cerr << "[savedata] loaded " << count << " bytes from " << path_to_utf8(data_path) << "\n";
    return save_result::kOk;
}

std::uint32_t do_save(psprecomp::GuestMemory &memory, std::uint32_t params, const std::string &save_name) {
    const std::string game_name = read_cstring(memory, params + param::kGameName, 13u);
    const std::string file_name = read_cstring(memory, params + param::kFileName, 13u);
    const std::uint32_t buffer = memory.load32(params + param::kDataBuf);
    const std::uint32_t size = memory.load32(params + param::kDataSize);
    if (!valid_save_component(game_name) || !valid_save_component(save_name, true) ||
        !valid_save_component(file_name) || buffer == 0u) return save_result::kSaveParam;

    const std::filesystem::path folder = save_folder(game_name, save_name);
    std::error_code ec;
    if (std::filesystem::is_regular_file(folder / "PARAM.SFO", ec)) {
        psp_save::SaveContents contents;
        contents.data = read_guest(memory, buffer, size);
        contents.title = read_cstring(memory, params + param::kTitle, 128u);
        contents.savedata_title = read_cstring(memory, params + param::kSavedataTitle, 128u);
        contents.detail = read_cstring(memory, params + param::kDetail, 1024u);
        const auto files = psp_save_files(memory, params, game_name, save_name, file_name);
        std::string error;
        if (!psp_save::write_save(util_state().memory_stick, files, contents, error)) {
            std::cerr << "[savedata] PSP save could not be written: " << error << '\n';
            return save_result::kSaveAccessError;
        }
        return save_result::kOk;
    }
    std::filesystem::create_directories(folder, ec);
    const std::filesystem::path data_path = folder / file_name;
    const std::vector<std::uint8_t> bytes = read_guest(memory, buffer, size);
    std::ofstream out(data_path, std::ios::binary | std::ios::trunc);
    if (!out || (!bytes.empty() && !out.write(reinterpret_cast<const char *>(bytes.data()), bytes.size()))) {
        return save_result::kSaveAccessError;
    }
    std::ofstream meta(folder / ".p2_meta.txt", std::ios::trunc);
    if (meta) {
        meta << read_cstring(memory, params + param::kTitle, 128u) << "\n"
             << read_cstring(memory, params + param::kSavedataTitle, 128u) << "\n"
             << read_cstring(memory, params + param::kDetail, 1024u) << "\n";
    }
    std::cerr << "[savedata] saved " << size << " bytes to " << path_to_utf8(data_path) << "\n";
    return save_result::kOk;
}

std::uint32_t do_delete(psprecomp::GuestMemory &memory, std::uint32_t params, const std::string &save_name) {
    const std::string game_name = read_cstring(memory, params + param::kGameName, 13u);
    const std::filesystem::path folder = save_folder(game_name, save_name);
    std::error_code ec;
    if (!std::filesystem::exists(folder, ec)) return save_result::kDeleteNoData;
    std::filesystem::remove_all(folder, ec);
    return ec ? save_result::kDeleteNoData : save_result::kOk;
}

std::uint32_t do_sizes(psprecomp::GuestMemory &memory, std::uint32_t params) {
    std::uint32_t outcome = save_result::kOk;
    if (const std::uint32_t free_ptr = memory.load32(params + param::kMsFree); free_ptr != 0u) {
        memory.store32(free_ptr, kClusterSize);
        memory.store32(free_ptr + 4u, kFreeClusters);
        const std::uint64_t free_kb = static_cast<std::uint64_t>(kClusterSize) * kFreeClusters / 1024u;
        memory.store32(free_ptr + 8u, static_cast<std::uint32_t>(free_kb));
        write_size_string(memory, free_ptr + 12u, free_kb);
    }
    if (const std::uint32_t data = memory.load32(params + param::kMsData); data != 0u) {
        const std::string game_name = read_cstring(memory, data, 13u);
        const std::string save_name = save_name_at(memory, data + 16u);
        std::uint64_t bytes = 0u;
        std::error_code ec;
        const auto folder = save_folder(game_name, save_name);
        if (std::filesystem::is_directory(folder, ec)) {
            for (const auto &entry : std::filesystem::directory_iterator(folder, ec)) {
                if (entry.is_regular_file(ec)) bytes += entry.file_size(ec);
            }
        }
        const std::uint32_t info = data + 36u;
        const auto clusters = static_cast<std::uint32_t>((bytes + kClusterSize - 1u) / kClusterSize);
        memory.store32(info, clusters);
        memory.store32(info + 4u, static_cast<std::uint32_t>((bytes + 1023u) / 1024u));
        write_size_string(memory, info + 8u, (bytes + 1023u) / 1024u);
        memory.store32(info + 16u, static_cast<std::uint32_t>((bytes + 1023u) / 1024u));
        write_size_string(memory, info + 20u, (bytes + 1023u) / 1024u);
        if (bytes == 0u) outcome = save_result::kSizesNoData;
    }
    if (const std::uint32_t needed = memory.load32(params + param::kUtilityData); needed != 0u) {
        const std::uint64_t bytes = memory.load32(params + param::kDataSize) + 0x2000u;
        const auto clusters = static_cast<std::uint32_t>((bytes + kClusterSize - 1u) / kClusterSize);
        const std::uint64_t kb = static_cast<std::uint64_t>(clusters) * kClusterSize / 1024u;
        memory.store32(needed, clusters);
        memory.store32(needed + 4u, static_cast<std::uint32_t>(kb));
        write_size_string(memory, needed + 8u, kb);
        memory.store32(needed + 16u, static_cast<std::uint32_t>(kb));
        write_size_string(memory, needed + 20u, kb);
    }
    return outcome;
}

std::optional<std::string> pick_from_list(psprecomp::GuestMemory &memory, std::uint32_t params, bool must_exist) {
    const std::string game_name = read_cstring(memory, params + param::kGameName, 13u);
    const std::string file_name = read_cstring(memory, params + param::kFileName, 13u);
    const auto names = save_name_list(memory, memory.load32(params + param::kSaveNameList));
    for (const auto &name : names) {
        std::error_code ec;
        if (!must_exist || std::filesystem::is_regular_file(save_folder(game_name, name) / file_name, ec)) return name;
    }
    if (!must_exist) return save_name_at(memory, params + param::kSaveName);
    return std::nullopt;
}

std::uint32_t run_savedata(psprecomp::GuestMemory &memory, std::uint32_t params) {
    const std::uint32_t mode = memory.load32(params + param::kMode);
    const std::string save_name = save_name_at(memory, params + param::kSaveName);
    switch (mode) {
    case kAutoLoad:
    case kLoad:
        return do_load(memory, params, save_name);
    case kAutoSave:
    case kSave:
        return do_save(memory, params, save_name);
    case kListLoad: {
        const auto chosen = pick_from_list(memory, params, true);
        if (!chosen) return save_result::kLoadNoData;
        write_cstring(memory, params + param::kSaveName, *chosen, 20u);
        return do_load(memory, params, *chosen);
    }
    case kListSave: {
        const auto chosen = pick_from_list(memory, params, false);
        write_cstring(memory, params + param::kSaveName, *chosen, 20u);
        return do_save(memory, params, *chosen);
    }
    case kListDelete: {
        const auto chosen = pick_from_list(memory, params, true);
        if (!chosen) return save_result::kDeleteNoData;
        write_cstring(memory, params + param::kSaveName, *chosen, 20u);
        return do_delete(memory, params, *chosen);
    }
    case kDelete:
    case kAutoDelete:
    case kSingleDelete:
        return do_delete(memory, params, save_name);
    case kSizes:
        return do_sizes(memory, params);
    default:
        return save_result::kLoadParam;
    }
}

void bind_lifecycle(HleRegistrar &hle, DialogLifecycle &dialog, const char *get_status_name, std::uint32_t get_nid,
    const char *update_name, std::uint32_t update_nid, const char *shutdown_name, std::uint32_t shutdown_nid) {
    hle.bind("sceUtility", update_nid, update_name, [&dialog](Runtime &, AllegrexContext &ctx) {
        (void)dialog.poll();
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceUtility", get_nid, get_status_name,
        [&dialog](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, dialog.poll()); });
    hle.bind("sceUtility", shutdown_nid, shutdown_name, [&dialog](Runtime &, AllegrexContext &ctx) {
        if (!dialog.active()) {
            kernel().finish(ctx, kErrorUtilityInvalidStatus);
            return;
        }
        (void)dialog.shutdown();
        kernel().finish(ctx, 0u);
    });
}

} // namespace

void register_utility(HleRegistrar &hle, const std::filesystem::path &memory_stick) {
    util_state() = UtilityState{};
    util_state().memory_stick = memory_stick;

    hle.bind("sceUtility", 0x50C4CD57u, "sceUtilitySavedataInitStart", [](Runtime &rt, AllegrexContext &ctx) {
        auto &memory = rt.memory();
        const std::uint32_t params = arg(ctx, 0);
        const std::uint32_t outcome = run_savedata(memory, params);
        memory.store32(params + dialog_common::kResultOffset, outcome);
        util_state().savedata_dialog.start();
        kernel().finish(ctx, 0u);
    });
    bind_lifecycle(hle, util_state().savedata_dialog, "sceUtilitySavedataGetStatus", 0x8874DBE0u,
        "sceUtilitySavedataUpdate", 0xD4B95FFBu, "sceUtilitySavedataShutdownStart", 0x9790B33Cu);

    hle.bind("sceUtility", 0x2AD8E239u, "sceUtilityMsgDialogInitStart", [](Runtime &rt, AllegrexContext &ctx) {
        auto &memory = rt.memory();
        const std::uint32_t params = arg(ctx, 0);
        const std::uint32_t size = memory.load32(params + dialog_common::kSizeOffset);
        const std::uint32_t mode = memory.load32(params + msg::kMode);
        if (mode == msg::kModeError) {
            std::cerr << "[msgdialog] error " << psprecomp::hex32(memory.load32(params + msg::kErrorValue)) << "\n";
        } else {
            const std::uint32_t options = size >= msg::kMinimumSize ? memory.load32(params + msg::kOptions) : 0u;
            std::cerr << "[msgdialog] \"" << read_cstring(memory, params + msg::kMessage, 512u) << "\""
                      << ((options & msg::kOptionYesNo) != 0u ? " [yes/no -> yes]" : " [ok]") << "\n";
        }
        if (size >= msg::kMinimumSize) memory.store32(params + msg::kButtonPressed, msg::kPressedYes);
        memory.store32(params + dialog_common::kResultOffset, 0u);
        util_state().msg_dialog.start();
        kernel().finish(ctx, 0u);
    });
    bind_lifecycle(hle, util_state().msg_dialog, "sceUtilityMsgDialogGetStatus", 0x9A1C91D7u,
        "sceUtilityMsgDialogUpdate", 0x95FC253Bu, "sceUtilityMsgDialogShutdownStart", 0x67AF3428u);

    hle.bind("sceUtility", 0x24AC31EBu, "sceUtilityGamedataInstallInitStart", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 0) != 0u) rt.memory().store32(arg(ctx, 0) + dialog_common::kResultOffset, 0u);
        util_state().install_dialog.start();
        kernel().finish(ctx, 0u);
    });
    hle.bind("sceUtility", 0x180F7B62u, "sceUtilityGamedataInstallAbort", [](Runtime &, AllegrexContext &ctx) {
        (void)util_state().install_dialog.shutdown();
        kernel().finish(ctx, 0u);
    });
    bind_lifecycle(hle, util_state().install_dialog, "sceUtilityGamedataInstallGetStatus", 0xB57E95D9u,
        "sceUtilityGamedataInstallUpdate", 0x4AECD179u, "sceUtilityGamedataInstallShutdownStart", 0x32E32DCBu);

    hle.bind("sceUtility", 0x0251B134u, "sceUtilityScreenshotInitStart", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 0) != 0u) rt.memory().store32(arg(ctx, 0) + dialog_common::kResultOffset, 0u);
        util_state().screenshot_dialog.start();
        kernel().finish(ctx, 0u);
    });
    bind_lifecycle(hle, util_state().screenshot_dialog, "sceUtilityScreenshotGetStatus", 0xD81957B7u,
        "sceUtilityScreenshotUpdate", 0xAB083EA9u, "sceUtilityScreenshotShutdownStart", 0xF9E0008Cu);
}

void serialize_utility_state(BinaryWriter &out) {
    out.write_pod(util_state().savedata_dialog.status());
    out.write_pod(util_state().msg_dialog.status());
    out.write_pod(util_state().install_dialog.status());
    out.write_pod(util_state().screenshot_dialog.status());
}

bool deserialize_utility_state(BinaryReader &in) {
    std::uint32_t s0{}, s1{}, s2{}, s3{};
    if (!in.read_pod(s0) || !in.read_pod(s1) || !in.read_pod(s2) || !in.read_pod(s3)) return false;
    util_state().savedata_dialog.set_status(s0);
    util_state().msg_dialog.set_status(s1);
    util_state().install_dialog.set_status(s2);
    util_state().screenshot_dialog.set_status(s3);
    return true;
}

} // namespace p2_psp
