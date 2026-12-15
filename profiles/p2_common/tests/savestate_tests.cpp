#include "p2_savestate.hpp"

#include "p2_hle.hpp"
#include "p2_kernel.hpp"
#include "p2_sas_core.hpp"
#include "p2_sdl_host.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace p2_psp {

// Minimal headless host stubs for standalone save-state testing without linking SDL3/GPU shaders.
SdlHost &sdl_host() {
    alignas(SdlHost) static unsigned char raw[sizeof(SdlHost)]{};
    return *reinterpret_cast<SdlHost *>(raw);
}
PadSnapshot SdlHost::poll_input() { return PadSnapshot{}; }
bool SdlHost::quit_requested() const noexcept { return false; }
void SdlHost::present_frame(const psprecomp::GuestMemory &, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) {}
void SdlHost::queue_channel_audio(std::size_t, const std::int16_t *, std::size_t) {}

} // namespace p2_psp

namespace {

void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << "[savestate_tests] FAILED: " << message << "\n";
        std::exit(1);
    }
}

void test_rle_compression_roundtrip() {
    std::vector<std::uint8_t> raw(128u * 1024u, 0u);
    for (std::size_t i = 0; i < 4096u; ++i) {
        raw[1024u + i] = static_cast<std::uint8_t>((i * 37u) ^ 0x5Au);
    }
    for (std::size_t i = 0; i < 64u; ++i) {
        raw[70'000u + i] = 0xCCu;
    }

    const auto packed = p2_psp::compress_rle_blocks(raw);
    check(packed.size() < raw.size() / 4u, "sparse RAM buffer should compress well");

    std::vector<std::uint8_t> unpacked;
    check(p2_psp::decompress_rle_blocks(packed.data(), packed.size(), raw.size(), unpacked),
        "compressed stream should decompress");
    check(unpacked == raw, "decompressed payload must match original bytes");

    std::vector<std::uint8_t> wrong_size;
    check(!p2_psp::decompress_rle_blocks(packed.data(), packed.size(), raw.size() + 1u, wrong_size),
        "mismatched expected size must be rejected");
}

void test_full_runtime_capture_and_restore() {
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "p2_savestate_unit_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    psprecomp::Runtime rt(32u * 1024u * 1024u);
    p2_psp::kernel().install(rt, 0x08900000u, 0x08880000u, 0x0A000000u);

    p2_psp::gpu::GeState ge;
    p2_psp::gpu::note_vram_copy(0x04010000u, 0x04000000u, 0x400u);

    rt.cpu().set_gpr(4, 0x12345678u);
    rt.cpu().pc = 0x08812340u;
    rt.memory().store32(0x08901000u, 0xCAFEBABEu);
    rt.memory().store32(0x04000010u, 0xDEADBEEFu);

    const std::int32_t thid = p2_psp::kernel().create_thread("worker", 0x08820000u, 0x20u, 0x4000u, 0u, 0x08900000u);
    check(thid > 0, "create_thread should succeed");
    const std::int32_t blk = p2_psp::kernel().allocate_block("heap", 0u, 0x2000u, 0u);
    check(blk > 0, "allocate_block should succeed");

    p2_psp::audio::sas_core(0u).init(256u, 32u, 0u);
    p2_psp::audio::sas_core(0u).set_volume(3u, 0x123, 0x456);
    p2_psp::audio::sas_core(0u).key_on(3u);

    const fs::path state_path = tmp / "autosave.p2s";
    const fs::path backup_path = tmp / "autosave_prev.p2s";
    check(p2_psp::capture_savestate_file(rt, ge, "ULUS-10584", "p2is", state_path, &backup_path),
        "initial capture should succeed");

    const auto info = p2_psp::inspect_savestate_file(state_path);
    check(info.valid && info.disc_id == "ULUS10584" && info.profile_id == "p2is",
        "inspected header metadata must match");

    // Rotate backup on a second save.
    rt.memory().store32(0x08901004u, 0x55AA55AAu);
    check(p2_psp::capture_savestate_file(rt, ge, "ULUS-10584", "p2is", state_path, &backup_path),
        "second capture with backup rotation should succeed");
    check(fs::is_regular_file(backup_path, ec), "backup file must exist after rotation");

    // Mutate state heavily after saving.
    rt.cpu().set_gpr(4, 0u);
    rt.cpu().pc = 0u;
    rt.memory().store32(0x08901000u, 0u);
    rt.memory().store32(0x08901004u, 0u);
    rt.memory().store32(0x04000010u, 0u);
    p2_psp::audio::sas_core(0u).key_off(3u);
    p2_psp::kernel().free_block(blk);

    std::string err;
    check(!p2_psp::restore_savestate_file(rt, ge, "NPJH-50581", "p2ep", state_path, err),
        "mismatched disc/profile must fail cleanly");
    check(p2_psp::restore_savestate_file(rt, ge, "ULUS-10584", "p2is", state_path, err),
        "matching restore must succeed");
    check(rt.cpu().gpr[4] == 0x12345678u && rt.cpu().pc == 0x08812340u, "CPU registers and PC must restore");
    check(rt.memory().load32(0x08901000u) == 0xCAFEBABEu && rt.memory().load32(0x08901004u) == 0x55AA55AAu,
        "Guest RAM must restore");
    check(rt.memory().load32(0x04000010u) == 0xDEADBEEFu, "Guest VRAM must restore");
    check(p2_psp::kernel().find_thread(thid) != nullptr && p2_psp::kernel().find_block(blk) != nullptr,
        "Kernel thread and block allocations must restore");
    std::uint32_t copy_src = 0u, copy_dst = 0u;
    check(p2_psp::gpu::find_vram_copy(0x04010010u, copy_src, copy_dst) && copy_src == 0x04000000u,
        "GE VRAM copies must restore");

    // Corrupt a payload byte and verify integrity check rejects it.
    {
        std::fstream corrupt(state_path, std::ios::binary | std::ios::in | std::ios::out);
        corrupt.seekg(0, std::ios::end);
        const auto sz = corrupt.tellg();
        corrupt.seekp(static_cast<std::streamoff>(sz) - 4);
        const char bad = 0x7Fu;
        corrupt.write(&bad, 1);
    }
    check(!p2_psp::restore_savestate_file(rt, ge, "ULUS-10584", "p2is", state_path, err),
        "corrupted savestate file must be rejected by checksum");

    fs::remove_all(tmp, ec);
}

} // namespace

int main() {
    test_rle_compression_roundtrip();
    test_full_runtime_capture_and_restore();
    std::cout << "Save state & auto-save tests passed.\n";
    return 0;
}
