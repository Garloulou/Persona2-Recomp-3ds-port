#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>

namespace p2_psp {

enum class TimingPhase { Guest, Pacing, Render, Present };

#if defined(__3DS__)
class FrameTiming {
public:
    using Clock = std::chrono::steady_clock;

    explicit FrameTiming(TimingPhase) noexcept {}
    FrameTiming(const FrameTiming &) = delete;
    FrameTiming &operator=(const FrameTiming &) = delete;
    ~FrameTiming() = default;

    static void report(bool, bool = false) noexcept {}
};
#else
class FrameTiming {
public:
    using Clock = std::chrono::steady_clock;

    explicit FrameTiming(TimingPhase phase) : enabled_(enabled()) {
        if (!enabled_) return;
        previous_ = current_;
        switch_to(static_cast<int>(phase));
        ++samples_[current_];
    }
    FrameTiming(const FrameTiming &) = delete;
    FrameTiming &operator=(const FrameTiming &) = delete;

    ~FrameTiming() {
        if (enabled_) switch_to(previous_);
    }

    static void report(bool headless, bool final = false) {
        if (!enabled()) return;
        const auto now = Clock::now();
        if (!final && now - window_ < std::chrono::seconds(1)) return;
        switch_to(current_);
        constexpr std::array labels{"guest", "pacing", "render", "present"};
        std::cout << "[frame-timing] headless=" << headless;
        for (std::size_t i = 0; i < labels.size(); ++i) {
            std::cout << ' ' << labels[i] << "_us=" << totals_[i]
                      << ' ' << labels[i] << "_max_slice_us=" << maxima_[i]
                      << ' ' << labels[i] << "_calls=" << samples_[i];
        }
        std::cout << '\n';
        totals_ = {};
        maxima_ = {};
        samples_ = {};
        window_ = now;
    }

private:
    static bool enabled() {
        static const bool value = std::getenv("P2_LOG_FRAME_TIMING") != nullptr;
        return value;
    }

    static void switch_to(int phase) {
        const auto now = Clock::now();
        if (current_ >= 0) {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now - started_).count();
            totals_[current_] += us;
            maxima_[current_] = std::max(maxima_[current_], us);
        }
        if (window_ == Clock::time_point{}) window_ = now;
        current_ = phase;
        started_ = now;
    }

    bool enabled_;
    int previous_{-1};
    inline static thread_local int current_{-1};
    inline static thread_local Clock::time_point started_{};
    inline static thread_local Clock::time_point window_{};
    inline static thread_local std::array<std::chrono::microseconds::rep, 4> totals_{};
    inline static thread_local std::array<std::chrono::microseconds::rep, 4> maxima_{};
    inline static thread_local std::array<unsigned, 4> samples_{};
};
#endif

} // namespace p2_psp
