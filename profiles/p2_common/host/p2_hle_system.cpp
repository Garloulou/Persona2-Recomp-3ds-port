#include "p2_hle.hpp"

#include "psprecomp/common.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <string>

namespace p2_psp {
namespace {

std::uint64_t boot_unix_us() {
    static const std::uint64_t value = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    return value;
}

std::uint64_t guest_unix_us() {
    return boot_unix_us() + kernel().now_us();
}

void success(Runtime &, AllegrexContext &ctx) {
    kernel().finish(ctx, 0u);
}

void register_utils(HleRegistrar &hle) {
    for (const char *name : {"sceKernelDcacheWritebackAll", "sceKernelDcacheWritebackInvalidateAll",
             "sceKernelDcacheInvalidateRange", "sceKernelDcacheWritebackRange", "sceKernelDcacheWritebackInvalidateRange",
             "sceKernelIcacheInvalidateAll", "sceKernelIcacheInvalidateRange", "sceKernelSetGPO"})
        hle.try_add("UtilsForUser", name, success);

    hle.try_add("UtilsForUser", "sceKernelLibcTime", [](Runtime &rt, AllegrexContext &ctx) {
        const auto seconds = static_cast<std::uint32_t>(guest_unix_us() / 1'000'000u);
        if (arg(ctx, 0) != 0u) rt.memory().store32(arg(ctx, 0), seconds);
        kernel().finish(ctx, seconds);
    });
    hle.try_add("UtilsForUser", "sceKernelLibcGettimeofday", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint64_t now = guest_unix_us();
        if (arg(ctx, 0) != 0u) {
            rt.memory().store32(arg(ctx, 0), static_cast<std::uint32_t>(now / 1'000'000u));
            rt.memory().store32(arg(ctx, 0) + 4u, static_cast<std::uint32_t>(now % 1'000'000u));
        }
        if (arg(ctx, 1) != 0u) {
            rt.memory().store32(arg(ctx, 1), 0u);
            rt.memory().store32(arg(ctx, 1) + 4u, 0u);
        }
        kernel().finish(ctx, 0u);
    });
    hle.try_add("UtilsForUser", "sceKernelLibcClock",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, static_cast<std::uint32_t>(kernel().now_us())); });
}

void register_process(HleRegistrar &hle) {
    hle.add("LoadExecForUser", "sceKernelRegisterExitCallback", success);
    hle.try_add("LoadExecForUser", "sceKernelExitGame", [](Runtime &rt, AllegrexContext &) {
        rt.stop("guest called sceKernelExitGame");
    });
    hle.try_add("StdioForUser", "sceKernelStdin", [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); });
    hle.try_add("StdioForUser", "sceKernelStdout", [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 1u); });
    hle.try_add("StdioForUser", "sceKernelStderr", [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 2u); });

    constexpr std::uint32_t kMainModuleId = 0x01000001u;
    hle.try_add("ModuleMgrForUser", "sceKernelGetModuleId",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kMainModuleId); });
    hle.try_add("ModuleMgrForUser", "sceKernelGetModuleIdByAddress",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kMainModuleId); });
    hle.try_add("ModuleMgrForUser", "sceKernelLoadModuleByID", [](Runtime &, AllegrexContext &ctx) {
        std::array<std::uint8_t, 0x100> header{};
        const std::size_t count = read_open_file(arg(ctx, 0), 0u, header.data(), header.size());
        std::string name = "unknown";
        for (std::size_t i = 0; i + 0x2Au < count; ++i) {
            if (std::memcmp(header.data() + i, "~PSP", 4u) != 0) continue;
            const char *text = reinterpret_cast<const char *>(header.data() + i + 0x0Au);
            const char *nul = static_cast<const char *>(std::memchr(text, '\0', 28u));
            name.assign(text, nul != nullptr ? static_cast<std::size_t>(nul - text) : 28u);
            break;
        }
        const auto uid = static_cast<std::uint32_t>(kernel().allocate_uid());
        log_once("module:" + name, "[module] loaded stock module " + name + " (HLE)");
        kernel().finish(ctx, uid);
    });
    for (const char *name : {"sceKernelStartModule", "sceKernelStopModule", "sceKernelUnloadModule"}) {
        hle.try_add("ModuleMgrForUser", name, [name](Runtime &, AllegrexContext &ctx) {
            log_once(std::string("module-op:") + name, std::string("[module] ") + name);
            kernel().finish(ctx, arg(ctx, 0));
        });
    }
    hle.try_add("ModuleMgrForUser", "sceKernelStopUnloadSelfModuleWithStatus", [](Runtime &, AllegrexContext &ctx) {
        kernel().exit_current_thread(ctx, static_cast<std::int32_t>(arg(ctx, 1)), true);
    });
}

