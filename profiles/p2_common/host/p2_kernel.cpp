#include "p2_frame_timing.hpp"
#include "p2_kernel.hpp"
#include "p2_binary_io.hpp"

#include "psprecomp/common.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace p2_psp {
namespace {

constexpr std::uint32_t kMemoryGranularity = 0x100u;
constexpr std::uint32_t kLoaderPriority = 0x20u;
constexpr std::uint32_t kLoaderStackSize = 0x40000u;
constexpr std::uint32_t kThreadAttrNoFillStack = 0x00100000u;
constexpr std::uint32_t kThreadArgumentHome = 0x40u;
constexpr std::uint64_t kStarvationQuantumUs = 1000u;
constexpr std::uint64_t kIdleVBlankLimit = 60u * 60u * 5u;
constexpr std::int32_t kInterruptIdentity = -2;
constexpr std::int32_t kIdleIdentity = -3;
constexpr std::uint32_t kVTimerClockScratch = 0x08180000u;
constexpr std::uint32_t kThreadControlBlockSize = 0x100u;

std::uint32_t align_up(std::uint32_t value, std::uint32_t alignment) noexcept {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

bool trace_enabled() {
    static const bool enabled = std::getenv("P2_TRACE_KERNEL") != nullptr;
    return enabled;
}

void native_thread_exit(Runtime &, AllegrexContext &ctx) {
    kernel().thread_exit_stub(ctx);
}
void native_interrupt_return(Runtime &, AllegrexContext &ctx) {
    kernel().interrupt_return_stub(ctx);
}
void native_idle(Runtime &, AllegrexContext &ctx) {
    kernel().idle_stub(ctx);
}
void native_guest_call_return(Runtime &, AllegrexContext &ctx) {
    kernel().guest_call_return_stub(ctx);
}
void native_starvation(Runtime &, AllegrexContext &ctx) {
    kernel().on_starvation(ctx);
}

const char *status_name(ThreadStatus status) {
    switch (status) {
    case ThreadStatus::Dormant:
        return "dormant";
    case ThreadStatus::Ready:
        return "ready";
    case ThreadStatus::Running:
        return "running";
    case ThreadStatus::Waiting:
        return "waiting";
    case ThreadStatus::Dead:
        return "dead";
    }
    return "?";
}

const char *wait_name(WaitType type) {
    switch (type) {
    case WaitType::None:
        return "none";
    case WaitType::Delay:
        return "delay";
    case WaitType::Sleep:
        return "sleep";
    case WaitType::Semaphore:
        return "sema";
    case WaitType::EventFlag:
        return "eventflag";
    case WaitType::Mutex:
        return "mutex";
    case WaitType::VBlank:
        return "vblank";
    case WaitType::ThreadEnd:
        return "thread-end";
    case WaitType::Host:
        return "host";
    }
    return "?";
}

} // namespace

Kernel &kernel() {
    static Kernel instance;
    return instance;
}

void Kernel::install(Runtime &runtime, std::uint32_t gp, std::uint32_t image_end, std::uint32_t user_memory_end) {
    runtime_ = &runtime;
    gp_ = gp;
    pristine_context_ = AllegrexContext{};
    pristine_context_.eat_vfpu_prefixes();
    pristine_context_.set_gpr(28, gp);

    threads_.clear();
    blocks_.clear();
    semaphores.clear();
    event_flags.clear();
    mutexes.clear();
    callbacks.clear();
    vtimers.clear();
    sub_interrupts.clear();
    pending_interrupts_.clear();
    guest_calls_.clear();
    next_uid_ = 0x100;
    current_uid_ = 0;
    now_us_ = 0u;
    next_vblank_us_ = kVBlankPeriodUs;
    vblank_count_ = 0u;
    idle_vblanks_ = 0u;
    interrupt_active_ = false;
    interrupted_idle_ = false;

    free_ranges_.clear();
    const std::uint32_t user_start = align_up(image_end, 0x1000u);
    if (user_memory_end > user_start) {
        free_ranges_.push_back(FreeRange{user_start, user_memory_end - user_start});
    }

    runtime.register_function(kThreadExitStub, &native_thread_exit, "p2_thread_exit");
    runtime.register_function(kInterruptReturnStub, &native_interrupt_return, "p2_interrupt_return");
    runtime.register_function(kIdleStub, &native_idle, "p2_idle");
    runtime.register_function(kGuestCallReturnStub, &native_guest_call_return, "p2_guest_call_return");
    std::uint64_t interval = 20'000u;
    if (const char *text = std::getenv("P2_STARVATION_INTERVAL")) interval = std::strtoull(text, nullptr, 0);
    psprecomp::set_runtime_starvation_hook(&native_starvation, interval);
}

std::uint32_t Kernel::prepare_thread_stack(Thread &thread) {
    auto &memory = runtime_->memory();
    if ((thread.attributes & kThreadAttrNoFillStack) == 0u) {
        for (std::uint32_t offset = 0; offset < thread.stack_size; offset += 4u)
            memory.store32(thread.stack_bottom + offset, 0xFFFFFFFFu);
    }
    const std::uint32_t control_block = thread.stack_bottom + thread.stack_size - kThreadControlBlockSize;
    for (std::uint32_t offset = 0; offset < kThreadControlBlockSize; offset += 4u)
        memory.store32(control_block + offset, 0u);
    memory.store32(control_block + 0xC0u, static_cast<std::uint32_t>(thread.uid));
    memory.store32(control_block + 0xC8u, thread.stack_bottom);
    memory.store32(control_block + 0xF8u, 0xFFFFFFFFu);
    memory.store32(control_block + 0xFCu, 0xFFFFFFFFu);
    memory.store32(thread.stack_bottom, static_cast<std::uint32_t>(thread.uid));
    thread.control_block = control_block;
    return control_block;
}

Thread *Kernel::find_thread(SceUID uid) noexcept {
    const auto found = threads_.find(uid);
    return found != threads_.end() ? found->second.get() : nullptr;
}

void Kernel::start_loader_thread(AllegrexContext &ctx, std::uint32_t entry, std::uint32_t stack_top) {
    auto thread = std::make_unique<Thread>();
    thread->uid = allocate_uid();
    thread->name = "module_start";
    thread->entry = entry;
    thread->priority = thread->initial_priority = kLoaderPriority;
    thread->gp = gp_;
    thread->stack_size = kLoaderStackSize;
    thread->stack_block = allocate_block("module_start stack", 1u, kLoaderStackSize, 0u);
    if (const MemoryBlock *block = find_block(thread->stack_block)) {
        thread->stack_bottom = block->address;
        stack_top = block->address + block->size;
    }
    thread->status = ThreadStatus::Running;
    (void)stack_top;
    const std::uint32_t sp = prepare_thread_stack(*thread);

    const std::uint32_t a0 = ctx.gpr[4];
    const std::uint32_t a1 = ctx.gpr[5];
    ctx = pristine_context_;
    ctx.set_gpr(4, a0);
    ctx.set_gpr(5, a1);
    ctx.set_gpr(26, thread->control_block);
    ctx.set_gpr(29, sp - kThreadArgumentHome);
    ctx.set_gpr(31, kThreadExitStub);
    ctx.pc = entry;

    current_uid_ = thread->uid;
    psprecomp::set_runtime_thread_identity(thread->uid, thread->name);
    threads_.emplace(thread->uid, std::move(thread));
}

std::int32_t Kernel::create_thread(const std::string &name, std::uint32_t entry, std::uint32_t priority,
    std::uint32_t stack_size, std::uint32_t attributes, std::uint32_t gp) {
    if (entry == 0u || (entry & 3u) != 0u) return static_cast<std::int32_t>(error::kIllegalEntry);
    if (priority == 0u || priority > 0x7Fu) return static_cast<std::int32_t>(error::kIllegalPriority);
    if (stack_size < 0x200u) return static_cast<std::int32_t>(error::kIllegalStackSize);

    auto thread = std::make_unique<Thread>();
    thread->uid = allocate_uid();
    thread->name = name;
    thread->entry = entry;
    thread->priority = thread->initial_priority = priority;
    thread->attributes = attributes;
    thread->gp = gp;
    thread->stack_size = align_up(stack_size, kMemoryGranularity);
    const std::int32_t block = allocate_block("stack:" + name, 1u, thread->stack_size, 0u);
    if (block < 0) return static_cast<std::int32_t>(error::kNoMemory);
    thread->stack_block = block;
    thread->stack_bottom = find_block(block)->address;
    (void)prepare_thread_stack(*thread);
    thread->status = ThreadStatus::Dormant;
    const SceUID uid = thread->uid;
    threads_.emplace(uid, std::move(thread));
    if (trace_enabled())
        std::cerr << "[kernel] create thread uid=" << uid << " name=" << name << " entry=" << psprecomp::hex32(entry)
                  << " prio=" << psprecomp::hex32(priority) << "\n";
    return uid;
}

std::int32_t Kernel::start_thread(
    AllegrexContext &ctx, SceUID uid, std::uint32_t argument_size, std::uint32_t argument_address) {
    Thread *thread = find_thread(uid);
    if (thread == nullptr) return static_cast<std::int32_t>(error::kUnknownThid);
    if (thread->status != ThreadStatus::Dormant) return static_cast<std::int32_t>(error::kNotDormant);
    (void)ctx;

    auto &memory = runtime_->memory();
    AllegrexContext &context = thread->context;
    context = pristine_context_;
    context.set_gpr(28, thread->gp);
    std::uint32_t sp = prepare_thread_stack(*thread);
    std::uint32_t argument_copy = 0u;
    if (argument_address != 0u && argument_size != 0u) {
        sp -= align_up(argument_size, 0x10u);
        for (std::uint32_t i = 0; i < argument_size; ++i) memory.store8(sp + i, memory.load8(argument_address + i));
        argument_copy = sp;
    }
    context.set_gpr(4, argument_size);
    context.set_gpr(5, argument_copy);
    context.set_gpr(26, thread->control_block);
    context.set_gpr(29, sp - kThreadArgumentHome);
    context.set_gpr(31, kThreadExitStub);
    context.pc = thread->entry;
    thread->priority = thread->initial_priority;
    thread->wakeup_count = 0u;
    thread->exit_status = 0;
    make_ready(*thread);
    if (trace_enabled()) std::cerr << "[kernel] start thread uid=" << uid << " name=" << thread->name << "\n";
    return 0;
}

void Kernel::exit_current_thread(AllegrexContext &ctx, std::int32_t status, bool delete_thread) {
    Thread *thread = current_thread();
    if (trace_enabled())
        std::cerr << "[kernel] exit thread uid=" << current_uid_ << " name=" << (thread != nullptr ? thread->name : "?")
                  << " status=" << status << "\n";
    if (thread != nullptr) {
        thread->exit_status = status;
        thread->status = ThreadStatus::Dormant;
        const SceUID uid = thread->uid;
        for (auto &[other_uid, other] : threads_) {
            (void)other_uid;
            if (other->status == ThreadStatus::Waiting && other->wait.type == WaitType::ThreadEnd &&
                other->wait.object == uid)
                wake(*other, 0u);
        }
        if (delete_thread) (void)this->delete_thread(uid);
    }
    current_uid_ = 0;
    schedule(ctx);
}

std::int32_t Kernel::terminate_thread(AllegrexContext &ctx, SceUID uid, bool delete_thread) {
    (void)ctx;
    Thread *thread = find_thread(uid);
    if (thread == nullptr) return static_cast<std::int32_t>(error::kUnknownThid);
    if (uid == current_uid_) return static_cast<std::int32_t>(error::kIllegalThid);
    if (thread->status == ThreadStatus::Waiting) remove_waiter(*thread);
    thread->status = ThreadStatus::Dormant;
    thread->exit_status = static_cast<std::int32_t>(0x800201ACu);
    for (auto &[other_uid, other] : threads_) {
        (void)other_uid;
        if (other->status == ThreadStatus::Waiting && other->wait.type == WaitType::ThreadEnd &&
            other->wait.object == uid)
            wake(*other, 0u);
    }
    if (delete_thread) return this->delete_thread(uid);
    return 0;
}

std::int32_t Kernel::delete_thread(SceUID uid) {
    Thread *thread = find_thread(uid);
    if (thread == nullptr) return static_cast<std::int32_t>(error::kUnknownThid);
    if (thread->status != ThreadStatus::Dormant && thread->status != ThreadStatus::Dead)
        return static_cast<std::int32_t>(error::kNotDormant);
    if (thread->stack_block != 0) (void)free_block(thread->stack_block);
    threads_.erase(uid);
    return 0;
}

std::int32_t Kernel::change_priority(AllegrexContext &ctx, SceUID uid, std::uint32_t priority) {
    (void)ctx;
    Thread *thread = uid == 0 ? current_thread() : find_thread(uid);
    if (thread == nullptr) return static_cast<std::int32_t>(error::kUnknownThid);
    if (thread->status == ThreadStatus::Dormant) return static_cast<std::int32_t>(error::kDormant);
    if (priority == 0u) priority = current_thread() != nullptr ? current_thread()->priority : thread->priority;
    if (priority > 0x7Fu) return static_cast<std::int32_t>(error::kIllegalPriority);
    thread->priority = priority;
    if (thread->status == ThreadStatus::Ready) thread->ready_sequence = next_ready_sequence_++;
    return 0;
}

void Kernel::make_ready(Thread &thread) {
    thread.status = ThreadStatus::Ready;
    thread.wait = WaitState{};
    thread.ready_sequence = next_ready_sequence_++;
}

Thread *Kernel::best_ready_thread() noexcept {
    Thread *best = nullptr;
    for (auto &[uid, thread] : threads_) {
        (void)uid;
        if (thread->status != ThreadStatus::Ready) continue;
        if (best == nullptr || thread->priority < best->priority ||
            (thread->priority == best->priority && thread->ready_sequence < best->ready_sequence))
            best = thread.get();
    }
    return best;
}

void Kernel::save_current(const AllegrexContext &ctx, ThreadStatus status) {
    Thread *thread = current_thread();
    if (thread == nullptr) return;
    thread->context = ctx;
    if (status == ThreadStatus::Ready)
        make_ready(*thread);
    else
        thread->status = status;
}

void Kernel::switch_to(AllegrexContext &ctx, Thread &thread) {
    thread.status = ThreadStatus::Running;
    current_uid_ = thread.uid;
    ctx = thread.context;
    psprecomp::set_runtime_thread_identity(thread.uid, thread.name);
    idle_vblanks_ = 0u;
}

void Kernel::finish(AllegrexContext &ctx, std::uint32_t result) {
    ctx.set_gpr(2, result);
    if (interrupt_active_ || current_thread() == nullptr) return;

    if (interrupts_enabled_ && !pending_interrupts_.empty()) {
        interrupted_context_ = ctx;
        interrupted_context_.pc = ctx.gpr[31];
        interrupted_idle_ = false;
        (void)begin_pending_interrupt(ctx);
        return;
    }
    if (!dispatch_enabled_) return;
    Thread *best = best_ready_thread();
    Thread *current = current_thread();
    if (best != nullptr && best->priority < current->priority) {
        AllegrexContext saved = ctx;
        saved.pc = ctx.gpr[31];
        save_current(saved, ThreadStatus::Ready);
        switch_to(ctx, *best);
    }
}

void Kernel::finish64(AllegrexContext &ctx, std::uint64_t result) {
    ctx.set_gpr(3, static_cast<std::uint32_t>(result >> 32u));
    finish(ctx, static_cast<std::uint32_t>(result));
}

void Kernel::block(AllegrexContext &ctx, const WaitState &wait, std::uint32_t result) {
    Thread *thread = current_thread();
    if (interrupt_active_ || thread == nullptr) {
        ctx.set_gpr(2, error::kCanNotWait);
        return;
    }
    thread->wait = wait;
    if (wait.timeout_address != 0u)
        thread->wait.deadline_us = now_us_ + runtime_->memory().load32(wait.timeout_address);
    AllegrexContext saved = ctx;
    saved.set_gpr(2, result);
    saved.pc = ctx.gpr[31];
    save_current(saved, ThreadStatus::Waiting);
    if (trace_enabled())
        std::cerr << "[kernel] block uid=" << thread->uid << " name=" << thread->name
                  << " wait=" << wait_name(wait.type) << " object=" << wait.object << "\n";
    current_uid_ = 0;
    schedule(ctx);
}

void Kernel::wake(Thread &thread, std::uint32_t result) {
    if (thread.wait.timeout_address != 0u && thread.wait.deadline_us) {
        const std::uint64_t remaining = *thread.wait.deadline_us > now_us_ ? *thread.wait.deadline_us - now_us_ : 0u;
        runtime_->memory().store32(thread.wait.timeout_address, static_cast<std::uint32_t>(remaining));
    }
    thread.context.set_gpr(2, result);
    make_ready(thread);
}

void Kernel::delay_current(AllegrexContext &ctx, std::uint64_t microseconds, std::uint32_t result) {
    WaitState wait{};
    wait.type = WaitType::Delay;
    wait.deadline_us = now_us_ + std::max<std::uint64_t>(microseconds, 1u);
    block(ctx, wait, result);
}

void Kernel::wait_host(AllegrexContext &ctx, std::optional<std::uint64_t> timeout_us, HostWaitPoll poll) {
    if (const auto result = poll(false)) {
        finish(ctx, *result);
        return;
    }
    if (timeout_us && *timeout_us == 0u) {
        finish(ctx, *poll(true));
        return;
    }
    WaitState wait{};
    wait.type = WaitType::Host;
    if (timeout_us) wait.deadline_us = now_us_ + *timeout_us;
    wait.host_poll = std::move(poll);
    block(ctx, wait, 0u);
}

void Kernel::schedule(AllegrexContext &ctx) {
    for (;;) {
        if (runtime_->stopped()) return;
        process_timers();
        if (interrupts_enabled_ && !pending_interrupts_.empty()) {
            interrupted_idle_ = true;
            if (begin_pending_interrupt(ctx)) return;
        }
        if (Thread *best = best_ready_thread()) {
            switch_to(ctx, *best);
            return;
        }

        const auto next = next_event_us();
        if (!next || idle_vblanks_ > kIdleVBlankLimit) {
            std::string report = "PSP scheduler deadlock: no runnable thread";
            for (const auto &[uid, thread] : threads_) {
                report += "\n  uid=" + std::to_string(uid) + " name=" + thread->name +
                    " status=" + status_name(thread->status);
                if (thread->status == ThreadStatus::Waiting)
                    report += std::string(" wait=") + wait_name(thread->wait.type) +
                        " object=" + std::to_string(thread->wait.object) +
                        " resume=" + psprecomp::hex32(thread->context.pc);
            }
            psprecomp::set_runtime_thread_identity(kIdleIdentity, "idle");
            ctx.pc = kIdleStub;
            runtime_->stop(report);
            return;
        }
        advance_clock(*next);
    }
}

void Kernel::advance_clock(std::uint64_t target_us) {
    if (target_us <= now_us_) return;
    const std::uint64_t step_us = target_us - now_us_;
    now_us_ = target_us;
    const FrameTiming timing(TimingPhase::Pacing);
    if (pace_to_real_time()) return;
    const bool host_wait = std::any_of(threads_.begin(), threads_.end(), [](const auto &entry) {
        return entry.second->status == ThreadStatus::Waiting && entry.second->wait.type == WaitType::Host;
    });
    if (host_wait) std::this_thread::sleep_for(std::chrono::microseconds(std::min(step_us, kHostWaitPollUs)));
}

bool Kernel::pace_to_real_time() {
    if (!real_time_pacing_) {
        pacing_started_ = false;
        return false;
    }
    using Clock = std::chrono::steady_clock;
    const Clock::time_point now = Clock::now();
    if (!pacing_started_) {
        pacing_started_ = true;
        pacing_real_base_ = now;
        pacing_virtual_base_ = now_us_;
        return true;
    }
    const std::int64_t real_us = std::chrono::duration_cast<std::chrono::microseconds>(now - pacing_real_base_).count();
    const std::int64_t virtual_us = static_cast<std::int64_t>(now_us_ - pacing_virtual_base_);
    const std::int64_t ahead_us = virtual_us - real_us;
    constexpr std::int64_t kMinSleepUs = 500;
    constexpr std::int64_t kMaxSleepUs = 100000;
    constexpr std::int64_t kMaxLagUs = 150000;
    if (ahead_us >= kMinSleepUs) {
        const Clock::time_point wake = now + std::chrono::microseconds(std::min(ahead_us, kMaxSleepUs));
        for (;;) {
            std::optional<Clock::time_point> disp_next;
            if (display_tick_cb_) disp_next = display_tick_cb_();
            const auto cur_after = Clock::now();
            if (cur_after >= wake) break;
            const Clock::time_point target = (disp_next && *disp_next < wake) ? *disp_next : wake;
            if (target > cur_after) {
                const auto rem = target - cur_after;
                if (rem > std::chrono::milliseconds(2)) {
                    std::this_thread::sleep_for(rem - std::chrono::microseconds(1800));
                } else {
                    std::this_thread::yield();
                }
            }
        }
    } else {
        if (display_tick_cb_) (void)display_tick_cb_();
        if (ahead_us < -kMaxLagUs) {
            pacing_real_base_ = now;
            pacing_virtual_base_ = now_us_;
        }
    }
    return true;
}

std::optional<std::uint64_t> Kernel::next_event_us() const {
    std::optional<std::uint64_t> next = next_vblank_us_;
    const auto consider = [&](std::uint64_t value) {
        if (!next || value < *next) next = value;
    };
    for (const auto &[uid, thread] : threads_) {
        (void)uid;
        if (thread->status != ThreadStatus::Waiting) continue;
        if (thread->wait.deadline_us) consider(*thread->wait.deadline_us);
        if (thread->wait.type == WaitType::Host) consider(now_us_ + kHostWaitPollUs);
    }
    for (const auto &[uid, timer] : vtimers) {
        (void)uid;
        if (timer.active && timer.handler != 0u && timer.schedule_us >= vtimer_value(timer))
            consider(now_us_ + (timer.schedule_us - vtimer_value(timer)));
    }
    return next;
}

void Kernel::process_timers() {
    while (now_us_ >= next_vblank_us_) {
        next_vblank_us_ += kVBlankPeriodUs;
        if (current_uid_ == 0) ++idle_vblanks_;
        on_vblank();
    }
    for (auto &[uid, thread] : threads_) {
        (void)uid;
        if (thread->status != ThreadStatus::Waiting) continue;
        if (thread->wait.type == WaitType::Host) {
            const bool timed_out = thread->wait.deadline_us && *thread->wait.deadline_us <= now_us_;
            std::optional<std::uint32_t> result = thread->wait.host_poll(timed_out);
            if (timed_out && !result) result = error::kWaitTimeout;
            if (result) {
                thread->wait.host_poll = nullptr;
                thread->context.set_gpr(2, *result);
                make_ready(*thread);
            }
            continue;
        }
        if (thread->wait.deadline_us && *thread->wait.deadline_us <= now_us_) finish_wait_timeout(*thread);
    }
    for (auto &[uid, timer] : vtimers) {
        if (!timer.active || timer.handler == 0u || vtimer_value(timer) < timer.schedule_us) continue;
        const SceUID timer_uid = uid;
        auto &memory = runtime_->memory();
        const std::uint64_t schedule = timer.schedule_us;
        const std::uint64_t current = vtimer_value(timer);
        memory.store32(kVTimerClockScratch, static_cast<std::uint32_t>(schedule));
        memory.store32(kVTimerClockScratch + 4u, static_cast<std::uint32_t>(schedule >> 32u));
        memory.store32(kVTimerClockScratch + 8u, static_cast<std::uint32_t>(current));
        memory.store32(kVTimerClockScratch + 12u, static_cast<std::uint32_t>(current >> 32u));
        InterruptCall call{};
        call.function = timer.handler;
        call.arguments = {
            static_cast<std::uint32_t>(timer_uid), kVTimerClockScratch, kVTimerClockScratch + 8u, timer.common};
        call.on_return = [timer_uid, schedule](std::uint32_t next) {
            auto found = kernel().vtimers.find(timer_uid);
            if (found == kernel().vtimers.end()) return;
            if (next == 0u) {
                found->second.handler = 0u;
                return;
            }
            found->second.schedule_us = schedule + next;
        };
        timer.schedule_us = UINT64_MAX;
        queue_interrupt(std::move(call));
    }
}

void Kernel::finish_wait_timeout(Thread &thread) {
    if (thread.wait.type == WaitType::Delay) {
        make_ready(thread);
        return;
    }
    remove_waiter(thread);
    if (thread.wait.timeout_address != 0u) runtime_->memory().store32(thread.wait.timeout_address, 0u);
    thread.context.set_gpr(2, error::kWaitTimeout);
    make_ready(thread);
}

void Kernel::remove_waiter(Thread &thread) {
    const auto erase = [&](std::deque<SceUID> &waiters) {
        waiters.erase(std::remove(waiters.begin(), waiters.end(), thread.uid), waiters.end());
    };
    switch (thread.wait.type) {
    case WaitType::Semaphore:
        if (auto found = semaphores.find(thread.wait.object); found != semaphores.end()) erase(found->second.waiters);
        break;
    case WaitType::EventFlag:
        if (auto found = event_flags.find(thread.wait.object); found != event_flags.end()) erase(found->second.waiters);
        break;
    case WaitType::Mutex:
        if (auto found = mutexes.find(thread.wait.object); found != mutexes.end()) erase(found->second.waiters);
        break;
    default:
        break;
    }
}

std::string Kernel::describe_threads() const {
    std::string report = "threads (virtual time " + std::to_string(now_us_ / 1000u) + " ms, vblanks " +
        std::to_string(vblank_count_) + "):";
    for (const auto &[uid, thread] : threads_) {
        report += "\n  uid=" + std::to_string(uid) + " " + thread->name +
            " prio=" + psprecomp::hex32(thread->priority) + " " + status_name(thread->status);
        if (thread->status == ThreadStatus::Waiting) {
            report +=
                std::string(" wait=") + wait_name(thread->wait.type) + " object=" + std::to_string(thread->wait.object);
            if (thread->wait.type == WaitType::EventFlag) {
                report +=
                    " bits=" + psprecomp::hex32(thread->wait.value) + " mode=" + psprecomp::hex32(thread->wait.mode);
                const auto flag = event_flags.find(thread->wait.object);
                if (flag != event_flags.end()) report += " pattern=" + psprecomp::hex32(flag->second.pattern);
            }
            if (thread->wait.type == WaitType::Semaphore) {
                const auto sema = semaphores.find(thread->wait.object);
                report += " want=" + std::to_string(thread->wait.value);
                if (sema != semaphores.end())
                    report += " count=" + std::to_string(sema->second.count) + " name=" + sema->second.name;
            }
            if (thread->wait.deadline_us)
                report += " deadline=" + std::to_string(*thread->wait.deadline_us / 1000u) + "ms";
        }
        if (thread->status != ThreadStatus::Dormant) report += " pc=" + psprecomp::hex32(thread->context.pc);
    }
    return report;
}

void Kernel::on_starvation(AllegrexContext &ctx) {
    if (interrupt_active_ || current_thread() == nullptr) return;
    advance_clock(now_us_ + kStarvationQuantumUs);
    process_timers();
    if (interrupts_enabled_ && !pending_interrupts_.empty()) {
        interrupted_context_ = ctx;
        interrupted_idle_ = false;
        (void)begin_pending_interrupt(ctx);
        return;
    }
    if (!dispatch_enabled_) return;
    Thread *best = best_ready_thread();
    if (best != nullptr && best->priority <= current_thread()->priority) {
        save_current(ctx, ThreadStatus::Ready);
        switch_to(ctx, *best);
    }
}

void Kernel::cancel_waiters(std::deque<SceUID> &waiters, std::uint32_t result) {
    for (const SceUID uid : waiters) {
        if (Thread *thread = find_thread(uid); thread != nullptr && thread->status == ThreadStatus::Waiting)
            wake(*thread, result);
    }
    waiters.clear();
}

void Kernel::release_semaphore_waiters(SceUID uid) {
    auto found = semaphores.find(uid);
    if (found == semaphores.end()) return;
    Semaphore &sema = found->second;
    while (!sema.waiters.empty()) {
        Thread *thread = find_thread(sema.waiters.front());
        if (thread == nullptr || thread->status != ThreadStatus::Waiting) {
            sema.waiters.pop_front();
            continue;
        }
        const auto requested = static_cast<std::int32_t>(thread->wait.value);
        if (requested > sema.count) break;
        sema.count -= requested;
        sema.waiters.pop_front();
        wake(*thread, 0u);
    }
}

bool Kernel::event_flag_matches(std::uint32_t pattern, std::uint32_t bits, std::uint32_t mode) noexcept {
    return (mode & 1u) != 0u ? (pattern & bits) != 0u : (pattern & bits) == bits;
}

void Kernel::release_event_flag_waiters(SceUID uid) {
    auto found = event_flags.find(uid);
    if (found == event_flags.end()) return;
    EventFlag &flag = found->second;
    for (auto it = flag.waiters.begin(); it != flag.waiters.end();) {
        Thread *thread = find_thread(*it);
        if (thread == nullptr || thread->status != ThreadStatus::Waiting) {
            it = flag.waiters.erase(it);
            continue;
        }
        if (!event_flag_matches(flag.pattern, thread->wait.value, thread->wait.mode)) {
            ++it;
            continue;
        }
        if (thread->wait.out_address != 0u) runtime_->memory().store32(thread->wait.out_address, flag.pattern);
        if ((thread->wait.mode & 0x10u) != 0u)
            flag.pattern = 0u;
        else if ((thread->wait.mode & 0x20u) != 0u)
            flag.pattern &= ~thread->wait.value;
        it = flag.waiters.erase(it);
        wake(*thread, 0u);
    }
}

void Kernel::release_mutex_waiters(SceUID uid) {
    auto found = mutexes.find(uid);
    if (found == mutexes.end()) return;
    Mutex &mutex = found->second;
    while (mutex.lock_count == 0 && !mutex.waiters.empty()) {
        Thread *thread = find_thread(mutex.waiters.front());
        mutex.waiters.pop_front();
        if (thread == nullptr || thread->status != ThreadStatus::Waiting) continue;
        mutex.owner = thread->uid;
        mutex.lock_count = static_cast<std::int32_t>(thread->wait.value);
        wake(*thread, 0u);
    }
}

std::uint64_t Kernel::vtimer_value(const VTimer &timer) const noexcept {
    return timer.active ? timer.accumulated_us + (now_us_ - timer.base_us) : timer.accumulated_us;
}

std::int32_t Kernel::allocate_block(
    const std::string &name, std::uint32_t type, std::uint32_t size, std::uint32_t address_or_alignment) {
    if (size == 0u) return static_cast<std::int32_t>(error::kIllegalArgument);
    std::uint32_t alignment = kMemoryGranularity;
    if ((type == 3u || type == 4u) && address_or_alignment != 0u) {
        if ((address_or_alignment & (address_or_alignment - 1u)) != 0u)
            return static_cast<std::int32_t>(error::kIllegalArgument);
        alignment = std::max(alignment, address_or_alignment);
    }
    const std::uint32_t aligned_size = align_up(size, kMemoryGranularity);

    std::optional<std::uint32_t> address;
    if (type == 0u || type == 3u) {
        for (const FreeRange &range : free_ranges_) {
            const std::uint32_t start = align_up(range.address, alignment);
            if (start + aligned_size <= range.address + range.size) {
                address = start;
                break;
            }
        }
    } else if (type == 1u || type == 4u) {
        for (auto it = free_ranges_.rbegin(); it != free_ranges_.rend(); ++it) {
            const std::uint64_t end = static_cast<std::uint64_t>(it->address) + it->size;
            if (end < aligned_size) continue;
            const std::uint32_t start = static_cast<std::uint32_t>(end - aligned_size) & ~(alignment - 1u);
            if (start >= it->address) {
                address = start;
                break;
            }
        }
    } else if (type == 2u) {
        const std::uint32_t start = address_or_alignment & ~(kMemoryGranularity - 1u);
        for (const FreeRange &range : free_ranges_) {
            if (start >= range.address && start + aligned_size <= range.address + range.size) {
                address = start;
                break;
            }
        }
    } else {
        return static_cast<std::int32_t>(error::kIllegalMemblockType);
    }
    if (!address) return static_cast<std::int32_t>(error::kNoMemory);

    for (auto it = free_ranges_.begin(); it != free_ranges_.end(); ++it) {
        if (*address < it->address || *address + aligned_size > it->address + it->size) continue;
        const FreeRange before{it->address, *address - it->address};
        const FreeRange after{*address + aligned_size, it->address + it->size - (*address + aligned_size)};
        it = free_ranges_.erase(it);
        if (after.size != 0u) it = free_ranges_.insert(it, after);
        if (before.size != 0u) free_ranges_.insert(it, before);
        break;
    }
    const SceUID uid = allocate_uid();
    blocks_.emplace(uid, MemoryBlock{name, *address, aligned_size});
    if (trace_enabled())
        std::cerr << "[kernel] alloc " << name << " size=" << psprecomp::hex32(size) << " -> "
                  << psprecomp::hex32(*address) << " uid=" << uid << "\n";
    return uid;
}

std::int32_t Kernel::free_block(SceUID uid) {
    const auto found = blocks_.find(uid);
    if (found == blocks_.end()) return static_cast<std::int32_t>(error::kIllegalMemblock);
    FreeRange freed{found->second.address, found->second.size};
    blocks_.erase(found);
    auto position = std::lower_bound(free_ranges_.begin(), free_ranges_.end(), freed,
        [](const FreeRange &a, const FreeRange &b) { return a.address < b.address; });
    position = free_ranges_.insert(position, freed);
    if (position + 1 != free_ranges_.end() && position->address + position->size == (position + 1)->address) {
        position->size += (position + 1)->size;
        free_ranges_.erase(position + 1);
    }
    if (position != free_ranges_.begin() && (position - 1)->address + (position - 1)->size == position->address) {
        (position - 1)->size += position->size;
        free_ranges_.erase(position);
    }
    return 0;
}

const MemoryBlock *Kernel::find_block(SceUID uid) const {
    const auto found = blocks_.find(uid);
    return found != blocks_.end() ? &found->second : nullptr;
}

std::uint32_t Kernel::free_memory() const noexcept {
    std::uint32_t total = 0u;
    for (const FreeRange &range : free_ranges_) total += range.size;
    return total;
}

void Kernel::queue_interrupt(InterruptCall call) {
    pending_interrupts_.push_back(std::move(call));
}

void Kernel::notify_callback(SceUID callback, std::uint32_t argument) {
    const auto found = callbacks.find(callback);
    if (found == callbacks.end()) return;
    ++found->second.notify_count;
    found->second.notify_argument = argument;
    found->second.pending = true;
    if (trace_enabled())
        std::cerr << "[kernel] notify callback " << callback << " " << found->second.name
                  << " arg=" << psprecomp::hex32(argument) << "\n";
}

bool Kernel::deliver_callbacks() {
    Thread *thread = current_thread();
    if (thread == nullptr || interrupt_active_) return false;
    bool queued = false;
    for (auto &[uid, callback] : callbacks) {
        if (!callback.pending || callback.owner != thread->uid || callback.function == 0u) continue;
        callback.pending = false;
        InterruptCall call{};
        call.function = callback.function;
        call.arguments = {callback.notify_count, callback.notify_argument, callback.argument, 0u};
        callback.notify_count = 0u;
        queue_interrupt(std::move(call));
        queued = true;
        if (trace_enabled()) std::cerr << "[kernel] deliver callback " << uid << " " << callback.name << "\n";
    }
    return queued;
}

void Kernel::on_vblank() {
    ++vblank_count_;
    for (auto &[uid, thread] : threads_) {
        (void)uid;
        if (thread->status == ThreadStatus::Waiting && thread->wait.type == WaitType::VBlank)
            wake(*thread, thread->context.gpr[2]);
    }
    const auto handlers = sub_interrupts.find(kVBlankInterrupt);
    if (handlers == sub_interrupts.end()) return;
    for (const auto &[sub, handler] : handlers->second) {
        if (!handler.enabled || handler.handler == 0u) continue;
        InterruptCall call{};
        call.function = handler.handler;
        call.arguments = {sub, handler.argument, 0u, 0u};
        queue_interrupt(std::move(call));
    }
}

bool Kernel::begin_pending_interrupt(AllegrexContext &ctx) {
    if (pending_interrupts_.empty()) return false;
    InterruptCall call = std::move(pending_interrupts_.front());
    pending_interrupts_.pop_front();
    interrupt_active_ = true;
    interrupt_on_return_ = std::move(call.on_return);
    ctx = pristine_context_;
    for (std::uint32_t i = 0; i < 4u; ++i) ctx.set_gpr(4u + i, call.arguments[i]);
    ctx.set_gpr(29, kInterruptStackTop - kThreadArgumentHome);
    ctx.set_gpr(31, kInterruptReturnStub);
    ctx.pc = call.function;
    psprecomp::set_runtime_thread_identity(kInterruptIdentity, "interrupt");
    return true;
}

void Kernel::interrupt_return_stub(AllegrexContext &ctx) {
    const std::uint32_t result = ctx.gpr[2];
    interrupt_active_ = false;
    if (interrupt_on_return_) {
        auto on_return = std::move(interrupt_on_return_);
        interrupt_on_return_ = nullptr;
        on_return(result);
    }
    if (interrupts_enabled_ && begin_pending_interrupt(ctx)) return;

    if (interrupted_idle_ || current_thread() == nullptr) {
        interrupted_idle_ = false;
        current_uid_ = 0;
        schedule(ctx);
        return;
    }
    ctx = interrupted_context_;
    Thread *current = current_thread();
    psprecomp::set_runtime_thread_identity(current->uid, current->name);
    if (!dispatch_enabled_) return;
    Thread *best = best_ready_thread();
    if (best != nullptr && best->priority < current->priority) {
        save_current(ctx, ThreadStatus::Ready);
        switch_to(ctx, *best);
    }
}

void Kernel::thread_exit_stub(AllegrexContext &ctx) {
    exit_current_thread(ctx, static_cast<std::int32_t>(ctx.gpr[2]),
        current_thread() != nullptr && current_thread()->name == "module_start");
}

void Kernel::call_guest(AllegrexContext &ctx, std::uint32_t function, const std::array<std::uint32_t, 4> &arguments,
    GuestCallReturn on_return) {
    guest_calls_[current_uid_].push_back(GuestCall{ctx.gpr[31], std::move(on_return)});
    for (std::uint32_t i = 0; i < 4u; ++i) ctx.set_gpr(4u + i, arguments[i]);
    ctx.set_gpr(31, kGuestCallReturnStub);
    ctx.pc = function;
}

void Kernel::guest_call_return_stub(AllegrexContext &ctx) {
    auto found = guest_calls_.find(current_uid_);
    if (found == guest_calls_.end() || found->second.empty()) {
        runtime_->stop("guest call returned in a thread that made none");
        return;
    }
    GuestCall call = std::move(found->second.back());
    found->second.pop_back();
    if (found->second.empty()) guest_calls_.erase(found);
    ctx.set_gpr(31, call.return_address);
    ctx.pc = call.return_address;
    call.on_return(ctx, ctx.gpr[2]);
}

void Kernel::idle_stub(AllegrexContext &ctx) {
    current_uid_ = 0;
    schedule(ctx);
}

bool Kernel::snapshot_safe() const noexcept {
    if (interrupt_active_ || !pending_interrupts_.empty() || interrupt_on_return_ || !guest_calls_.empty()) {
        return false;
    }
    for (const auto &[uid, thread] : threads_) {
        (void)uid;
        if (thread && thread->status == ThreadStatus::Waiting && thread->wait.type == WaitType::Host) return false;
    }
    return true;
}

void Kernel::serialize_state(BinaryWriter &out) const {
    out.write_pod(gp_);
    out.write_pod(pristine_context_);
    out.write_pod(idle_vblanks_);
    out.write_pod(next_uid_);
    out.write_pod(current_uid_);
    out.write_pod(next_ready_sequence_);
    out.write_pod(now_us_);
    out.write_pod(next_vblank_us_);
    out.write_pod(vblank_count_);
    out.write_bool(dispatch_enabled_);
    out.write_bool(interrupts_enabled_);

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(threads_.size()));
    for (const auto &[uid, thread] : threads_) {
        out.write_pod(uid);
        out.write_pod(thread->uid);
        out.write_string(thread->name);
        out.write_pod(thread->entry);
        out.write_pod(thread->priority);
        out.write_pod(thread->initial_priority);
        out.write_pod(thread->attributes);
        out.write_pod(thread->stack_size);
        out.write_pod(thread->stack_bottom);
        out.write_pod(thread->control_block);
        out.write_pod(thread->gp);
        out.write_pod(thread->stack_block);
        out.write_pod(thread->status);
        out.write_pod(thread->context);
        out.write_pod(thread->wait.type);
        out.write_pod(thread->wait.object);
        out.write_pod(thread->wait.value);
        out.write_pod(thread->wait.mode);
        out.write_pod(thread->wait.out_address);
        out.write_pod(thread->wait.timeout_address);
        out.write_bool(thread->wait.deadline_us.has_value());
        out.write_pod<std::uint64_t>(thread->wait.deadline_us.value_or(0u));
        out.write_pod(thread->exit_status);
        out.write_pod(thread->wakeup_count);
        out.write_pod(thread->ready_sequence);
    }

