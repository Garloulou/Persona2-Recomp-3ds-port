#include "p2_hle.hpp"

#include "psprecomp/common.hpp"

namespace p2_psp {
namespace {

constexpr std::uint32_t kEventFlagWaitMulti = 0x200u;
constexpr std::uint32_t kMutexAttrRecursive = 0x200u;

std::int32_t as_signed(std::uint32_t value) {
    return static_cast<std::int32_t>(value);
}
std::uint32_t as_unsigned(std::int32_t value) {
    return static_cast<std::uint32_t>(value);
}

void register_threads(HleRegistrar &hle) {
    hle.add("ThreadManForUser", "sceKernelCreateThread", [](Runtime &rt, AllegrexContext &ctx) {
        const std::string name = read_cstring(rt.memory(), arg(ctx, 0), 32u);
        kernel().finish(ctx,
            as_unsigned(kernel().create_thread(name, arg(ctx, 1), arg(ctx, 2), arg(ctx, 3), arg(ctx, 4), ctx.gpr[28])));
    });
    hle.add("ThreadManForUser", "sceKernelStartThread", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().start_thread(ctx, as_signed(arg(ctx, 0)), arg(ctx, 1), arg(ctx, 2))));
    });
    hle.try_add("ThreadManForUser", "sceKernelExitThread",
        [](Runtime &, AllegrexContext &ctx) { kernel().exit_current_thread(ctx, as_signed(arg(ctx, 0)), false); });
    hle.add("ThreadManForUser", "sceKernelExitDeleteThread",
        [](Runtime &, AllegrexContext &ctx) { kernel().exit_current_thread(ctx, as_signed(arg(ctx, 0)), true); });
    hle.try_add("ThreadManForUser", "sceKernelDeleteThread", [](Runtime &, AllegrexContext &ctx) {
        const SceUID uid = as_signed(arg(ctx, 0));
        kernel().finish(
            ctx, uid == kernel().current_uid() ? error::kNotDormant : as_unsigned(kernel().delete_thread(uid)));
    });
    hle.try_add("ThreadManForUser", "sceKernelTerminateThread", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().terminate_thread(ctx, as_signed(arg(ctx, 0)), false)));
    });
    hle.try_add("ThreadManForUser", "sceKernelTerminateDeleteThread", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().terminate_thread(ctx, as_signed(arg(ctx, 0)), true)));
    });
    const auto wait_thread_end = [](Runtime &, AllegrexContext &ctx, bool cb) {
        if (cb) (void)kernel().deliver_callbacks();
        const SceUID uid = as_signed(arg(ctx, 0));
        Thread *target = kernel().find_thread(uid);
        if (target == nullptr) {
            kernel().finish(ctx, error::kUnknownThid);
            return;
        }
        if (uid == kernel().current_uid()) {
            kernel().finish(ctx, error::kIllegalThid);
            return;
        }
        if (target->status == ThreadStatus::Dormant || target->status == ThreadStatus::Dead) {
            kernel().finish(ctx, 0u);
            return;
        }
        WaitState wait{};
        wait.type = WaitType::ThreadEnd;
        wait.object = uid;
        wait.timeout_address = arg(ctx, 1);
        kernel().block(ctx, wait, 0u);
    };
    hle.add("ThreadManForUser", "sceKernelWaitThreadEnd",
        [wait_thread_end](Runtime &rt, AllegrexContext &ctx) { wait_thread_end(rt, ctx, false); });
    hle.bind("ThreadManForUser", 0x840E8133u, "sceKernelWaitThreadEndCB",
        [wait_thread_end](Runtime &rt, AllegrexContext &ctx) { wait_thread_end(rt, ctx, true); });

    const auto get_thread_id = [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().current_uid()));
    };
    hle.add("ThreadManForUser", "sceKernelGetThreadId", get_thread_id);
    hle.try_add("Kernel_Library", "sceKernelGetThreadId", get_thread_id);
    hle.try_add("ThreadManForUser", "sceKernelGetThreadCurrentPriority", [](Runtime &, AllegrexContext &ctx) {
        const Thread *thread = kernel().current_thread();
        kernel().finish(ctx, thread != nullptr ? thread->priority : 0u);
    });
    hle.try_add("ThreadManForUser", "sceKernelChangeThreadPriority", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, as_unsigned(kernel().change_priority(ctx, as_signed(arg(ctx, 0)), arg(ctx, 1))));
    });
    hle.add("ThreadManForUser", "sceKernelChangeCurrentThreadAttr", [](Runtime &, AllegrexContext &ctx) {
        if (Thread *thread = kernel().current_thread())
            thread->attributes = (thread->attributes & ~arg(ctx, 0)) | arg(ctx, 1);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("ThreadManForUser", "sceKernelGetThreadExitStatus", [](Runtime &, AllegrexContext &ctx) {
        const Thread *thread = kernel().find_thread(as_signed(arg(ctx, 0)));
        if (thread == nullptr)
            kernel().finish(ctx, error::kUnknownThid);
        else if (thread->status != ThreadStatus::Dormant)
            kernel().finish(ctx, error::kNotDormant);
        else
            kernel().finish(ctx, as_unsigned(thread->exit_status));
    });
    hle.bind("ThreadManForUser", 0x17C1684Eu, "sceKernelReferThreadStatus", [](Runtime &rt, AllegrexContext &ctx) {
        const SceUID arg_uid = as_signed(arg(ctx, 0));
        const SceUID uid = arg_uid == 0 ? kernel().current_uid() : arg_uid;
        const Thread *thread = kernel().find_thread(uid);
        if (thread == nullptr) {
            kernel().finish(ctx, error::kUnknownThid);
            return;
        }
        const std::uint32_t out = arg(ctx, 1);
        if (out != 0u) {
            const std::uint32_t sz = std::min<std::uint32_t>(rt.memory().load32(out), 108u);
            for (std::uint32_t i = 4u; i < sz; ++i) rt.memory().store8(out + i, 0u);
            if (sz >= 36u) write_cstring(rt.memory(), out + 4u, thread->name, 32u);
            if (sz >= 40u) rt.memory().store32(out + 36u, thread->attributes);
            std::uint32_t psp_status = 0x10u; // Stopped/Dormant
            if (thread->status == ThreadStatus::Running) psp_status = 0x01u;
            else if (thread->status == ThreadStatus::Ready) psp_status = 0x02u;
            else if (thread->status == ThreadStatus::Waiting) psp_status = 0x04u;
            else if (thread->status == ThreadStatus::Dead) psp_status = 0x20u;
            if (sz >= 44u) rt.memory().store32(out + 40u, psp_status);
            if (sz >= 48u) rt.memory().store32(out + 44u, thread->entry);
            if (sz >= 52u) rt.memory().store32(out + 48u, thread->stack_bottom);
            if (sz >= 56u) rt.memory().store32(out + 52u, thread->stack_size);
            if (sz >= 60u) rt.memory().store32(out + 56u, thread->gp);
            if (sz >= 64u) rt.memory().store32(out + 60u, thread->initial_priority);
            if (sz >= 68u) rt.memory().store32(out + 64u, thread->priority);
            if (sz >= 72u) rt.memory().store32(out + 68u, static_cast<std::uint32_t>(thread->wait.type));
            if (sz >= 76u) rt.memory().store32(out + 72u, as_unsigned(thread->wait.object));
            if (sz >= 80u) rt.memory().store32(out + 76u, thread->wakeup_count);
            if (sz >= 84u) rt.memory().store32(out + 80u, as_unsigned(thread->exit_status));
        }
        kernel().finish(ctx, 0u);
    });

    const auto sleep_cb = [](Runtime &, AllegrexContext &ctx) {
        Thread *thread = kernel().current_thread();
        (void)kernel().deliver_callbacks();
        if (thread != nullptr && thread->wakeup_count != 0u) {
            --thread->wakeup_count;
            kernel().finish(ctx, 0u);
            return;
        }
        WaitState wait{};
        wait.type = WaitType::Sleep;
        kernel().block(ctx, wait, 0u);
    };
    const auto sleep = [](Runtime &, AllegrexContext &ctx) {
        Thread *thread = kernel().current_thread();
        if (thread != nullptr && thread->wakeup_count != 0u) {
            --thread->wakeup_count;
            kernel().finish(ctx, 0u);
            return;
        }
        WaitState wait{};
        wait.type = WaitType::Sleep;
        kernel().block(ctx, wait, 0u);
    };
    hle.try_add("ThreadManForUser", "sceKernelSleepThread", sleep);
    hle.try_add("ThreadManForUser", "sceKernelSleepThreadCB", sleep_cb);
    hle.try_add("ThreadManForUser", "sceKernelWakeupThread", [](Runtime &, AllegrexContext &ctx) {
        Thread *thread = kernel().find_thread(as_signed(arg(ctx, 0)));
        if (thread == nullptr) {
            kernel().finish(ctx, error::kUnknownThid);
            return;
        }
        if (trace_sync()) log_sync("WakeupThread " + std::to_string(thread->uid) + " " + thread->name);
        if (thread->status == ThreadStatus::Waiting && thread->wait.type == WaitType::Sleep)
            kernel().wake(*thread, 0u);
        else
            ++thread->wakeup_count;
        kernel().finish(ctx, 0u);
    });

    hle.add("ThreadManForUser", "sceKernelDelayThread",
        [](Runtime &, AllegrexContext &ctx) { kernel().delay_current(ctx, arg(ctx, 0)); });
    hle.add("ThreadManForUser", "sceKernelDelayThreadCB", [](Runtime &, AllegrexContext &ctx) {
        (void)kernel().deliver_callbacks();
        kernel().delay_current(ctx, arg(ctx, 0));
    });

    hle.try_add("ThreadManForUser", "sceKernelSuspendDispatchThread", [](Runtime &, AllegrexContext &ctx) {
        const bool was_enabled = kernel().dispatch_enabled();
        kernel().set_dispatch_enabled(false);
        kernel().finish(ctx, was_enabled ? 1u : 0u);
    });
    hle.try_add("ThreadManForUser", "sceKernelResumeDispatchThread", [](Runtime &, AllegrexContext &ctx) {
        kernel().set_dispatch_enabled(arg(ctx, 0) != 0u);
        kernel().finish(ctx, 0u);
    });
}

void register_time(HleRegistrar &hle) {
    hle.add("ThreadManForUser", "sceKernelGetSystemTime", [](Runtime &rt, AllegrexContext &ctx) {
        store64(rt.memory(), arg(ctx, 0), kernel().now_us());
        kernel().finish(ctx, 0u);
    });
    hle.add("ThreadManForUser", "sceKernelGetSystemTimeWide",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish64(ctx, kernel().now_us()); });
    hle.add("ThreadManForUser", "sceKernelGetSystemTimeLow",
        [](Runtime &, AllegrexContext &ctx) { kernel().finish(ctx, static_cast<std::uint32_t>(kernel().now_us())); });
    hle.add("ThreadManForUser", "sceKernelSysClock2USecWide", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint64_t clock = arg64(ctx, 0);
        if (arg(ctx, 2) != 0u) rt.memory().store32(arg(ctx, 2), static_cast<std::uint32_t>(clock / 1'000'000u));
        if (arg(ctx, 3) != 0u) rt.memory().store32(arg(ctx, 3), static_cast<std::uint32_t>(clock % 1'000'000u));
        kernel().finish(ctx, 0u);
    });
}