void register_interrupts(HleRegistrar &hle) {
    hle.try_add("InterruptManager", "sceKernelRegisterSubIntrHandler", [](Runtime &, AllegrexContext &ctx) {
        auto &handler = kernel().sub_interrupts[arg(ctx, 0)][arg(ctx, 1)];
        handler.handler = arg(ctx, 2);
        handler.argument = arg(ctx, 3);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("InterruptManager", "sceKernelReleaseSubIntrHandler", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(
            ctx, kernel().sub_interrupts[arg(ctx, 0)].erase(arg(ctx, 1)) != 0u ? 0u : error::kIllegalArgument);
    });
    hle.try_add("InterruptManager", "sceKernelEnableSubIntr", [](Runtime &, AllegrexContext &ctx) {
        auto &handlers = kernel().sub_interrupts[arg(ctx, 0)];
        const auto found = handlers.find(arg(ctx, 1));
        if (found != handlers.end()) found->second.enabled = true;
        kernel().finish(ctx, found != handlers.end() ? 0u : error::kIllegalArgument);
    });
    hle.try_add("InterruptManager", "sceKernelDisableSubIntr", [](Runtime &, AllegrexContext &ctx) {
        auto &handlers = kernel().sub_interrupts[arg(ctx, 0)];
        const auto found = handlers.find(arg(ctx, 1));
        if (found != handlers.end()) found->second.enabled = false;
        kernel().finish(ctx, found != handlers.end() ? 0u : error::kIllegalArgument);
    });
}

void register_platform(HleRegistrar &hle) {
    hle.try_add("scePower", "scePowerRegisterCallback", [](Runtime &, AllegrexContext &ctx) {
        constexpr std::uint32_t kAcPower = 0x00001000u;
        constexpr std::uint32_t kBatteryExists = 0x00000080u;
        constexpr std::uint32_t kBatteryPower = 0x00000004u;
        kernel().notify_callback(static_cast<SceUID>(arg(ctx, 1)), kAcPower | kBatteryExists | kBatteryPower);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("scePower", "scePowerSetClockFrequency630", success);

    hle.bind("sceRtc", 0x6FF40ACCu, "sceRtcGetCurrentTick", [](Runtime &rt, AllegrexContext &ctx) {
        constexpr std::uint64_t kEpochOffsetUs = 62'135'596'800ULL * 1'000'000ULL;
        if (arg(ctx, 0) != 0u) store64(rt.memory(), arg(ctx, 0), kEpochOffsetUs + guest_unix_us());
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceRtc", "sceRtcGetCurrentClockLocalTime", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint64_t now = guest_unix_us();
        const auto seconds = static_cast<std::time_t>(now / 1'000'000u);
        std::tm tm{};
#if defined(_WIN32)
        localtime_s(&tm, &seconds);
#else
        localtime_r(&seconds, &tm);
#endif
        auto &memory = rt.memory();
        const std::uint32_t out = arg(ctx, 0);
        memory.store16(out, static_cast<std::uint16_t>(tm.tm_year + 1900));
        memory.store16(out + 2u, static_cast<std::uint16_t>(tm.tm_mon + 1));
        memory.store16(out + 4u, static_cast<std::uint16_t>(tm.tm_mday));
        memory.store16(out + 6u, static_cast<std::uint16_t>(tm.tm_hour));
        memory.store16(out + 8u, static_cast<std::uint16_t>(tm.tm_min));
        memory.store16(out + 10u, static_cast<std::uint16_t>(tm.tm_sec));
        memory.store32(out + 12u, static_cast<std::uint32_t>(now % 1'000'000u));
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceImpose", "sceImposeSetLanguageMode", success);
    hle.try_add("sceUtility", "sceUtilityGetSystemParamInt", [](Runtime &rt, AllegrexContext &ctx) {
        std::uint32_t value = 0u;
        switch (arg(ctx, 0)) {
        case 2u:
            value = 1u;
            break;
        case 4u:
            value = 0u;
            break;
        case 5u:
            value = 0u;
            break;
        case 8u:
            value = 1u; // language: English for US Innocent Sin
            break;
        case 9u:
            value = 1u; // confirm button: Cross (Western US)
            break;
        default:
            break;
        }
        rt.memory().store32(arg(ctx, 1), value);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("sceUtility", "sceUtilityLoadModule", success);
    hle.try_add("sceUtility", "sceUtilityUnloadModule", success);
}

} // namespace

void register_system(HleRegistrar &hle) {
    register_utils(hle);
    register_process(hle);
    register_interrupts(hle);
    register_platform(hle);
}

} // namespace p2_psp