    const auto write_waiters = [&](const std::deque<SceUID> &q) {
        out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(q.size()));
        for (const SceUID id : q) out.write_pod(id);
    };

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(semaphores.size()));
    for (const auto &[uid, sema] : semaphores) {
        out.write_pod(uid);
        out.write_string(sema.name);
        out.write_pod(sema.attributes);
        out.write_pod(sema.count);
        out.write_pod(sema.max_count);
        write_waiters(sema.waiters);
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(event_flags.size()));
    for (const auto &[uid, flag] : event_flags) {
        out.write_pod(uid);
        out.write_string(flag.name);
        out.write_pod(flag.attributes);
        out.write_pod(flag.pattern);
        write_waiters(flag.waiters);
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(mutexes.size()));
    for (const auto &[uid, mtx] : mutexes) {
        out.write_pod(uid);
        out.write_string(mtx.name);
        out.write_pod(mtx.attributes);
        out.write_pod(mtx.owner);
        out.write_pod(mtx.lock_count);
        write_waiters(mtx.waiters);
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(callbacks.size()));
    for (const auto &[uid, cb] : callbacks) {
        out.write_pod(uid);
        out.write_string(cb.name);
        out.write_pod(cb.function);
        out.write_pod(cb.argument);
        out.write_pod(cb.owner);
        out.write_pod(cb.notify_count);
        out.write_pod(cb.notify_argument);
        out.write_bool(cb.pending);
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(vtimers.size()));
    for (const auto &[uid, vt] : vtimers) {
        out.write_pod(uid);
        out.write_string(vt.name);
        out.write_bool(vt.active);
        out.write_pod(vt.base_us);
        out.write_pod(vt.accumulated_us);
        out.write_pod(vt.schedule_us);
        out.write_pod(vt.handler);
        out.write_pod(vt.common);
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(sub_interrupts.size()));
    for (const auto &[intr, table] : sub_interrupts) {
        out.write_pod(intr);
        out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(table.size()));
        for (const auto &[sub, handler] : table) {
            out.write_pod(sub);
            out.write_pod(handler);
        }
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(blocks_.size()));
    for (const auto &[uid, block] : blocks_) {
        out.write_pod(uid);
        out.write_string(block.name);
        out.write_pod(block.address);
        out.write_pod(block.size);
    }

    out.write_pod<std::uint32_t>(static_cast<std::uint32_t>(free_ranges_.size()));
    for (const auto &range : free_ranges_) out.write_pod(range);
}