void register_semaphores(HleRegistrar &hle) {
    hle.add("ThreadManForUser", "sceKernelCreateSema", [](Runtime &rt, AllegrexContext &ctx) {
        const auto initial = as_signed(arg(ctx, 2));
        const auto maximum = as_signed(arg(ctx, 3));
        if (maximum <= 0 || initial < 0 || initial > maximum) {
            kernel().finish(ctx, error::kIllegalCount);
            return;
        }
        const SceUID uid = kernel().allocate_uid();
        kernel().semaphores[uid] =
            Semaphore{read_cstring(rt.memory(), arg(ctx, 0), 32u), arg(ctx, 1), initial, maximum, {}};
        kernel().finish(ctx, as_unsigned(uid));
    });
    hle.add("ThreadManForUser", "sceKernelDeleteSema", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().semaphores.find(as_signed(arg(ctx, 0)));
        if (found == kernel().semaphores.end()) {
            kernel().finish(ctx, error::kUnknownSemid);
            return;
        }
        kernel().cancel_waiters(found->second.waiters, error::kWaitDelete);
        kernel().semaphores.erase(found);
        kernel().finish(ctx, 0u);
    });
    hle.add("ThreadManForUser", "sceKernelSignalSema", [](Runtime &, AllegrexContext &ctx) {
        const SceUID uid = as_signed(arg(ctx, 0));
        auto found = kernel().semaphores.find(uid);
        if (found == kernel().semaphores.end()) {
            kernel().finish(ctx, error::kUnknownSemid);
            return;
        }
        const auto signal = as_signed(arg(ctx, 1));
        if (found->second.count + signal - static_cast<std::int32_t>(found->second.waiters.size()) >
            found->second.max_count) {
            kernel().finish(ctx, error::kSemaOverflow);
            return;
        }
        found->second.count += signal;
        kernel().release_semaphore_waiters(uid);
        kernel().finish(ctx, 0u);
    });
    const auto wait_sema = [](Runtime &, AllegrexContext &ctx, bool cb) {
        if (cb) (void)kernel().deliver_callbacks();
        const SceUID uid = as_signed(arg(ctx, 0));
        auto found = kernel().semaphores.find(uid);
        const auto wanted = as_signed(arg(ctx, 1));
        if (found == kernel().semaphores.end()) {
            kernel().finish(ctx, error::kUnknownSemid);
            return;
        }
        if (wanted <= 0 || wanted > found->second.max_count) {
            kernel().finish(ctx, error::kIllegalCount);
            return;
        }
        Semaphore &sema = found->second;
        if (sema.waiters.empty() && sema.count >= wanted) {
            sema.count -= wanted;
            kernel().finish(ctx, 0u);
            return;
        }
        sema.waiters.push_back(kernel().current_uid());
        WaitState wait{};
        wait.type = WaitType::Semaphore;
        wait.object = uid;
        wait.value = static_cast<std::uint32_t>(wanted);
        wait.timeout_address = arg(ctx, 2);
        kernel().block(ctx, wait, 0u);
    };
    hle.add("ThreadManForUser", "sceKernelWaitSema",
        [wait_sema](Runtime &rt, AllegrexContext &ctx) { wait_sema(rt, ctx, false); });
    hle.bind("ThreadManForUser", 0x6D212BACu, "sceKernelWaitSemaCB",
        [wait_sema](Runtime &rt, AllegrexContext &ctx) { wait_sema(rt, ctx, true); });
    hle.try_add("ThreadManForUser", "sceKernelPollSema", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().semaphores.find(as_signed(arg(ctx, 0)));
        const auto wanted = as_signed(arg(ctx, 1));
        if (found == kernel().semaphores.end())
            kernel().finish(ctx, error::kUnknownSemid);
        else if (wanted <= 0)
            kernel().finish(ctx, error::kIllegalCount);
        else if (found->second.waiters.empty() && found->second.count >= wanted) {
            found->second.count -= wanted;
            kernel().finish(ctx, 0u);
        } else {
            kernel().finish(ctx, error::kSemaZero);
        }
    });
}

