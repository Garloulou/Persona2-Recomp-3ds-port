#include "p2_frame_timing.hpp"
#include "p2_bootstrap.hpp"
#include "p2_discord_rpc.hpp"
#include "p2_hle.hpp"
#include "p2_kernel.hpp"
#include "p2_sdl_host.hpp"
#if defined(__3DS__)
#include "p2_3ds_host.hpp"
#endif

#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/runtime.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>
#if defined(__3DS__)
#endif

#if defined(P2_ANDROID_APP)
#include <SDL3/SDL_log.h>
#include <SDL3/SDL_system.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace psprecomp {
void register_generated_functions(Runtime &);
}

namespace p2_psp {
namespace {

#if defined(__3DS__)
struct CtrImportStub {
    std::uint32_t pc{};
    std::string library;
    std::uint32_t nid{};
};
std::vector<CtrImportStub> g_3ds_import_stubs;

void dispatch_3ds_import_stub(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    const auto it = std::lower_bound(g_3ds_import_stubs.begin(), g_3ds_import_stubs.end(), ctx.pc,
        [](const CtrImportStub &stub, std::uint32_t pc) noexcept { return stub.pc < pc; });
    if (it == g_3ds_import_stubs.end() || it->pc != ctx.pc) {
        rt.stop("Unknown 3DS import stub at " + psprecomp::hex32(ctx.pc));
        return;
    }
    const auto caller_context = psprecomp::capture_runtime_execution_context();
    const std::uint32_t import_pc = ctx.pc;
    const std::uint32_t return_address = ctx.gpr[31];
    rt.invoke_import(it->library, it->nid, ctx);
    if (!rt.stopped() && psprecomp::runtime_execution_context_matches(caller_context) &&
        ctx.pc == import_pc) {
        ctx.pc = return_address;
    }
}
#endif

constexpr std::string_view kBootPath = "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN";

[[maybe_unused]] std::filesystem::path executable_dir(const char *argv0) {
    if (argv0 == nullptr || argv0[0] == '\0') return {};
#if defined(__3DS__)
    return std::filesystem::path(argv0).parent_path();
#else
    std::error_code ec;
    const auto exe_path = std::filesystem::weakly_canonical(std::filesystem::path(argv0), ec);
    return ec ? std::filesystem::path(argv0).parent_path() : exe_path.parent_path();
#endif
}

[[maybe_unused]] std::filesystem::path discover_game_dir(const ProfileIdentity &identity, const std::filesystem::path &exe_dir) {
    const auto is_valid = [](const std::filesystem::path &dir) {
        std::error_code ec;
        return !dir.empty() && std::filesystem::is_regular_file(dir / "EBOOT.ELF", ec);
    };
    const std::filesystem::path profile_rel = std::filesystem::path("profiles") / identity.id / "game";
    const std::filesystem::path candidates[] = {
#if defined(__3DS__)
        std::filesystem::path("sdmc:/3ds") / identity.id / "game",
        std::filesystem::path("sdmc:/") / identity.id / "game",
        std::filesystem::path("romfs:/game"),
#else
        exe_dir / "game",
        exe_dir / ".." / "game",
        exe_dir / ".." / ".." / profile_rel,
        exe_dir / ".." / ".." / ".." / profile_rel,
        std::filesystem::current_path() / profile_rel,
        std::filesystem::current_path() / "game",
#endif
    };
    for (const auto &candidate : candidates) {
#if defined(__3DS__)
        if (is_valid(candidate)) return candidate;
#else
        std::error_code ec;
        const auto norm = std::filesystem::weakly_canonical(candidate, ec);
        if (is_valid(ec ? candidate : norm)) return ec ? candidate : norm;
#endif
    }
    return {};
}

void load_nids(psprecomp::Runtime &runtime, const std::filesystem::path &exe_dir,
    const std::filesystem::path &game_dir = {}, const std::filesystem::path &alt_dir = {}) {
    const std::filesystem::path candidates[] = {
        game_dir / "configs" / "nids.csv",
        game_dir / "nids.csv",
#if defined(__3DS__)
        std::filesystem::path("sdmc:/3ds/p2is/configs/nids.csv"),
        std::filesystem::path("romfs:/configs/nids.csv"),
#else
        exe_dir / "configs" / "nids.csv",
        alt_dir / "configs" / "nids.csv",
        exe_dir / ".." / ".." / ".." / "configs" / "nids.csv",
        std::filesystem::path("configs/nids.csv"),
#endif
#if defined(P2_DEFAULT_NIDS_CSV)
        std::filesystem::path(P2_DEFAULT_NIDS_CSV),
#endif
    };
    for (const auto &candidate : candidates) {
        std::error_code ec;
        if (!candidate.empty() && std::filesystem::is_regular_file(candidate, ec)) {
            runtime.nids().load_csv(candidate);
            return;
        }
    }
}

std::uint32_t load_image_end(const psprecomp::Elf32Image &elf) {
    std::uint64_t end = 0u;
    for (std::size_t i = 0; i < elf.segments().size(); ++i) {
        const auto &segment = elf.segments()[i];
        if (segment.type != 1u) continue;
        end = std::max<std::uint64_t>(end, elf.segment_runtime_address(i) + segment.memory_size);
    }
    return static_cast<std::uint32_t>(end);
}

std::uint32_t load_data_segment_start(const psprecomp::Elf32Image &elf) {
    // Second PT_LOAD holds writable .data/.bss; fallback skips typical EBOOT code space.
    int seen_load = 0;
    for (std::size_t i = 0; i < elf.segments().size(); ++i) {
        const auto &segment = elf.segments()[i];
        if (segment.type != 1u) continue;
        if (seen_load == 1) {
            return static_cast<std::uint32_t>(elf.segment_runtime_address(i));
        }
        ++seen_load;
    }
    return 0x08BD0000u;
}

std::uint64_t configured_max_dispatches(bool headless) {
    if (const char *env = std::getenv("P2_MAX_DISPATCHES"); env != nullptr && env[0] != '\0') {
        char *end = nullptr;
        const unsigned long long value = std::strtoull(env, &end, 0);
        if (end != env && *end == '\0') {
            return value == 0ull ? std::numeric_limits<std::uint64_t>::max() : static_cast<std::uint64_t>(value);
        }
    }
    return headless ? 5'000'000ull : std::numeric_limits<std::uint64_t>::max();
}

} // namespace

int run_bootstrap(const ProfileIdentity &identity, int argc, char **argv) {
#if defined(__3DS__)
    ctr_host_init_early();
    ctr_host_log("[3ds] Booting p2is...");
    ctr_host_log_mem();
#endif
#if defined(_WIN32)
    // With WIN32_EXECUTABLE, re-attach to parent console when invoked from a terminal without pipe redirection.
    if (GetStdHandle(STD_OUTPUT_HANDLE) == nullptr && AttachConsole(ATTACH_PARENT_PROCESS)) {
        std::FILE *dummy = nullptr;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
        freopen_s(&dummy, "CONOUT$", "w", stderr);
    }
#endif
#if defined(P2_ANDROID_APP)
    const char *internal_storage = SDL_GetAndroidInternalStoragePath();
    const char *external_storage = SDL_GetAndroidExternalStoragePath();
    const std::filesystem::path internal_dir = internal_storage != nullptr ? internal_storage : "";
    const std::filesystem::path external_dir = external_storage != nullptr ? external_storage : "";
    const std::filesystem::path exe_dir = !external_dir.empty() ? external_dir : internal_dir;
    const std::filesystem::path alt_storage_dir = !external_dir.empty() ? internal_dir : std::filesystem::path{};
#else
    const std::filesystem::path exe_dir = executable_dir(argc > 0 ? argv[0] : nullptr);
    const std::filesystem::path alt_storage_dir;
#endif
    bool smoke_only = std::getenv("P2_SMOKE") != nullptr;
    std::filesystem::path game_dir;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr || argv[i][0] == '\0') continue;
        if (std::string_view(argv[i]) == "--smoke") {
            smoke_only = true;
        } else if (game_dir.empty()) {
            game_dir = argv[i];
        }
    }
    if (game_dir.empty()) {
        if (const char *env_dir = std::getenv("P2_GAME_DIR"); env_dir != nullptr && env_dir[0] != '\0') {
            game_dir = env_dir;
        } else if (!smoke_only) {
#if defined(P2_ANDROID_APP)
            // Prefer internal files/game (ADB deploy) and fall back to app external files/game (USB MTP / file manager).
            for (const auto &base : {internal_dir, external_dir}) {
                if (base.empty()) continue;
                const auto candidate = base / "game";
                std::error_code ec;
                if (std::filesystem::is_regular_file(candidate / "EBOOT.ELF", ec)) {
                    game_dir = candidate;
                    break;
                }
            }
#else
            game_dir = discover_game_dir(identity, exe_dir);
#endif
        }
    }

