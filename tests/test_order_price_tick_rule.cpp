// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

namespace {
using namespace r4_test;

// The centre is two ticks. A stop approaches it from one tick away. The second
// bar turns at the centre, the third goes one tick past it.
void allowance(double scale, double move) {
    const double tick = move / scale;
    for (double side : {1., -1.}) {
        const double centre = 2 * tick;
        const auto crossing = [&](double fraction, int bar) {
            Host host;
            host.set_syminfo_metadata("pricescale", scale);
            host.set_syminfo_metadata("minmove", move);
            auto setup = spec("stop-allowance");
            setup.price_tick = tick;
            setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
            setup.close_execution = NativeCloseExecution::NextEligiblePoint;
            // expectation corrected: the levels, 0.0099 and 0.0101 of a price step past the centre
            // -> half a billionth and two billionths of a tick, because a level between two ticks
            // goes to the next one "but for a billionth of a tick" (docs/pages/native-engine.md,
            // "Levels on the tick"), as in version 1.16.0.
            const double level = centre + side * fraction * 1e-9 * tick;
            host.calculation = [&](Host& h) {
                if (h.calculations == 1) put(h, {no::Transact{side}, "stop", "", no::Stop{level}});
            };
            const double from = (2 - side) * tick, past = (2 + side) * tick;
            const auto until = [&](double turn, int64_t time) {
                return Bar{from, std::max(from, turn), std::min(from, turn), from, 1, time};
            };
            const Bar bars[] = {until(from, T), until(centre, T + 60000), until(past, T + 120000)};
            REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
            host.run(bars, 3);
            completed(host);
            const auto fills = events<no::ExecutionAppliedEvent>(host);
            REQUIRE(fills.size() == 1);
            CHECK(fills.front().interval_index() == bar);
            // expectation corrected: the farther stop's price, one tick on -> the centre, one bar
            // later, because the tick only says when a stop is reached: "A crossing starts from
            // the order's level as it was written" (docs/pages/native-engine.md, "Price grid").
            CHECK(fills.front().resolved_price == centre);
        };
        crossing(0.5, 1);
        crossing(2, 2);
    }
}

void trail_start(double side) {
    Host host;
    host.set_syminfo_metadata("pricescale", 1);
    auto setup = spec("trail-start");
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations == 2)
            put(h, {no::Reduce{no::ExplicitUnits{1}}, "trail", "", no::Trail{3, 100 + side * 0.2}});
    };
    run(host, setup, {100, 100, 100 + side * 0.4, 100 + side * 0.6});
    completed(host);
    const auto arms = events<no::ActivatedEvent>(host);
    REQUIRE(arms.size() == 1);
    CHECK(arms.front().kind == no::ActivationKind::TrailArm);
    CHECK(arms.front().cursor.point.interval_index == 3);
    CHECK(arms.front().reached_price == 100 + side);
}

void halfway_open() {
    Host host;
    auto setup = spec("half-tick-open");
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFills;
    host.beginning = [](Host& h) { put(h, tx(1)); };
    run(host, setup, {10.5});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().resolved_price == 11);
}

void opening_trail() {
    for (const auto side : {1., -1.}) {
        Host host;
        auto setup = spec("opening-trail");
        setup.price_tick = 0.25;
        host.beginning = [side](Host& h) {
            const auto parent = put(h, tx(side));
            no::Request exit{no::Reduce{no::OwnerOpenedUnits{}}, "trail", ""};
            exit.owner = no::WaitForApplied{parent};
            exit.trigger = no::Trail{0, std::nullopt, no::TrailTicks{0.5}};
            put(h, exit);
        };
        run(host, setup, {100.50, 100.50 - side * setup.price_tick});
        completed(host);
        const auto fills = events<no::ExecutionAppliedEvent>(host);
        const auto arms = events<no::ActivatedEvent>(host);
        REQUIRE(fills.size() == 2 && arms.size() == 2);
        CHECK(arms[0].kind == no::ActivationKind::TrailArm);
        CHECK(arms[1].kind == no::ActivationKind::TrailTrigger);
        CHECK(fills[0].ordinal < arms[0].ordinal && arms[1].ordinal < fills[1].ordinal);
        CHECK(fills[0].cursor.point.ordinal == arms[0].cursor.point.ordinal);
        // expectation corrected: the entry's own point at 100.50 -> the next open one tick
        // worse, because half a tick counts. docs/pages/native-engine.md: "The stop stands
        // where a stop order at the running best less the offset would".
        CHECK(fills[0].cursor.point.ordinal < fills[1].cursor.point.ordinal);
        CHECK(fills[1].resolved_price == 100.50 - side * setup.price_tick);
        CHECK(host.physical_position().signed_units == 0);
    }
}

void whole_tick_reach() {
    Host host;
    auto setup = spec("limit-reach");
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    host.beginning = [](Host& h) { put(h, {no::Transact{1}, "buy", "", no::Limit{9}}); };
    const Bar bars[] = {{10, 10, 9.51, 10, 1, T}, {10, 10, 9.49, 10, 1, T + 60000}};
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    host.run(bars, 2);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().interval_index() == 1);
    CHECK(fills.front().resolved_price == 9);
}

void table(double band) {
    Host host;
    host.set_syminfo_metadata("pricescale", 4);
    auto setup = spec("declared-quarter");
    setup.price_tick = 0.25;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, {no::Transact{-1}, "sell", "", no::Limit{10.01}});
    };
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    const double threshold = 10, ticks[] = {0.25, band};
    host.set_price_tick_table(&threshold, ticks, 1);
    const Bar bars[] = {{9, 9, 9, 9, 1, T}, {9, 11, 9, 9, 1, T + 60000}};
    host.run(bars, 2);
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 1);
    CHECK(fills.front().resolved_price == 10.25);
}