void register_event_flags(HleRegistrar &hle) {
    hle.add("ThreadManForUser", "sceKernelCreateEventFlag", [](Runtime &rt, AllegrexContext &ctx) {
        const SceUID uid = kernel().allocate_uid();
        kernel().event_flags[uid] =
            EventFlag{read_cstring(rt.memory(), arg(ctx, 0), 32u), arg(ctx, 1), arg(ctx, 2), {}};
        if (trace_sync()) log_sync("CreateEventFlag " + std::to_string(uid) + " " + kernel().event_flags[uid].name);
        kernel().finish(ctx, as_unsigned(uid));
    });
    hle.add("ThreadManForUser", "sceKernelDeleteEventFlag", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().event_flags.find(as_signed(arg(ctx, 0)));
        if (found == kernel().event_flags.end()) {
            kernel().finish(ctx, error::kUnknownEvfid);
            return;
        }
        kernel().cancel_waiters(found->second.waiters, error::kWaitDelete);
        kernel().event_flags.erase(found);
        kernel().finish(ctx, 0u);
    });
    hle.add("ThreadManForUser", "sceKernelSetEventFlag", [](Runtime &, AllegrexContext &ctx) {
        const SceUID uid = as_signed(arg(ctx, 0));
        auto found = kernel().event_flags.find(uid);
        if (found == kernel().event_flags.end()) {
            kernel().finish(ctx, error::kUnknownEvfid);
            return;
        }
        found->second.pattern |= arg(ctx, 1);
        if (trace_sync())
            log_sync("SetEventFlag " + std::to_string(uid) + " " + found->second.name +
                " bits=" + psprecomp::hex32(arg(ctx, 1)) + " -> " + psprecomp::hex32(found->second.pattern));
        kernel().release_event_flag_waiters(uid);
        kernel().finish(ctx, 0u);
    });
    hle.add("ThreadManForUser", "sceKernelClearEventFlag", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().event_flags.find(as_signed(arg(ctx, 0)));
        if (found == kernel().event_flags.end()) {
            kernel().finish(ctx, error::kUnknownEvfid);
            return;
        }
        found->second.pattern &= arg(ctx, 1);
        kernel().finish(ctx, 0u);
    });

    const auto try_match = [](Runtime &rt, AllegrexContext &ctx, bool poll) -> bool {
        const SceUID uid = as_signed(arg(ctx, 0));
        const std::uint32_t bits = arg(ctx, 1);
        const std::uint32_t mode = arg(ctx, 2);
        const std::uint32_t out = arg(ctx, 3);
        auto found = kernel().event_flags.find(uid);
        if (found == kernel().event_flags.end()) {
            kernel().finish(ctx, error::kUnknownEvfid);
            return true;
        }
        if ((mode & ~0x31u) != 0u || (mode & 0x30u) == 0x30u) {
            kernel().finish(ctx, error::kIllegalMode);
            return true;
        }
        if (bits == 0u) {
            kernel().finish(ctx, error::kEvfIllegalPattern);
            return true;
        }
        EventFlag &flag = found->second;
        if (Kernel::event_flag_matches(flag.pattern, bits, mode)) {
            if (out != 0u) rt.memory().store32(out, flag.pattern);
            if ((mode & 0x10u) != 0u)
                flag.pattern = 0u;
            else if ((mode & 0x20u) != 0u)
                flag.pattern &= ~bits;
            kernel().finish(ctx, 0u);
            return true;
        }
        if (poll) {
            if (out != 0u) rt.memory().store32(out, flag.pattern);
            kernel().finish(ctx, error::kEvfCond);
            return true;
        }
        if ((flag.attributes & kEventFlagWaitMulti) == 0u && !flag.waiters.empty()) {
            kernel().finish(ctx, error::kEvfMulti);
            return true;
        }
        return false;
    };
    hle.add("ThreadManForUser", "sceKernelPollEventFlag",
        [try_match](Runtime &rt, AllegrexContext &ctx) { (void)try_match(rt, ctx, true); });
    const auto wait_evf = [try_match](Runtime &rt, AllegrexContext &ctx, bool cb) {
        if (cb) (void)kernel().deliver_callbacks();
        if (try_match(rt, ctx, false)) return;
        const SceUID uid = as_signed(arg(ctx, 0));
        kernel().event_flags[uid].waiters.push_back(kernel().current_uid());
        WaitState wait{};
        wait.type = WaitType::EventFlag;
        wait.object = uid;
        wait.value = arg(ctx, 1);
        wait.mode = arg(ctx, 2);
        wait.out_address = arg(ctx, 3);
        wait.timeout_address = arg(ctx, 4);
        kernel().block(ctx, wait, 0u);
    };
    hle.add("ThreadManForUser", "sceKernelWaitEventFlag",
        [wait_evf](Runtime &rt, AllegrexContext &ctx) { wait_evf(rt, ctx, false); });
    hle.add("ThreadManForUser", "sceKernelWaitEventFlagCB",
        [wait_evf](Runtime &rt, AllegrexContext &ctx) { wait_evf(rt, ctx, true); });
    hle.bind("ThreadManForUser", 0xA66B0120u, "sceKernelReferEventFlagStatus", [](Runtime &rt, AllegrexContext &ctx) {
        const SceUID uid = as_signed(arg(ctx, 0));
        const std::uint32_t out = arg(ctx, 1);
        auto found = kernel().event_flags.find(uid);
        if (found == kernel().event_flags.end()) {
            kernel().finish(ctx, error::kUnknownEvfid);
            return;
        }
        if (out != 0u) {
            const std::uint32_t sz = std::min<std::uint32_t>(rt.memory().load32(out), 56u);
            for (std::uint32_t i = 4u; i < sz; ++i) rt.memory().store8(out + i, 0u);
            if (sz >= 36u) write_cstring(rt.memory(), out + 4u, found->second.name, 32u);
            if (sz >= 40u) rt.memory().store32(out + 36u, found->second.attributes);
            if (sz >= 48u) rt.memory().store32(out + 44u, found->second.pattern);
            if (sz >= 52u) rt.memory().store32(out + 48u, static_cast<std::uint32_t>(found->second.waiters.size()));
        }
        kernel().finish(ctx, 0u);
    });
}

