// R5 lane MAG-INTRABAR: a retained lower bar is walked through its four
// turning points, a degenerate leg's repeated one included.
//
// deliver_intrabar_script walks each retained lower-timeframe bar as its
// open (a discrete point) and three continuous segments, one per turning
// point. A bar whose leg has zero length -- an open at its own low -- is
// walked through its repeated point too. TradingView's magnified broker walks
// an intrabar as its four ticks whatever their values
// (tests/fixtures/intrabar_margin/pm2-i3-pooc-mag-0402-2000: its first call
// is booked at an intrabar that opens at its low). A bar that traded nothing
// at one price has no way at all and is one point.
//
// One long, 20 units at 100, maintenance 0.25: equity 20p - 1000 falls
// under the requirement 5p below 66.67. Bar 2's second sub-bar opens at its
// own low, 60, and rises to 90. The machine can book the liquidation in
// the second round of that smaller open, before the price recovers.
//
// Source-free: runs in the kernel-only profile too.
#include <pineforge/native_host.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

using namespace pineforge;
namespace no = pineforge::native_order;

namespace {

int checks = 0;
int failures = 0;
#define CHECK(expr) do {                                                       \
    ++checks;                                                                  \
    if (!(expr)) { ++failures; std::printf("FAIL %d %s\n", __LINE__, #expr); } \
} while (0)

struct Probe final : NativeStrategyHost {
    int bars = 0;
    std::vector<no::MarginCallEvent> calls;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars++ == 0) submit({no::Transact{20.0}, "long", ""});
    }
    void on_native_margin_call(const no::MarginCallEvent& e) override { calls.push_back(e); }
};

const int64_t T0 = 1791190800000LL;   // Mon 5 Oct 2026 09:00 UTC
const int64_t M15 = 15 * 60000LL;
const int64_t M5 = 5 * 60000LL;

std::vector<Bar> input() {
    return {{100.0, 100.5, 99.5, 100.0, 10, T0},
            {100.0, 101.0, 99.0, 100.0, 10, T0 + M15},      // the long fills at 100
            {100.0, 100.0, 60.0, 90.0, 10, T0 + 2 * M15},   // gaps to 60 inside, recovers
            {90.0, 91.0, 89.0, 90.0, 10, T0 + 3 * M15}};
}

std::vector<Bar> finer() {
    std::vector<Bar> out;
    for (const Bar& b : input()) {
        if (b.low == 60.0) {
            out.push_back({100.0, 100.0, 95.0, 96.0, 3, b.timestamp});
            out.push_back({60.0, 90.0, 60.0, 85.0, 4, b.timestamp + M5});   // opens at its low
            out.push_back({85.0, 92.0, 84.0, 90.0, 3, b.timestamp + 2 * M5});
        } else if (b.open == 90.0) {
            out.push_back({90.0, 90.0, 90.0, 90.0, 0, b.timestamp});
            out.push_back({90.0, 91.0, 89.0, 90.0, 3, b.timestamp + M5});
            out.push_back({90.0, 90.0, 90.0, 90.0, 4, b.timestamp + 2 * M5});   // one price, traded
        } else {
            out.push_back({b.open, b.high, b.low, b.close, 3, b.timestamp});
            out.push_back({b.close, b.high, b.low, b.close, 4, b.timestamp + M5});
            out.push_back({b.close, b.high, b.low, b.close, 3, b.timestamp + 2 * M5});
        }
    }
    return out;
}

NativeRunSpec spec() {
    NativeRunSpec s;
    s.identity = {"intrabar-turning-points", 1};
    s.input_tf = "15";
    s.script_tf = "15";
    s.ticker = "P";
    s.tickerid = "PROBE:P";
    s.type = "cfd";
    s.currency = "USD";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    NativeMarginModel m;
    m.initial_long = 0.0;
    m.maintenance_long = 0.25;
    m.initial_short = 0.0;
    m.maintenance_short = 0.25;
    // A call sells four times the shortage, cut to whole steps.
    m.margin_call_multiple = 4.0;
    s.margin = m;
    IntrabarPath::lower_tf lower;
    lower.bars = finer();
    lower.tf = "5";
    s.intrabar.value = lower;
    return s;
}

void run(Probe& h) {
    const auto setup = h.configure_native(spec());
    CHECK(setup.status == NativeSetupStatus::Applied);
    if (setup.status != NativeSetupStatus::Applied) return;
    const auto bars = input();
    h.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(h.last_error().empty());
}

// The call is booked at the open that is also the low: on bar 2 (its open
// time, the notice's bar_time_ms), at 60.
void call_at_the_low_open() {
    Probe h;
    run(h);
    std::printf("calls %zu", h.calls.size());
    for (const auto& c : h.calls)
        std::printf("  [bar_time_ms %lld units %.6g at %.4f]",
                    static_cast<long long>(c.bar_time_ms), c.units, c.fill_price);
    std::printf("  position %.6g\n", h.physical_position().signed_units);
    CHECK(h.calls.size() == 1);
    if (!h.calls.empty()) {
        CHECK(h.calls[0].bar_time_ms == T0 + 2 * M15);
        CHECK(h.calls[0].fill_price == 60.0);
        CHECK(h.calls[0].units > 0.0);
    }
    CHECK(h.physical_position().signed_units < 20.0);
}

