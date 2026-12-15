#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

namespace p2_psp {

// A busy loop needs to yield so virtual time can advance. Ordinary reads by
// the game and the CRI worker in the same vblank must not count as a loop.
struct DisplayPollGuard {
    std::uint64_t vblank{UINT64_MAX};
    std::uint32_t total{};
    std::int32_t uid{};
    std::uint32_t caller{};
    unsigned consecutive{};

    [[nodiscard]] bool should_yield(std::uint64_t now, std::int32_t thread, std::uint32_t ra) noexcept {
        if (vblank != now) {
            vblank = now;
            total = 0;
            consecutive = 0;
        }
        if (uid != thread || caller != ra) {
            uid = thread;
            caller = ra;
            consecutive = 0;
        }
        ++total;
        ++consecutive;
        // Bound loops that alternate between more than one polling site.
        if (consecutive < 3 && total < 64) return false;
        total = 0;
        consecutive = 0;
        return true;
    }
};

class DisplaySchedule {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Period = std::chrono::microseconds;

    void reset() noexcept {
        next_.reset();
        latch_.reset();
    }

    void latch(Time now) noexcept {
        latch_ = now;
        if (!next_) next_ = now;
    }

    [[nodiscard]] std::optional<Time> next() const noexcept { return next_; }

    [[nodiscard]] std::optional<Time> take_due(Time now, Period period) noexcept {
        if (!next_ || *next_ > now) return std::nullopt;
        // After a stall, present once for the latest slot and keep the original phase.
        const Time slot = *next_ + period * ((now - *next_) / period);
        next_ = slot + period;
        return slot;
    }

    [[nodiscard]] float interpolation(Time slot, Period display_period, Period guest_period) const noexcept {
        if (!latch_ || display_period >= guest_period) return 1.0f;
        const auto elapsed = std::chrono::duration<float>(slot - *latch_ + display_period).count();
        return std::clamp(elapsed / std::chrono::duration<float>(guest_period).count(), 0.0f, 1.0f);
    }

private:
    std::optional<Time> next_;
    std::optional<Time> latch_;
};

} // namespace p2_psp
