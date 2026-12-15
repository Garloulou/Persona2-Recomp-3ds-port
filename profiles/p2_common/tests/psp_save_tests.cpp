#include "p2_hle.hpp"
#include "save_data/savedata_crypto.hpp"
#include "save_data/savedata_store.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
namespace saves = mhp3rd::savedata;
using namespace p2_psp;
constexpr std::uint32_t kParams = 0x08810000u;
constexpr std::uint32_t kData = 0x08811000u;

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

void test_psp_file_hash_uses_zero_padding() {
    std::vector<std::uint8_t> ciphertext(32u, 0xA5u);
    const saves::Block key{0x23u};
    std::fill(ciphertext.begin() + 24, ciphertext.end(), 0u);
    const auto expected = saves::data_file_hash(ciphertext, saves::CryptMode::Mode5, &key);
    ciphertext.resize(24u);
    require(saves::data_file_hash(ciphertext, saves::CryptMode::Mode5, &key) == expected,
        "authenticate the stored unaligned PSP ciphertext with zero padding");
    ciphertext.back() ^= 1u;
    require(saves::data_file_hash(ciphertext, saves::CryptMode::Mode5, &key) != expected,
        "reject modified ciphertext");
}

void test_load(const fs::path &stick, const std::string &game, const std::string &file) {
    psprecomp::Runtime runtime;
    HleRegistrar hle(runtime);
    register_utility(hle, stick);
    auto &memory = runtime.memory();
    auto &cpu = runtime.cpu();
    cpu.set_gpr(4, kParams);
    memory.store32(kParams, 0x600);
    memory.store32(kParams + 0x30, 2);
    write_cstring(memory, kParams + 0x3C, game, 13);
    write_cstring(memory, kParams + 0x4C, "0000", 20);
    write_cstring(memory, kParams + 0x64, file, 13);
    memory.store32(kParams + 0x74, kData);
    memory.store32(kParams + 0x78, 16);

    saves::Block key{};
    key[0] = 0x23;
    memory.store8(kParams + 0x5DC, key[0]);
    const saves::SaveFiles files{game, "0000", file, key};
    saves::SaveContents contents;
    contents.title = "Synthetic PSP save";
    contents.data.assign(16, 0xA5);
    std::string error;
    require(saves::write_save(stick, files, contents, error), "create encrypted PSP-style fixture");

    const auto request = [&] {
        runtime.invoke_import("sceUtility", 0x50C4CD57u, cpu);
        return memory.load32(kParams + 0x1C);
    };
    require(request() == 0, "load encrypted PSP data through HLE");
    require(memory.load32(kData) == 0xA5A5A5A5u, "decrypt using guest key");
    require(read_cstring(memory, kParams + 0x80) == contents.title, "read PARAM.SFO metadata");
    memory.store8(kParams + 0x5DC, 0x44);
    require(request() == 0x80110306u, "reject encrypted data with mismatched key");

    memory.store8(kParams + 0x5DC, key[0]);
    memory.store32(kParams + 0x30, 3);
    memory.store32(kParams + 0x7C, 16);
    memory.store8(kData, 0x5A);
    require(request() == 0, "write to imported PSP slot");
    const auto saved = saves::load_save(stick, files);
    require(saved.status == saves::LoadStatus::Ok && saved.contents.data.front() == 0x5A,
        "re-saved PSP slot still decrypts");

    write_cstring(memory, kParams + 0x4C, "0001", 20);
    const auto legacy = saves::savedata_root(stick) / (game + "0001");
    fs::create_directory(legacy);
    std::ofstream(legacy / file, std::ios::binary).put('L');
    memory.store32(kParams + 0x30, 2);
    require(request() == 0 && memory.load8(kData) == 'L', "keep loading legacy plaintext saves");
}

} // namespace

int main() {
    const auto stick = fs::temp_directory_path() /
        ("p2-save-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(stick)) return 1;
    int result = 0;
    try {
        test_psp_file_hash_uses_zero_padding();
        test_load(stick, "ULUS10584", "P2PTUMI.SAV");
        test_load(stick, "ULJM06081", "P2PBATU.SAV");
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    fs::remove_all(stick);
    return result;
}