struct Stopped final : NativeStrategyHost {
    explicit Stopped(double way) : side(way) {}
    double side;
    int bars = 0;
    std::vector<double> fills;
    std::vector<int> points;   // of each smaller bar
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bars++ == 0) submit({no::Transact{side}, "stop", "", no::Stop{100.0 + side * 1.5}});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        fills.push_back(fill.resolved_price);
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext& at) override {
        points.push_back(at.driver_statistics.samples_per_sub_bar);
    }
};

// "Each retained bar is walked through its own four turning points, whatever
// the sampling fields ask for" (docs/pages/native-engine.md, "The intrabar
// path"). Every point is a price of its own here. A stop waits 1.5 beyond 100.
// The smaller bar opens at 100, turns 4 beyond it and closes 3 beyond it, so
// the first price past the stop is the one 4 beyond, and the stop trades there.
void asked_samples_change_no_price() {
    struct Asked { int samples; MagnifierDistribution distribution; bool by_volume; };
    const Asked asks[]{{4, MagnifierDistribution::ENDPOINTS, false},
                       {2, MagnifierDistribution::ENDPOINTS, false},
                       {8, MagnifierDistribution::ENDPOINTS, false},
                       {4, MagnifierDistribution::UNIFORM, false},
                       {4, MagnifierDistribution::ENDPOINTS, true}};
    for (const Asked& asked : asks)
    for (const double side : {1.0, -1.0})
    for (const double back : {1.0, 0.0})       // it first goes 1 the other way, or opens at its extreme
    for (const bool alone : {true, false}) {   // in its chart bar, or with a second one at its close
        const auto bar = [side](double open, double one, double other, double close, double volume,
                                int64_t time) {
            const double a = 100.0 + side * one, b = 100.0 + side * other;
            return Bar{100.0 + side * open, std::max(a, b), std::min(a, b), 100.0 + side * close,
                       volume, time};
        };
        const int64_t second = T0 + M15;
        const Bar chart[]{bar(0, 0, 0, 0, 10, T0), bar(0, -back, 4, 3, 40, second)};
        IntrabarPath::lower_tf smaller;
        smaller.tf = "5";
        smaller.bars = {chart[0], bar(0, -back, 4, 3, 30, second)};
        if (!alone) smaller.bars.push_back(bar(3, 3, 3, 3, 10, second + M5));
        smaller.samples = asked.samples;
        smaller.distribution = asked.distribution;
        smaller.volume_weighted = asked.by_volume;
        smaller.sample_eligibility = IntrabarPath::SampleEligibility::DistributionSamples;
        NativeRunSpec setup = spec();
        setup.margin.reset();
        setup.intrabar.value = smaller;
        const int before = failures;
        Stopped h(side);
        CHECK(h.configure_native(setup).status == NativeSetupStatus::Applied);
        h.run(chart, 2);
        CHECK(h.last_error().empty());
        CHECK(h.fills == std::vector<double>{100.0 + side * 4.0});
        CHECK(h.points == std::vector<int>(alone ? 2 : 3, 4));
        if (failures != before)
            std::printf("  asked %d, distribution %d, by volume %d, side %g, back %g, alone %d: fill at %g\n",
                        asked.samples, static_cast<int>(asked.distribution), asked.by_volume, side, back,
                        alone, h.fills.empty() ? 0.0 : h.fills[0]);
    }
}