#if defined(__3DS__)
    try {
    ctr_host_log("[3ds] Allocating Runtime (32 MiB)...");
#endif
    psprecomp::Runtime runtime(identity.ram_mb * 1024u * 1024u);
#if defined(__3DS__)
    ctr_host_log("[3ds] Loading NIDs...");
#endif
    load_nids(runtime, exe_dir, game_dir, alt_storage_dir);
#if !defined(__3DS__)
    psprecomp::register_generated_functions(runtime);
#endif

    std::cout << "[p2-psp] Profile: " << identity.id << " (" << identity.title << ")\n"
              << "[p2-psp] Disc ID: " << identity.disc_id << " | Save ID: " << identity.save_id
              << " | Sim Lock: " << identity.sim_hz << " Hz | Skip Install Data: "
              << (identity.skip_install_data ? "yes" : "no") << "\n"
              << "[p2-psp] Registered AOT functions: " << runtime.function_count() << "\n";

    if (smoke_only || game_dir.empty()) {
        const std::string msg = smoke_only
            ? "[p2-psp] Bootstrap smoke OK."
#if defined(P2_ANDROID_APP)
            : "[p2-psp] Place the prepared game in Android/data/<package>/files/game or app internal files/game.";
#else
            : "[p2-psp] No game_dir found (pass path to game folder or run scripts/prepare_game.ps1).";
#endif
        std::cout << msg << "\n";
#if defined(P2_ANDROID_APP)
        SDL_Log("%s", msg.c_str());
#endif
#if defined(_WIN32)
        if (!smoke_only && std::getenv("P2_HEADLESS") == nullptr && GetStdHandle(STD_OUTPUT_HANDLE) == nullptr) {
            MessageBoxA(nullptr, msg.c_str(), identity.title.c_str(), MB_OK | MB_ICONWARNING);
        }
#endif
#if defined(__3DS__)
        ctr_host_wait_exit();
        ctr_host_shutdown();
#endif
        return 0;
    }

    const std::filesystem::path elf_path = game_dir / "EBOOT.ELF";
    if (!std::filesystem::exists(elf_path)) {
        const std::string msg = "[p2-psp] Missing decrypted executable: " + elf_path.string();
        std::cerr << msg << "\n";
#if defined(_WIN32)
        if (std::getenv("P2_HEADLESS") == nullptr && GetStdHandle(STD_OUTPUT_HANDLE) == nullptr) {
            MessageBoxA(nullptr, msg.c_str(), identity.title.c_str(), MB_OK | MB_ICONERROR);
        }
#endif
#if defined(__3DS__)
        ctr_host_wait_exit();
        ctr_host_shutdown();
#endif
        return 1;
    }

    try {
        std::uint32_t entry_pc = 0u;
        std::uint32_t module_gp = 0u;
        std::uint32_t image_end = 0u;
        std::uint32_t data_seg_start = 0u;
        std::vector<psprecomp::PspImport> imports;
        bool has_module = false;
        {
#if defined(__3DS__)
            ctr_host_log("[3ds] Loading EBOOT.ELF...");
#endif
            const auto image = psprecomp::Elf32Image::from_file(elf_path);
#if defined(__3DS__)
            ctr_host_log("[3ds] Relocating EBOOT.ELF...");
#endif
            const auto stats = image.load_and_relocate(runtime.memory());
#if defined(__3DS__)
            ctr_host_log("[3ds] EBOOT.ELF loaded!");
#endif
            entry_pc = image.runtime_entry();
            image_end = load_image_end(image);
            data_seg_start = load_data_segment_start(image);
            std::cout << "[p2-psp] Loaded EBOOT.ELF: entry=0x" << std::hex << entry_pc
                      << std::dec << " segments=" << image.segments().size()
                      << " sections=" << image.sections().size()
                      << " relocs=" << stats.total << "\n";
#if defined(__3DS__)
            ctr_host_log("[3ds] Finding module info...");
#endif
            const auto module = image.find_module_info(runtime.memory());
            if (module) {
                has_module = true;
                module_gp = module->gp;
                imports = image.scan_imports(runtime.memory(), *module);
            }
        }
#if defined(__3DS__)
        ctr_host_log("[3ds] Registering AOT functions...");
        psprecomp::register_generated_functions(runtime);
        ctr_host_log("[3ds] AOT functions registered!");
        ctr_host_log_mem();
#endif
        runtime.set_game_root(game_dir);
#if defined(__3DS__)
        ctr_host_log("[3ds] Game root set.");
#endif
        if (runtime.function_count() == 0u) {
#if defined(__3DS__)
            ctr_host_log("[3ds] Running via Allegrex interpreter...");
#else
            std::cout << "[p2-psp] AOT corpus not generated yet (running stub). Run scripts/generate.ps1 next.\n";
            return 0;
#endif
        }

        const std::uint32_t user_end = 0x08000000u + identity.ram_mb * 1024u * 1024u;
#if defined(__3DS__)
        ctr_host_log("[3ds] Installing kernel...");
#endif
        kernel().install(runtime, module_gp, image_end, user_end);
#if defined(__3DS__)
        ctr_host_log("[3ds] Kernel installed, init host...");
#endif

        const bool headless = std::getenv("P2_HEADLESS") != nullptr;
        (void)sdl_host().initialize(identity.title, static_cast<double>(identity.sim_hz), runtime.memory(), headless,
            game_dir);
#if defined(__3DS__)
        ctr_host_log("[3ds] Host initialized, config cheats/saves...");
#endif
        sdl_host().configure_cheats(game_dir, identity.disc_id, data_seg_start);
        sdl_host().configure_savestates(&runtime, game_dir, identity.disc_id, identity.id);
        psprecomp::set_runtime_post_dispatch_hook(
            [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &, std::uint32_t, std::int32_t) {
                sdl_host().service_top_level_step(rt);
            });
        if (!headless) {
            discord_presence().start(identity.discord_app_id, identity.title, identity.discord_large_image);
        }

        HleRegistrar hle(runtime);
        register_sysmem(hle);
        register_threadman(hle);
        register_system(hle);
        register_io(hle, game_dir, game_dir / "disc.iso", game_dir / "ms0");
        register_media(hle);
        register_utility(hle, game_dir / "ms0");
        register_audio_codecs(hle);

        std::size_t stubbed = 0u;
        if (has_module) {
#if defined(__3DS__)
            g_3ds_import_stubs.clear();
            g_3ds_import_stubs.reserve(imports.size());
            for (const auto &import : imports) {
                if (!hle.bound(import.library, import.nid)) {
                    const std::string lib = import.library;
                    const std::uint32_t nid = import.nid;
                    const std::string name = runtime.nids().resolve(lib, nid).value_or(psprecomp::hex32(nid));
                    runtime.register_hle(lib, nid, [lib, name](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
                        const std::string msg = "[p2-hle-stub] " + lib + "::" + name +
                            " a0=" + psprecomp::hex32(ctx.gpr[4]) + " a1=" + psprecomp::hex32(ctx.gpr[5]);
                        log_once(lib + "::" + name, msg);
                        kernel().finish(ctx, 0u);
                    });
                    ++stubbed;
                }
                {
                    const std::string name = runtime.nids().resolve(import.library, import.nid)
                        .value_or(psprecomp::hex32(import.nid));
                    g_3ds_import_stubs.push_back(CtrImportStub{import.stub_address, import.library, import.nid});
                    runtime.register_function(import.stub_address, &dispatch_3ds_import_stub,
                        import.library + "::" + name);
                }
            }
            std::sort(g_3ds_import_stubs.begin(), g_3ds_import_stubs.end(),
                [](const CtrImportStub &a, const CtrImportStub &b) noexcept { return a.pc < b.pc; });
            runtime.nids() = psprecomp::NidRegistry{};
#else
            if (std::getenv("P2_STUB_TRACE") != nullptr) {
                for (const auto &import : imports) {
                    if (hle.bound(import.library, import.nid)) continue;
                    const std::string lib = import.library;
                    const std::uint32_t nid = import.nid;
                    const std::string name = runtime.nids().resolve(lib, nid).value_or(psprecomp::hex32(nid));
                    runtime.register_hle(lib, nid, [lib, name](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
                        log_once(lib + "::" + name, "[p2-hle-stub] " + lib + "::" + name +
                                " a0=" + psprecomp::hex32(ctx.gpr[4]) + " a1=" + psprecomp::hex32(ctx.gpr[5]) +
                                " ra=" + psprecomp::hex32(ctx.gpr[31]));
                        kernel().finish(ctx, 0u);
                    });
                    ++stubbed;
                }
            }
#endif
            std::cout << "[p2-psp] HLE imports: " << imports.size() << " total, " << hle.count()
                      << " registered, " << stubbed << " trace stubs\n";
#if defined(__3DS__)
            {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "[3ds] Imports: %zu total, %zu bound, %zu stubbed, %zu funcs",
                    imports.size(), hle.count(), stubbed, g_3ds_import_stubs.size());
                ctr_host_log(buf);
            }
#endif
        }
        std::vector<psprecomp::PspImport>().swap(imports);

        auto &ctx = runtime.cpu();
        auto &memory = runtime.memory();
        for (std::size_t i = 0; i < kBootPath.size(); ++i)
            memory.store8(kBootArgumentAddress + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(kBootPath[i]));
        memory.store8(kBootArgumentAddress + static_cast<std::uint32_t>(kBootPath.size()), 0u);
        ctx.set_gpr(4, static_cast<std::uint32_t>(kBootPath.size() + 1u));
        ctx.set_gpr(5, kBootArgumentAddress);
        kernel().start_loader_thread(ctx, entry_pc);
#if defined(P2_ANDROID_APP)
        SDL_Log("Persona 2 %s: starting compiled PSP code", identity.id.c_str());
#endif

        {
#if defined(__3DS__)
            ctr_host_log_mem();
            ctr_host_log("[3ds] Starting PSP execution...");
#endif
            const FrameTiming timing(TimingPhase::Guest);
            runtime.run(entry_pc, configured_max_dispatches(!sdl_host().active()));
        }
#if defined(__3DS__)
        if (!runtime.stop_reason().empty()) {
            std::string stop_msg = "[3ds] Stopped: " + runtime.stop_reason();
            ctr_host_log(stop_msg.c_str());
        } else {
            ctr_host_log("[3ds] runtime.run() finished cleanly.");
        }
        ctr_host_log(kernel().describe_threads().c_str());
#endif
        FrameTiming::report(headless, true);
        psprecomp::set_runtime_post_dispatch_hook(nullptr);
        sdl_host().shutdown();
        if (!runtime.stop_reason().empty()) {
            std::cout << "[p2-psp] Runtime stopped: " << runtime.stop_reason() << "\n";
        }
        std::cout << kernel().describe_threads() << "\n";
        runtime.report_hle_histogram();
#if defined(__3DS__)
        ctr_host_wait_exit();
        ctr_host_shutdown();
#endif
    } catch (const std::exception &ex) {
        psprecomp::set_runtime_post_dispatch_hook(nullptr);
        std::cerr << "[p2-psp] Bootstrap error: " << ex.what() << "\n";
#if defined(__3DS__)
        ctr_host_log(ex.what());
#endif
#if defined(P2_ANDROID_APP)
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Persona 2 bootstrap: %s", ex.what());
#endif
        std::cerr << kernel().describe_threads() << "\n";
#if defined(__3DS__)
        ctr_host_wait_exit();
        ctr_host_shutdown();
#else
        sdl_host().shutdown();
#endif
        return 1;
    }
#if defined(__3DS__)
    } catch (const std::exception &ex) {
        ctr_host_log(ex.what());
        ctr_host_wait_exit();
        ctr_host_shutdown();
        return 1;
    }
#endif
    return 0;
}

} // namespace p2_psp