bool Kernel::deserialize_state(BinaryReader &in, AllegrexContext &active_ctx) {
    std::uint32_t gp{};
    AllegrexContext pristine{};
    std::uint64_t idle_vblanks{}, next_ready{}, now_us{}, next_vblank{}, vblank_count{};
    SceUID next_uid{}, current_uid{};
    bool dispatch_en{}, interrupts_en{};
    if (!in.read_pod(gp) || !in.read_pod(pristine) || !in.read_pod(idle_vblanks) || !in.read_pod(next_uid) ||
        !in.read_pod(current_uid) || !in.read_pod(next_ready) || !in.read_pod(now_us) ||
        !in.read_pod(next_vblank) || !in.read_pod(vblank_count) || !in.read_bool(dispatch_en) ||
        !in.read_bool(interrupts_en)) {
        return false;
    }

    std::uint32_t thread_count = 0u;
    if (!in.read_pod(thread_count) || thread_count > 4096u) return false;
    std::map<SceUID, std::unique_ptr<Thread>> new_threads;
    for (std::uint32_t i = 0; i < thread_count; ++i) {
        SceUID key{};
        auto th = std::make_unique<Thread>();
        bool has_deadline = false;
        std::uint64_t deadline = 0u;
        if (!in.read_pod(key) || !in.read_pod(th->uid) || !in.read_string(th->name) || !in.read_pod(th->entry) ||
            !in.read_pod(th->priority) || !in.read_pod(th->initial_priority) || !in.read_pod(th->attributes) ||
            !in.read_pod(th->stack_size) || !in.read_pod(th->stack_bottom) || !in.read_pod(th->control_block) ||
            !in.read_pod(th->gp) || !in.read_pod(th->stack_block) || !in.read_pod(th->status) ||
            !in.read_pod(th->context) || !in.read_pod(th->wait.type) || !in.read_pod(th->wait.object) ||
            !in.read_pod(th->wait.value) || !in.read_pod(th->wait.mode) || !in.read_pod(th->wait.out_address) ||
            !in.read_pod(th->wait.timeout_address) || !in.read_bool(has_deadline) || !in.read_pod(deadline) ||
            !in.read_pod(th->exit_status) || !in.read_pod(th->wakeup_count) || !in.read_pod(th->ready_sequence)) {
            return false;
        }
        if (th->wait.type == WaitType::Host) return false;
        if (has_deadline) th->wait.deadline_us = deadline;
        new_threads.emplace(key, std::move(th));
    }

    const auto read_waiters = [&](std::deque<SceUID> &q) -> bool {
        std::uint32_t count = 0u;
        if (!in.read_pod(count) || count > 4096u) return false;
        q.clear();
        for (std::uint32_t i = 0; i < count; ++i) {
            SceUID id{};
            if (!in.read_pod(id)) return false;
            q.push_back(id);
        }
        return true;
    };

    std::uint32_t sema_count = 0u;
    if (!in.read_pod(sema_count) || sema_count > 4096u) return false;
    std::map<SceUID, Semaphore> new_semas;
    for (std::uint32_t i = 0; i < sema_count; ++i) {
        SceUID uid{};
        Semaphore s{};
        if (!in.read_pod(uid) || !in.read_string(s.name) || !in.read_pod(s.attributes) || !in.read_pod(s.count) ||
            !in.read_pod(s.max_count) || !read_waiters(s.waiters)) {
            return false;
        }
        new_semas.emplace(uid, std::move(s));
    }

    std::uint32_t ef_count = 0u;
    if (!in.read_pod(ef_count) || ef_count > 4096u) return false;
    std::map<SceUID, EventFlag> new_ef;
    for (std::uint32_t i = 0; i < ef_count; ++i) {
        SceUID uid{};
        EventFlag ef{};
        if (!in.read_pod(uid) || !in.read_string(ef.name) || !in.read_pod(ef.attributes) ||
            !in.read_pod(ef.pattern) || !read_waiters(ef.waiters)) {
            return false;
        }
        new_ef.emplace(uid, std::move(ef));
    }

    std::uint32_t mtx_count = 0u;
    if (!in.read_pod(mtx_count) || mtx_count > 4096u) return false;
    std::map<SceUID, Mutex> new_mtx;
    for (std::uint32_t i = 0; i < mtx_count; ++i) {
        SceUID uid{};
        Mutex m{};
        if (!in.read_pod(uid) || !in.read_string(m.name) || !in.read_pod(m.attributes) ||
            !in.read_pod(m.owner) || !in.read_pod(m.lock_count) || !read_waiters(m.waiters)) {
            return false;
        }
        new_mtx.emplace(uid, std::move(m));
    }

    std::uint32_t cb_count = 0u;
    if (!in.read_pod(cb_count) || cb_count > 4096u) return false;
    std::map<SceUID, Callback> new_cb;
    for (std::uint32_t i = 0; i < cb_count; ++i) {
        SceUID uid{};
        Callback cb{};
        if (!in.read_pod(uid) || !in.read_string(cb.name) || !in.read_pod(cb.function) ||
            !in.read_pod(cb.argument) || !in.read_pod(cb.owner) || !in.read_pod(cb.notify_count) ||
            !in.read_pod(cb.notify_argument) || !in.read_bool(cb.pending)) {
            return false;
        }
        new_cb.emplace(uid, std::move(cb));
    }

    std::uint32_t vt_count = 0u;
    if (!in.read_pod(vt_count) || vt_count > 4096u) return false;
    std::map<SceUID, VTimer> new_vt;
    for (std::uint32_t i = 0; i < vt_count; ++i) {
        SceUID uid{};
        VTimer vt{};
        if (!in.read_pod(uid) || !in.read_string(vt.name) || !in.read_bool(vt.active) || !in.read_pod(vt.base_us) ||
            !in.read_pod(vt.accumulated_us) || !in.read_pod(vt.schedule_us) || !in.read_pod(vt.handler) ||
            !in.read_pod(vt.common)) {
            return false;
        }
        new_vt.emplace(uid, std::move(vt));
    }

    std::uint32_t si_outer = 0u;
    if (!in.read_pod(si_outer) || si_outer > 256u) return false;
    std::map<std::uint32_t, std::map<std::uint32_t, SubInterruptHandler>> new_si;
    for (std::uint32_t i = 0; i < si_outer; ++i) {
        std::uint32_t intr{}, inner_count{};
        if (!in.read_pod(intr) || !in.read_pod(inner_count) || inner_count > 1024u) return false;
        auto &table = new_si[intr];
        for (std::uint32_t j = 0; j < inner_count; ++j) {
            std::uint32_t sub{};
            SubInterruptHandler h{};
            if (!in.read_pod(sub) || !in.read_pod(h)) return false;
            table.emplace(sub, h);
        }
    }

    std::uint32_t blk_count = 0u;
    if (!in.read_pod(blk_count) || blk_count > 16384u) return false;
    std::map<SceUID, MemoryBlock> new_blocks;
    for (std::uint32_t i = 0; i < blk_count; ++i) {
        SceUID uid{};
        MemoryBlock b{};
        if (!in.read_pod(uid) || !in.read_string(b.name) || !in.read_pod(b.address) || !in.read_pod(b.size)) {
            return false;
        }
        new_blocks.emplace(uid, std::move(b));
    }

    std::uint32_t fr_count = 0u;
    if (!in.read_pod(fr_count) || fr_count > 16384u) return false;
    std::vector<FreeRange> new_fr(fr_count);
    for (std::uint32_t i = 0; i < fr_count; ++i) {
        if (!in.read_pod(new_fr[i])) return false;
    }

    gp_ = gp;
    pristine_context_ = pristine;
    idle_vblanks_ = idle_vblanks;
    next_uid_ = next_uid;
    current_uid_ = current_uid;
    next_ready_sequence_ = next_ready;
    now_us_ = now_us;
    next_vblank_us_ = next_vblank;
    vblank_count_ = vblank_count;
    dispatch_enabled_ = dispatch_en;
    interrupts_enabled_ = interrupts_en;
    pacing_started_ = false;
    interrupt_active_ = false;
    interrupted_idle_ = false;
    interrupt_on_return_ = nullptr;
    pending_interrupts_.clear();
    guest_calls_.clear();

    threads_ = std::move(new_threads);
    semaphores = std::move(new_semas);
    event_flags = std::move(new_ef);
    mutexes = std::move(new_mtx);
    callbacks = std::move(new_cb);
    vtimers = std::move(new_vt);
    sub_interrupts = std::move(new_si);
    blocks_ = std::move(new_blocks);
    free_ranges_ = std::move(new_fr);

    if (Thread *cur = current_thread(); cur != nullptr) {
        active_ctx = cur->context;
        psprecomp::set_runtime_thread_identity(cur->uid, cur->name);
    } else {
        psprecomp::set_runtime_thread_identity(kIdleIdentity, "idle");
    }
    if (runtime_ != nullptr) runtime_->invalidate_chain_context();
    return true;
}

} // namespace p2_psp
