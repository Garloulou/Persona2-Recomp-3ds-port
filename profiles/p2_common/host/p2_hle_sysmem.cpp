#include "p2_hle.hpp"

#include "psprecomp/common.hpp"

#include <iostream>

namespace p2_psp {
namespace {

std::uint32_t as_unsigned(std::int32_t value) {
    return static_cast<std::uint32_t>(value);
}

std::string format_guest(const psprecomp::GuestMemory &memory, const AllegrexContext &ctx, const std::string &format) {
    std::string out;
    unsigned next = 1u;
    for (std::size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%' || i + 1 >= format.size()) {
            out.push_back(format[i]);
            continue;
        }
        std::size_t j = i + 1;
        while (j < format.size() && std::string_view("-+ #0123456789.lhz").find(format[j]) != std::string_view::npos)
            ++j;
        if (j >= format.size()) break;
        const char conversion = format[j];
        const std::uint32_t value = next < 8u ? arg(ctx, next) : 0u;
        switch (conversion) {
        case '%':
            out.push_back('%');
            break;
        case 'd':
        case 'i':
            out += std::to_string(static_cast<std::int32_t>(value));
            ++next;
            break;
        case 'u':
            out += std::to_string(value);
            ++next;
            break;
        case 'x':
        case 'X':
        case 'p':
            out += psprecomp::hex32(value);
            ++next;
            break;
        case 'c':
            out.push_back(static_cast<char>(value));
            ++next;
            break;
        case 's':
            out += read_cstring(memory, value, 256u);
            ++next;
            break;
        default:
            out += format.substr(i, j - i + 1);
            ++next;
            break;
        }
        i = j;
    }
    return out;
}

} // namespace

void register_sysmem(HleRegistrar &hle) {
    hle.add("SysMemUserForUser", "sceKernelAllocPartitionMemory", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string name = read_cstring(rt.memory(), arg(ctx, 1), 32u);
        kernel().finish(ctx, as_unsigned(kernel().allocate_block(name, arg(ctx, 2), arg(ctx, 3), arg(ctx, 4))));
    });
    hle.add("SysMemUserForUser", "sceKernelFreePartitionMemory", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().free_block(static_cast<SceUID>(arg(ctx, 0)))));
    });
    hle.add("SysMemUserForUser", "sceKernelGetBlockHeadAddr", [](Runtime &, AllegrexContext &ctx) {
        const MemoryBlock *block = kernel().find_block(static_cast<SceUID>(arg(ctx, 0)));
        kernel().finish(ctx, block != nullptr ? block->address : 0u);
    });
    hle.try_add("SysMemUserForUser", "sceKernelAllocMemoryBlock", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string name = read_cstring(rt.memory(), arg(ctx, 0), 32u);
        const std::uint32_t type = arg(ctx, 1);
        if (type > 1u) {
            kernel().finish(ctx, error::kIllegalMemblockType);
            return;
        }
        kernel().finish(ctx, as_unsigned(kernel().allocate_block(name, type, arg(ctx, 2), 0u)));
    });
    hle.try_add("SysMemUserForUser", "sceKernelGetMemoryBlockAddr", [](Runtime &rt, AllegrexContext &ctx) {
        const MemoryBlock *block = kernel().find_block(static_cast<SceUID>(arg(ctx, 0)));
        if (block == nullptr) {
            kernel().finish(ctx, error::kIllegalMemblock);
            return;
        }
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), block->address);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("SysMemUserForUser", "sceKernelFreeMemoryBlock", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().free_block(static_cast<SceUID>(arg(ctx, 0)))));
    });
    hle.try_add("SysMemUserForUser", "sceKernelMaxFreeMemSize",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kernel().free_memory()); });
    hle.bind("SysMemUserForUser", 0xF919F628u, "sceKernelTotalFreeMemSize",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, kernel().free_memory()); });

    const auto success = [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, 0u); };
    hle.add("SysMemUserForUser", "sceKernelSetCompilerVersion", success);
    hle.try_add("SysMemUserForUser", "sceKernelSetCompiledSdkVersion", success);
    if (!hle.try_add("SysMemUserForUser", "sceKernelSetCompiledSdkVersion603_605", success)) {
        hle.add_nid("SysMemUserForUser", 0x1B4217BCu, success);
    }
    hle.bind("SysMemUserForUser", 0x358CA1BBu, "sceKernelSetCompiledSdkVersion606", success);
    hle.add("SysMemUserForUser", "sceKernelPrintf", [](Runtime &rt, AllegrexContext &ctx) {
        std::cerr << "[guest] " << format_guest(rt.memory(), ctx, read_cstring(rt.memory(), arg(ctx, 0), 1024u));
        kernel().finish(ctx, 0u);
    });

    hle.add("sceSuspendForUser", "sceKernelPowerTick", success);
    hle.try_add("sceSuspendForUser", "sceKernelPowerLock", success);
    hle.try_add("sceSuspendForUser", "sceKernelPowerUnlock", success);
    hle.add("sceSuspendForUser", "sceKernelVolatileMemLock", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), kVolatileMemoryBase);
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), kVolatileMemorySize);
        kernel().finish(ctx, 0u);
    });
    hle.add("sceSuspendForUser", "sceKernelVolatileMemTryLock", [](Runtime &rt, AllegrexContext &ctx) {
        if (arg(ctx, 1) != 0u) rt.memory().store32(arg(ctx, 1), kVolatileMemoryBase);
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), kVolatileMemorySize);
        kernel().finish(ctx, 0u);
    });
    hle.add("sceSuspendForUser", "sceKernelVolatileMemUnlock", success);
}

} // namespace p2_psp