void register_mutexes(HleRegistrar &hle) {
    hle.try_add("ThreadManForUser", "sceKernelCreateMutex", [](Runtime &rt, AllegrexContext &ctx) {
        const SceUID uid = kernel().allocate_uid();
        Mutex mutex{read_cstring(rt.memory(), arg(ctx, 0), 32u), arg(ctx, 1), 0, as_signed(arg(ctx, 2)), {}};
        if (mutex.lock_count > 0) mutex.owner = kernel().current_uid();
        kernel().mutexes[uid] = std::move(mutex);
        kernel().finish(ctx, as_unsigned(uid));
    });
    hle.try_add("ThreadManForUser", "sceKernelDeleteMutex", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().mutexes.find(as_signed(arg(ctx, 0)));
        if (found == kernel().mutexes.end()) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        kernel().cancel_waiters(found->second.waiters, error::kWaitDelete);
        kernel().mutexes.erase(found);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("ThreadManForUser", "sceKernelLockMutex", [](Runtime &, AllegrexContext &ctx) {
        const SceUID uid = as_signed(arg(ctx, 0));
        const auto count = as_signed(arg(ctx, 1));
        auto found = kernel().mutexes.find(uid);
        if (found == kernel().mutexes.end()) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        if (count <= 0) {
            kernel().finish(ctx, error::kIllegalCount);
            return;
        }
        Mutex &mutex = found->second;
        if (mutex.lock_count == 0) {
            mutex.owner = kernel().current_uid();
            mutex.lock_count = count;
            kernel().finish(ctx, 0u);
            return;
        }
        if (mutex.owner == kernel().current_uid()) {
            if ((mutex.attributes & kMutexAttrRecursive) == 0u) {
                kernel().finish(ctx, error::kMutexRecursiveNotAllowed);
                return;
            }
            mutex.lock_count += count;
            kernel().finish(ctx, 0u);
            return;
        }
        mutex.waiters.push_back(kernel().current_uid());
        WaitState wait{};
        wait.type = WaitType::Mutex;
        wait.object = uid;
        wait.value = static_cast<std::uint32_t>(count);
        wait.timeout_address = arg(ctx, 2);
        kernel().block(ctx, wait, 0u);
    });
    hle.try_add("ThreadManForUser", "sceKernelUnlockMutex", [](Runtime &, AllegrexContext &ctx) {
        const SceUID uid = as_signed(arg(ctx, 0));
        const auto count = as_signed(arg(ctx, 1));
        auto found = kernel().mutexes.find(uid);
        if (found == kernel().mutexes.end()) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        Mutex &mutex = found->second;
        if (count <= 0)
            kernel().finish(ctx, error::kIllegalCount);
        else if (mutex.lock_count == 0 || mutex.owner != kernel().current_uid())
            kernel().finish(ctx, error::kMutexUnlocked);
        else if (count > mutex.lock_count)
            kernel().finish(ctx, error::kMutexUnlockUnderflow);
        else {
            mutex.lock_count -= count;
            if (mutex.lock_count == 0) {
                mutex.owner = 0;
                kernel().release_mutex_waiters(uid);
            }
            kernel().finish(ctx, 0u);
        }
    });

    const auto sync_lw_workarea = [](psprecomp::GuestMemory &mem, std::uint32_t workarea, SceUID uid, const Mutex &m) {
        if (workarea == 0u) return;
        mem.store32(workarea + 0u, static_cast<std::uint32_t>(m.lock_count));
        mem.store32(workarea + 4u, static_cast<std::uint32_t>(m.lock_count > 0 ? m.owner : 0));
        mem.store32(workarea + 8u, m.attributes);
        mem.store32(workarea + 12u, static_cast<std::uint32_t>(m.waiters.size()));
        mem.store32(workarea + 16u, static_cast<std::uint32_t>(uid));
    };

    hle.bind("ThreadManForUser", 0x19CFF145u, "sceKernelCreateLwMutex",
        [sync_lw_workarea](Runtime &rt, AllegrexContext &ctx) {
            const std::uint32_t workarea = arg(ctx, 0);
            if (workarea == 0u) {
                kernel().finish(ctx, error::kIllegalArgument);
                return;
            }
            const SceUID uid = kernel().allocate_uid();
            Mutex mutex{read_cstring(rt.memory(), arg(ctx, 1), 32u), arg(ctx, 2), 0, as_signed(arg(ctx, 3)), {}};
            if (mutex.lock_count > 0) mutex.owner = kernel().current_uid();
            const Mutex &stored = (kernel().mutexes[uid] = std::move(mutex));
            sync_lw_workarea(rt.memory(), workarea, uid, stored);
            kernel().finish(ctx, 0u);
        });
    hle.bind("ThreadManForUser", 0x60107536u, "sceKernelDeleteLwMutex", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t workarea = arg(ctx, 0);
        if (workarea == 0u) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        const SceUID uid = as_signed(rt.memory().load32(workarea + 16u));
        auto found = kernel().mutexes.find(uid);
        if (found == kernel().mutexes.end()) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        kernel().cancel_waiters(found->second.waiters, error::kWaitDelete);
        kernel().mutexes.erase(found);
        rt.memory().store32(workarea + 16u, 0u);
        kernel().finish(ctx, 0u);
    });

    const auto lock_lw = [sync_lw_workarea](Runtime &rt, AllegrexContext &ctx, bool cb) {
        if (cb) (void)kernel().deliver_callbacks();
        const std::uint32_t workarea = arg(ctx, 0);
        const auto count = as_signed(arg(ctx, 1));
        if (workarea == 0u) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        const SceUID uid = as_signed(rt.memory().load32(workarea + 16u));
        auto found = kernel().mutexes.find(uid);
        if (found == kernel().mutexes.end()) {
            kernel().finish(ctx, error::kMutexNotFound);
            return;
        }
        if (count <= 0) {
            kernel().finish(ctx, error::kIllegalCount);
            return;
        }
        Mutex &mutex = found->second;
        if (mutex.lock_count == 0) {
            mutex.owner = kernel().current_uid();
            mutex.lock_count = count;
            sync_lw_workarea(rt.memory(), workarea, uid, mutex);
            kernel().finish(ctx, 0u);
            return;
        }
        if (mutex.owner == kernel().current_uid()) {
            if ((mutex.attributes & kMutexAttrRecursive) == 0u) {
                kernel().finish(ctx, error::kMutexRecursiveNotAllowed);
                return;
            }
            mutex.lock_count += count;
            sync_lw_workarea(rt.memory(), workarea, uid, mutex);
            kernel().finish(ctx, 0u);
            return;
        }
        mutex.waiters.push_back(kernel().current_uid());
        sync_lw_workarea(rt.memory(), workarea, uid, mutex);
        WaitState wait{};
        wait.type = WaitType::Mutex;
        wait.object = uid;
        wait.value = static_cast<std::uint32_t>(count);
        wait.timeout_address = arg(ctx, 2);
        kernel().block(ctx, wait, 0u);
    };
    hle.bind("Kernel_Library", 0xBEA46419u, "sceKernelLockLwMutex",
        [lock_lw](Runtime &rt, AllegrexContext &ctx) { lock_lw(rt, ctx, false); });
    hle.bind("Kernel_Library", 0x1FC64E09u, "sceKernelLockLwMutexCB",
        [lock_lw](Runtime &rt, AllegrexContext &ctx) { lock_lw(rt, ctx, true); });
    hle.bind("Kernel_Library", 0x15B6446Bu, "sceKernelUnlockLwMutex",
        [sync_lw_workarea](Runtime &rt, AllegrexContext &ctx) {
            const std::uint32_t workarea = arg(ctx, 0);
            const auto count = as_signed(arg(ctx, 1));
            if (workarea == 0u) {
                kernel().finish(ctx, error::kMutexNotFound);
                return;
            }
            const SceUID uid = as_signed(rt.memory().load32(workarea + 16u));
            auto found = kernel().mutexes.find(uid);
            if (found == kernel().mutexes.end()) {
                kernel().finish(ctx, error::kMutexNotFound);
                return;
            }
            Mutex &mutex = found->second;
            if (count <= 0) {
                kernel().finish(ctx, error::kIllegalCount);
                return;
            }
            if (mutex.lock_count == 0 || mutex.owner != kernel().current_uid()) {
                kernel().finish(ctx, error::kMutexUnlocked);
                return;
            }
            if (count > mutex.lock_count) {
                kernel().finish(ctx, error::kMutexUnlockUnderflow);
                return;
            }
            mutex.lock_count -= count;
            if (mutex.lock_count == 0) {
                mutex.owner = 0;
                kernel().release_mutex_waiters(uid);
            }
            sync_lw_workarea(rt.memory(), workarea, uid, mutex);
            kernel().finish(ctx, 0u);
        });
}

