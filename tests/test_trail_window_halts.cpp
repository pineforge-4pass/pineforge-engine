// SPDX-License-Identifier: Apache-2.0
#include "order_reading.hpp"
#include <pineforge/exit_leg_lifecycle.hpp>

int main() {
    using namespace order_reading;
    using namespace pineforge::exit_legs;
    // Recorded on TradingView (SWXT reading).
    // Separate paths reached the stop, limit and trail on the entry bar.
    constexpr std::array available{true, true, true};
    // Recorded on TradingView (SWXT reading).
    // A best of 108 leaves the stop at 106 through the next opening touch.
    constexpr std::array best{1.0, 108.0, 108.0};

    // Check the stop before explicitly suspending it. A winning trail
    // alone cannot reveal the state of the other side of the bracket.
    Lifecycle exit;
    exit.attach(1, 1);
    exit.set_stop_price(90);
    exit.set_limit_price(120);
    exit.set_trail_price(101);
    exit.set_trail_offset(2);
    const bool stop = exit.available(Leg::Stop, 5);
    const Frame origin{1, 5, Domain::FillRecalc};
    const Suspend sleep{{Leg::Stop}, {}, ObservationWindow{origin, 102, 102}, {}};
    const auto start = exit.apply(exit.target(), {exit.target(), exit.revision(), origin, sleep});
    if (start != Result::Applied || exit.available(Leg::Stop, 5) || exit.suspended(Leg::Trail)
        || exit.retired(Leg::Trail)) {
        std::cerr << "NOT COMPARED window: expected applied, stop asleep, trail free; actual "
                  << static_cast<int>(start) << ' ' << exit.available(Leg::Stop, 5) << ' '
                  << exit.suspended(Leg::Trail) << ' ' << exit.retired(Leg::Trail) << '\n';
        return 1;
    }
    const int legs = compare("origin bar (stop, limit, trail)", available,
                             std::array{stop, exit.available(Leg::Limit, 5),
                                        exit.available(Leg::Trail, 5)});

    const Frame later{2, 5, Domain::FillRecalc};
    const auto observed = exit.apply(exit.target(), {exit.target(), exit.revision(), later,
                                                     Observe{108, 103, 1, Fold::Continue}});
    if (observed != Result::Applied && observed != Result::InvalidAction) {
        std::cerr << "NOT COMPARED observation: expected applied or excluded, actual "
                  << static_cast<int>(observed) << '\n';
        return 1;
    }
    const double same_bar = exit.trail_best();
    const Frame next{3, 6, Domain::FillRecalc};
    const auto control = exit.apply(exit.target(), {exit.target(), exit.revision(), next,
                                                    Observe{106, 103, 1, Fold::Prefix}});
    if (control != Result::Applied) {
        std::cerr << "NOT COMPARED next bar: expected applied, actual "
                  << static_cast<int>(control) << '\n';
        return 1;
    }
    return legs | compare("later halt accepted, best at that halt, best next bar", best,
                          std::array{observed == Result::Applied ? 1.0 : 0.0,
                                     same_bar, exit.trail_best()});
}
