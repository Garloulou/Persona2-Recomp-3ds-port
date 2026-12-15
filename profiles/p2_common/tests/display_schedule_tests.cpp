#include "p2_display_schedule.hpp"

#include <cmath>
#include <iostream>

int main() {
    using namespace std::chrono_literals;
    using p2_psp::DisplaySchedule;

    const DisplaySchedule::Time start{};
    for (const auto period : {33'333us, 16'666us, 8'333us}) {
        DisplaySchedule schedule;
        if (schedule.take_due(start, period)) return 1;
        schedule.latch(start);
        const auto first = schedule.take_due(start, period);
        if (first != start || schedule.next() != start + period) return 2;

        const float expected = static_cast<float>(period.count()) / 33'333.0f;
        if (std::abs(schedule.interpolation(*first, period, 33'333us) - expected) > 0.001f) return 3;
        if (schedule.take_due(start + period - 1us, period)) return 4;

        const auto late = start + period * 4 + 1us;
        if (schedule.take_due(late, period) != start + period * 4 ||
            schedule.take_due(late, period) || schedule.next() != start + period * 5) return 5;
        if (schedule.interpolation(late, period, 33'333us) != 1.0f) return 6;

        schedule.latch(late);
        if (schedule.next() != start + period * 5) return 7;
        schedule.reset();
        if (schedule.next() || schedule.take_due(late, period)) return 8;
        schedule.latch(late);
        if (schedule.take_due(late, period) != late) return 9;
    }

    p2_psp::DisplayPollGuard polls;
    // Separate readers, even at the same address, must not delay one another.
    if (polls.should_yield(1, 1, 12) || polls.should_yield(1, 2, 12) ||
        polls.should_yield(1, 2, 16) || polls.should_yield(1, 2, 16)) return 10;
    if (polls.should_yield(2, 2, 16) || polls.should_yield(2, 2, 16)) return 11;
    if (!polls.should_yield(2, 2, 16) || polls.should_yield(2, 2, 16)) return 12;
    for (unsigned i = 0; i < 64; ++i) {
        if (polls.should_yield(3, 2, i % 2) != (i == 63)) return 13;
    }

    std::cout << "Display scheduling and guest polling passed.\n";
}