void register_callbacks_and_timers(HleRegistrar &hle) {
    hle.add("ThreadManForUser", "sceKernelCreateCallback", [](Runtime &rt, AllegrexContext &ctx) {
        const SceUID uid = kernel().allocate_uid();
        kernel().callbacks[uid] =
            Callback{read_cstring(rt.memory(), arg(ctx, 0), 32u), arg(ctx, 1), arg(ctx, 2), kernel().current_uid()};
        kernel().finish(ctx, as_unsigned(uid));
    });
    hle.add("ThreadManForUser", "sceKernelDeleteCallback", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, kernel().callbacks.erase(as_signed(arg(ctx, 0))) != 0u ? 0u : error::kUnknownCbid);
    });
    hle.bind("ThreadManForUser", 0x349D6D6Cu, "sceKernelCheckCallback", [](Runtime &, AllegrexContext &ctx) {
        kernel().finish(ctx, kernel().deliver_callbacks() ? 1u : 0u);
    });

    hle.try_add("ThreadManForUser", "sceKernelCreateVTimer", [](Runtime &rt, AllegrexContext &ctx) {
        const SceUID uid = kernel().allocate_uid();
        VTimer timer{};
        timer.name = read_cstring(rt.memory(), arg(ctx, 0), 32u);
        kernel().vtimers[uid] = timer;
        kernel().finish(ctx, as_unsigned(uid));
    });
    hle.try_add("ThreadManForUser", "sceKernelStartVTimer", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().vtimers.find(as_signed(arg(ctx, 0)));
        if (found == kernel().vtimers.end()) {
            kernel().finish(ctx, error::kUnknownVtid);
            return;
        }
        if (found->second.active) {
            kernel().finish(ctx, 1u);
            return;
        }
        found->second.active = true;
        found->second.base_us = kernel().now_us();
        kernel().finish(ctx, 0u);
    });
    hle.try_add("ThreadManForUser", "sceKernelSetVTimerHandlerWide", [](Runtime &, AllegrexContext &ctx) {
        auto found = kernel().vtimers.find(as_signed(arg(ctx, 0)));
        if (found == kernel().vtimers.end()) {
            kernel().finish(ctx, error::kUnknownVtid);
            return;
        }
        found->second.schedule_us = arg64(ctx, 2);
        found->second.handler = arg(ctx, 4);
        found->second.common = arg(ctx, 5);
        kernel().finish(ctx, 0u);
    });
}