void trail_stop(double side, double first_open) {
    Host host;
    auto setup = spec("trail-best");
    setup.price_tick = 1;
    setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
    std::optional<no::RequestHandle> leg;
    std::optional<NativeTrailState> first, state;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(side));
        if (h.calculations == 2)
            leg = put(h, {no::Reduce{no::ExplicitUnits{1}}, "trail", "", no::Trail{1.5, 100 + side}});
        if (h.calculations == 3 && leg) first = h.trail_state(*leg);
        if (h.calculations == 4 && leg) state = h.trail_state(*leg);
    };
    run(host, setup, {100, 100, first_open, 100 + side * 2.25});
    completed(host);
    // expectation corrected: the best after 101.25 and 102.25, these prices -> 101 and 102, and
    // the same on the other side, because where levels are on the grid a print counts "at its
    // nearest tick" for a trail's best, too (docs/pages/native-engine.md, "Price grid").
    REQUIRE(first && first->activated);
    CHECK(first->best_price == 100 + side);
    REQUIRE(state && state->activated);
    CHECK(state->best_price == 100 + side * 2);
    // expectation corrected: 100 -> 100.5 and 99.5, because the state tells the stop as it is
    // counted from the best price, 102 less 1.5, and not the tick at which it works. As in 1.16.0.
    CHECK(state->current_level == 100 + side * 0.5);
}

// The same open position is read as a lot, account equity, the report's open
// profit and a report row. The row takes the tick of the close, the others the
// close as it is, however often the report measures.
void open_mark(double side, double close, double mark, double profit, bool every_look = false) {
    Host host;
    auto setup = spec("open-mark");
    setup.price_tick = 5;
    setup.report_policy = NativeReportPolicy::KernelRecorded;
    setup.report_open_position_at_end = true;
    setup.report_every_look = every_look;
    host.beginning = [side](Host& h) { put(h, tx(side)); };
    run(host, setup, {940, close});
    completed(host);
    // expectation corrected: mark 945 -> the close, and with it the profit 5 -> 3
    // at 943 and 2.5 at 942.5, -5 -> -7 at 947 and -2.5 at 942.5, because a
    // program's account sees the price as it is (docs/pages/native-engine.md,
    // "Price grid"), as in version 1.16.0.
    const double open = side * (close - 940);
    const auto lots = host.native_open_lots(close);
    REQUIRE(lots.size() == 1);
    CHECK(lots.front().mark == close);
    CHECK(lots.front().unrealized_pnl == open);
    CHECK(host.native_marked_equity(close) == setup.initial_capital + open);
    ReportC report{};
    host.fill_report(&report);
    CHECK(report.metrics.equity.open_pl == open);
    BacktestEngine::free_report(&report);
    REQUIRE(host.report_trade_count() == 1);
    const auto row = host.get_report_trade(0);
    CHECK(row.open_at_end && row.exit_price == mark && row.pnl == profit);
}

// The two submitted limits, 99.625 and 100.375, are held at 99.50 and 100.50. The host,
// which is told the level as it was written, asks for one tick worse than that, even
// though the open is better.
void host_past_limit() {
    struct PastLimit final : Host {
        double offset = 0;
        no::ExecutionTerms resolve_execution_terms(
                const NativeExecutionTermsFacts& facts) const override {
            auto terms = Host::resolve_execution_terms(facts);
            terms.resolved_price = facts.trigger_level.value() + offset;
            return terms;
        }
    };
    for (double side : {1., -1.}) {
        PastLimit host;
        auto setup = spec("one-tick-past-limit");
        setup.price_tick = 0.25;
        setup.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;
        host.offset = side * 0.125;
        host.beginning = [side](Host& h) {
            put(h, {no::Transact{side}, "limit", "", no::Limit{100 - side * 0.375}});
        };
        run(host, setup, {100 - side});
        completed(host);
        const auto rejected = events<no::MatchRejectedEvent>(host);
        REQUIRE(rejected.size() == 1);
        CHECK(rejected.front().reason == no::MatchRejectReason::InvalidTerms);
        REQUIRE(rejected.front().attempted_terms);
        CHECK(rejected.front().attempted_terms->resolved_price == 100 - side * 0.25);
        CHECK(events<no::ExecutionAppliedEvent>(host).empty());
        CHECK(host.native_working_requests().empty());
        CHECK(host.physical_position().signed_units == 0);
    }
}
} // namespace

int main() {
    using namespace r4_test;
    test("a: one price step", [] {
        for (double scale : {1., 100., 1000., 100000.}) allowance(scale, 1);
    });
    test("b: multiple price steps", [] {
        for (double scale : {1., 100., 1000., 100000.})
            for (double move : {5., 25.}) allowance(scale, move);
    });
    test("c: trail start", [] { for (double side : {1., -1.}) trail_start(side); });
    test("d: halfway open", halfway_open);
    test("e: whole tick reach", whole_tick_reach);
    test("f: table bands", [] { for (double band : {0.5, 0.125}) table(band); });
    test("g: first best, next best and stop", [] {
        for (double side : {1., -1.})
            for (double first : {0.6, 1.25}) trail_stop(side, 100 + side * first);
    });
    test("h: long mark", [] { for (bool look : {false, true}) open_mark(1, 943, 945, 5, look); });
    test("i: short mark", [] { for (bool look : {false, true}) open_mark(-1, 947, 945, -5, look); });
    test("j: halfway open profit", [] {
        open_mark(1, 942.5, 945, 5);
        open_mark(-1, 942.5, 945, -5);
    });
    test("k: reject host terms one tick past the limit", host_past_limit);
    test("l: a child trail arms at the opening tick and closes one tick behind it", opening_trail);
    return failures == 0 ? 0 : 1;
}
