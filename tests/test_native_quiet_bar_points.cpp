// SPDX-License-Identifier: Apache-2.0
// What the driver makes of a bar on which nothing trades, counted in steps instead of
// seconds.
//
// The prices of such a bar take their numbers together, and what they leave follows from the
// lowest, the highest and the last of them. A price behind the opening becomes a point of its
// own only where somebody needs one: a run that keeps every event has a row for each.
//
// The opening of a run has no price before it, so its first bar is walked up to its second
// price, and that is one point. A run without a log makes this one, however many bars it has.
// A run with a log makes three a bar: the high, the low and the close.
//
// The work counters are part of the debug library.
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

constexpr int kBars = 100;

// Counts on this thread while it stands.
struct Watch {
    TradeWork work;
    TradeWork* before = std::exchange(TradeWork::active, &work);
    ~Watch() { TradeWork::active = before; }
};

// The program holds one unit from the second bar on. With `exits` a stop and a target wait
// that no price reaches. They meet their lot at the opening of the third bar.
std::uint64_t points_of_a_run(NativeEventRetention retention, bool exits) {
    Host host;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        REQUIRE(h.lots().size() == (h.calculations > 1 ? 1u : 0u));
        if (h.calculations != 2 || !exits) return;
        auto stop = reduce(1, "stop"), target = reduce(1, "target");
        stop.trigger = no::Stop{50.0};
        target.trigger = no::Limit{200.0};
        put(h, stop);
        put(h, target);
    };
    std::vector<Bar> rows;
    for (int i = 0; i < kBars; ++i) rows.push_back({100, 103, 98, 101, 1, T + int64_t(i) * 60000});
    auto terms = spec("quiet-bar-points");
    terms.event_retention = retention;
    terms.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(terms).status == NativeSetupStatus::Applied);
    Watch watch;
    host.run(rows.data(), kBars);
    completed(host);
    REQUIRE(host.calculations == kBars);
    return watch.work.points;
}

void a_point_only_for_a_log() {
    for (const bool exits : {false, true}) {
        const auto counted = points_of_a_run(NativeEventRetention::Window, exits);
        const auto logged = points_of_a_run(NativeEventRetention::Full, exits);
        std::printf("%d bars%s: %llu points without a log, want 1; %llu with one, want %d\n", kBars,
                    exits ? " with two far exits" : "", static_cast<unsigned long long>(counted),
                    static_cast<unsigned long long>(logged), 3 * kBars);
        CHECK(counted == 1);
        CHECK(logged == 3u * kBars);
    }
}

} // namespace

int main() {
    test("a point only for a log", a_point_only_for_a_log);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