void register_kernel_library(HleRegistrar &hle) {
    hle.try_add("Kernel_Library", "sceKernelCpuSuspendIntr", [](Runtime &, AllegrexContext &ctx) {
        const bool was_enabled = kernel().interrupts_enabled();
        kernel().set_interrupts_enabled(false);
        kernel().finish(ctx, was_enabled ? 1u : 0u);
    });
    hle.try_add("Kernel_Library", "sceKernelCpuResumeIntr", [](Runtime &, AllegrexContext &ctx) {
        kernel().set_interrupts_enabled(arg(ctx, 0) != 0u);
        kernel().finish(ctx, 0u);
    });
    hle.try_add("Kernel_Library", "sceKernelMemset", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t address = arg(ctx, 0);
        const auto value = static_cast<std::uint8_t>(arg(ctx, 1));
        const std::uint32_t size = arg(ctx, 2);
        for (std::uint32_t i = 0; i < size; ++i) rt.memory().store8(address + i, value);
        kernel().finish(ctx, address);
    });
    hle.bind("Kernel_Library", 0x1839852Au, "sceKernelMemcpy", [](Runtime &rt, AllegrexContext &ctx) {
        const std::uint32_t dst = arg(ctx, 0);
        const std::uint32_t src = arg(ctx, 1);
        const std::uint32_t size = arg(ctx, 2);
        for (std::uint32_t i = 0; i < size; ++i) rt.memory().store8(dst + i, rt.memory().load8(src + i));
        kernel().finish(ctx, dst);
    });
}

} // namespace

void register_threadman(HleRegistrar &hle) {
    register_threads(hle);
    register_time(hle);
    register_semaphores(hle);
    register_event_flags(hle);
    register_mutexes(hle);
    register_callbacks_and_timers(hle);
    register_kernel_library(hle);
}

} // namespace p2_psp