struct Standing final : NativeStrategyHost {
    explicit Standing(double way) : side(way) {}
    double side;
    bool joins_behind_the_second = false;
    std::vector<double> points, fills;   // of the second chart bar
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void on_native_recalculate(const Bar&, const NativeDecisionContext& context,
                               NativeCalculationReason reason, const no::ExecutionAppliedEvent*) override {
        if (reason != NativeCalculationReason::Tick || context.coordinate.interval_index == 0) return;
        if (points.empty()) submit({no::Transact{-side}, "sent at the first point", "", no::Limit{100.0}});
        const auto here = current_execution_point();
        points.push_back(here ? here->price : 0.0);
    }
    void on_native_sub_bar(const Bar&, const NativeDecisionContext& context) override {
        if (joins_behind_the_second && context.coordinate.interval_index == 1 && context.sub_index == 1)
            submit({no::Transact{side}, "market", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        fills.push_back(fill.resolved_price);
    }
};

// Trades at the opening of the second chart bar and sends the same once more from
// there: from the notice of that fill, or from the calculation behind it.
struct Twice final : NativeStrategyHost {
    Twice(double way, bool notice) : side(way), from_the_notice(notice) {}
    double side;
    bool from_the_notice;
    bool sent = false;
    std::vector<double> fills;
    void again() {
        if (!std::exchange(sent, true)) submit({no::Transact{side}, "second", ""});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 0) submit({no::Transact{side}, "first", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        fills.push_back(fill.resolved_price);
        if (from_the_notice) again();
    }
    // The closing calculation comes here first as well.
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason, const no::ExecutionAppliedEvent*) override {
        if (reason == NativeCalculationReason::BarClose) return on_native_bar(bar, context);
        if (context.coordinate.interval_index == 1) again();
    }
};

// "A bar that traded nothing at one price (volume 0) is one point, walked once,
// also with exact_waypoint_execution." (docs/pages/native-engine.md, "The
// intrabar path") The smaller bars of the second chart bar stand at 0, go 1 1 4 3
// and stand at 3, as distances from 100.
//
// The calculation at the first point sends an order at 0. No way leads on from
// there, so the order meets the next opening, 1, a better price. With a trade
// the bar at 0 has four points, and the order trades at 0 on the way.
//
// A market order behind the second smaller bar trades at 3. "Where the bar
// closes, the closing calculation is the one for that stop, and none follows
// it" (native_run_spec.hpp, EachStopWithFills). A single point at 3 is where the
// bar closes. With a trade the bar opens there and goes on: one calculation.
//
// A market order trades at the opening at 0, and a second one is sent from there.
// "One sent from the notice of a fill or from a calculation in the bar waits for
// the next of these rounds." (native-engine.md) Without a trade that is the
// opening at 1. With a trade the bar has its next point at 0. It takes market
// orders in a run that matches at the points alone, and with
// exact_waypoint_execution, which offers each corner as a matching point.
//
// With walk_still_sub_bars such a bar "is walked like any other: open, both
// extremes, close" (same page): all numbers are those of a bar with a trade.
void a_bar_without_a_trade_is_one_point() {
    using Walk = IntrabarPath::SampleEligibility;
    for (const Walk walk : {Walk::ContinuousSegments, Walk::DistributionSamples})
    for (const bool corners : {false, true})
    for (const double side : {1.0, -1.0})
    for (const bool asked : {false, true})
    for (const bool traded : {false, true}) {
        const bool four = traded || asked;
        const auto at = [side](double distance) { return 100.0 + side * distance; };
        const auto standing = [&](double distance, int64_t time) {
            return Bar{at(distance), at(distance), at(distance), at(distance), traded ? 5.0 : 0.0, time};
        };
        const auto moving = [&](double open, double close, int64_t time) {
            return Bar{at(open), std::max(at(open), at(4)), std::min(at(open), at(4)), at(close), 30, time};
        };
        const int64_t second = T0 + M15;
        const Bar chart[]{{100, 100, 100, 100, 10, T0}, moving(0, 3, second)};
        IntrabarPath::lower_tf smaller;
        smaller.tf = "5";
        smaller.sample_eligibility = walk;
        smaller.bars = {chart[0], standing(0, second), moving(1, 3, second + M5), standing(3, second + 2 * M5)};
        NativeRunSpec setup = spec();
        setup.margin.reset();
        setup.intrabar.value = smaller;
        setup.exact_waypoint_execution = corners;
        setup.walk_still_sub_bars = asked;
        const int before = failures;

        setup.calculation = NativeCalculationTrigger::EachPoint;
        Standing each(side);
        CHECK(each.configure_native(setup).status == NativeSetupStatus::Applied);
        each.run(chart, 2);
        CHECK(each.last_error().empty());
        CHECK(each.points == (four
            ? std::vector<double>{at(0), at(0), at(0), at(0), at(1), at(1), at(4), at(3), at(3), at(3), at(3), at(3)}
            : std::vector<double>{at(0), at(1), at(1), at(4), at(3), at(3)}));
        CHECK(each.fills == std::vector<double>{at(four ? 0 : 1)});

        const bool next_point_trades = four && (corners || walk == Walk::DistributionSamples);
        for (const bool from_the_notice : {true, false}) {
            Twice twice(side, from_the_notice);
            CHECK(twice.configure_native(setup).status == NativeSetupStatus::Applied);
            twice.run(chart, 2);
            CHECK(twice.last_error().empty());
            CHECK(twice.fills == (std::vector<double>{at(0), at(next_point_trades ? 0 : 1)}));
        }

        setup.calculation = NativeCalculationTrigger::EachStopWithFills;
        Standing stops(side);
        stops.joins_behind_the_second = true;
        CHECK(stops.configure_native(setup).status == NativeSetupStatus::Applied);
        stops.run(chart, 2);
        CHECK(stops.last_error().empty());
        CHECK(stops.fills == std::vector<double>{at(3)});
        CHECK(stops.native_recalculation_count() == (four ? 1u : 0u));
        if (failures != before)
            std::printf("  walk %d, corners %d, side %g, asked %d, traded %d: %zu points, %zu fills, "
                        "%llu calculations\n",
                        static_cast<int>(walk), corners, side, asked, traded, each.points.size(),
                        each.fills.size(),
                        static_cast<unsigned long long>(stops.native_recalculation_count()));
    }
}

}  // namespace

int main() {
    call_at_the_low_open();
    asked_samples_change_no_price();
    a_bar_without_a_trade_is_one_point();
    std::printf("test_native_intrabar_turning_points: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
