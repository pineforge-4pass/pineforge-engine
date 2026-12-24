// SPDX-License-Identifier: Apache-2.0
// On a market that never closes, a chart's period can fail to divide the day. The day's last
// bar is shorter then and ends at midnight, where the next day's first bar opens. An order at
// market that is sent at its close trades at midnight, and not one bar later: over a history,
// on closed live bars and on live trades. All prices are made up.
#include "native_current_fixture.hpp"

#include <cstdint>
#include <vector>

using namespace r4_test;

namespace {

constexpr std::int64_t minute = 60'000;

struct Case {
    const char* name;
    const char* period;
    const char* zone;
    std::int64_t day; // its first midnight, in milliseconds
    // The openings of its last two bars, its end, and the opening of the bar behind that one.
    int opens[4];     // in minutes since that midnight
};

const Case cases[] = {
    // Monday, 6 January 2025: 1440 = 205 * 7 + 5.
    {"bars of 7 minutes", "7", "UTC", T, {1428, 1435, 1440, 1447}},
    // Sunday, 9 March 2025, has 23 hours: 1380 = 30 * 45 + 30.
    {"bars of 45 minutes, clock forward", "45", "America/New_York", 1'741'496'400'000, {1305, 1350, 1380, 1425}},
    // Sunday, 2 November 2025, has 25 hours: 1500 = 33 * 45 + 15.
    {"bars of 45 minutes, clock back", "45", "America/New_York", 1'762'056'000'000, {1440, 1485, 1500, 1545}},
};

enum class Way { History, LiveBars, LiveTrades };

void check(const Case& c, Way way) {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 2) put(h, tx(1)); // at the close of the day's last bar
    };
    auto setup = spec("order-at-midnight");
    setup.input_tf = setup.script_tf = c.period;
    setup.timezone = c.zone;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);

    // The bars stand still at 10, 20, 30 and 40.
    std::vector<Bar> bars;
    for (const int opens : c.opens) {
        const double price = 10.0 * double(bars.size() + 1);
        bars.push_back({price, price, price, price, 1, c.day + opens * minute});
    }
    if (way == Way::History) {
        host.run(bars.data(), int(bars.size()));
    } else {
        REQUIRE(host.stream_begin(bars.data(), 1, c.period, c.period));
        for (std::size_t i = 1; i < bars.size(); ++i)
            REQUIRE(way == Way::LiveBars
                        ? host.stream_push_bar(bars[i])
                        : host.stream_push_tick({bars[i].timestamp, i, bars[i].open, 1}));
        REQUIRE(host.stream_end(false));
    }
    CHECK(host.last_error().empty());

    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    near(fills.front().resolved_price, 30); // 40 is one bar late
}

} // namespace

int main() {
    for (const auto& c : cases)
        test(c.name, [&] {
            check(c, Way::History);
            check(c, Way::LiveBars);
            check(c, Way::LiveTrades);
        });
    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures != 0;
}
