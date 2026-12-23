// In a run fed by prints the clock makes the bars, unless the run's
// quiet_interval_bars says no (test_quiet_slots_make_no_bar).
//
// A minute in trading hours that passes without a print is a bar at the last
// price: its hook, its opening, a match there and its calculation. The time
// alone brings it as well. Closed hours make nothing. And where a bar ends no
// price comes in: an order sent at the last print waits for the next one.
//
// Source of every expected value: docs/pages/native-engine.md, "Batch OHLCV vs
// ticks vs quiet", as version 1.16.0 has it: "Quiet tradable interval with no
// prints: explicit carried open at that interval's tradable open, last known
// price (match if eligible), then calculation if the script bucket completes.
// Configured closed spans synthesize neither bars nor matching points." and
// "Observed tick: the real price at its timestamp/sequence (match /
// excursion)"; and "Close execution": a request "waits for a later eligible
// matching point (next modeled opening, observed print, or carried open)".
//
// Prices are offsets from 100. Seconds count from the first live minute. Every
// row runs long and as its mirror image.
#include "native_current_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace r4_test;

constexpr std::int64_t minute = 60000;
constexpr std::int64_t day = 24 * 60 * minute;

// A print, or without a price the time alone moving on to that second.
struct Step {
    double second;
    std::optional<double> price;
};

// Units are above zero for an opening and below zero for a close.
struct Fill {
    double second, price, units;
    bool operator==(const Fill& other) const {
        return second == other.second && price == other.price && units == other.units;
    }
};

struct ClockHost final : Host {
    int way = 1;                     // 1 runs long, -1 runs the mirror image
    std::int64_t live = T + minute;  // the first live minute
    int prints = 0;
    std::vector<double> opens;       // the price each hook at an opening saw
    std::vector<Bar> bars;           // the bar each closing calculation saw
    std::function<void(ClockHost&)> at_close, at_print, after_print, at_fill;

    double at(double offset) const { return 100 + way * offset; }
    double offset(double price) const { return way * (price - 100); }

    void on_native_bar_open(const Bar& bar, const NativeDecisionContext&) override {
        opens.push_back(offset(bar.open));
    }
    void on_native_tick(const Bar&, const NativeTickContext&) override {
        ++prints;
        if (at_print) at_print(*this);
    }
    void on_native_recalculate(const Bar& bar, const NativeDecisionContext& context,
                               NativeCalculationReason reason,
                               const no::ExecutionAppliedEvent* cause) override {
        if (reason == NativeCalculationReason::BarClose)
            Host::on_native_recalculate(bar, context, reason, cause);
        else if (reason == NativeCalculationReason::Tick && prints && after_print)
            after_print(*this);
    }
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        Host::on_native_bar(bar, context);
        bars.push_back(bar);
        if (at_close) at_close(*this);
    }
    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const NativeDecisionContext& context) override {
        Host::on_native_applied(event, context);
        if (at_fill) at_fill(*this);
    }

    void begin(const NativeRunSpec& run, const std::vector<Bar>& warmup) {
        REQUIRE(configure_native(run).status == NativeSetupStatus::Applied);
        REQUIRE(stream_begin(warmup.data(), static_cast<int>(warmup.size()),
                             run.input_tf, run.script_tf));
    }
    void play(const NativeRunSpec& run, const std::vector<Bar>& warmup,
              const std::vector<Step>& steps, bool finish_the_bar = false) {
        begin(run, warmup);
        std::uint64_t sequence = 0;
        for (const auto& step : steps) {
            const auto time = live + static_cast<std::int64_t>(step.second * 1000);
            if (step.price) {
                REQUIRE(stream_push_tick(TradeTick{time, ++sequence, at(*step.price), 1}));
            } else {
                REQUIRE(stream_advance_time(time));
            }
        }
        REQUIRE(stream_end(finish_the_bar));
        completed(*this);
    }

    std::vector<Fill> fills() const {
        std::vector<Fill> out;
        for (const auto& fill : events<no::ExecutionAppliedEvent>(*this)) {
            out.push_back({static_cast<double>(fill.effective_time_ms() - live) / 1000,
                           offset(fill.resolved_price),
                           std::abs(fill.opened_units) - std::abs(fill.closed_units)});
        }
        return out;
    }
};

NativeRunSpec prints_run(const char* script_tf = "1") {
    auto run = spec("clock-makes-bars");
    run.script_tf = script_tf;
    run.close_execution = NativeCloseExecution::NextEligiblePoint;
    return run;
}

// Warmup minutes that stand still at 0, up to the first live one.
std::vector<Bar> still(int count, std::int64_t first = T) {
    std::vector<Bar> out;
    for (int i = 0; i < count; ++i) out.push_back({100, 100, 100, 100, 1, first + i * minute});
    return out;
}

void expect_fills(const ClockHost& host, const std::vector<Fill>& wanted) {
    const auto got = host.fills();
    CHECK(got == wanted);
    if (got == wanted) return;
    for (const auto& fill : got)
        std::printf("  second %g, price %g, units %g\n", fill.second, fill.price, fill.units);
}

void expect_opens(const ClockHost& host, const std::vector<double>& wanted) {
    CHECK(host.opens == wanted);
    if (host.opens == wanted) return;
    for (const double price : host.opens) std::printf("  an opening at %g\n", price);
}

// ---- a minute without a print ------------------------------------------------
// Calculation 1 is the warmup bar's, calculation 2 the first live minute's.

// Minute 1 prints 0, minute 2 is quiet, minute 3 prints 5. The order sent at
// the end of minute 1 trades where minute 2 opens: second 60, at 0.
// Without the quiet bar it waits for second 120 and pays 5, behind two
// calculations and three openings.
void a_market_order_trades_in_it(ClockHost& host) {
    host.at_close = [](ClockHost& h) { if (h.calculations == 2) (void)put(h, tx(h.way)); };
    host.play(prints_run(), still(1), {{0, 0.0}, {30, 0.0}, {120, 5.0}, {150, 6.0}});
    expect_fills(host, {{60, 0, 1}});
    CHECK(host.calculations == 3);  // the warmup, minute 1, minute 2
    expect_opens(host, {0, 0, 0, 5});
}

// Minutes 2 to 4 are quiet: three flat bars at the last print, 2, without
// volume. Without them there are two bars and three openings.
void three_of_them_are_three_flat_bars(ClockHost& host) {
    host.play(prints_run(), still(1), {{0, 0.0}, {30, 2.0}, {240, 1.0}, {270, 1.0}});
    expect_opens(host, {0, 0, 2, 2, 2, 1});
    REQUIRE(host.bars.size() == 5);  // the warmup, minute 1, minutes 2 to 4
    const double last = host.at(2);
    for (int i = 2; i < 5; ++i) {
        const Bar& bar = host.bars[static_cast<std::size_t>(i)];
        CHECK(bar.timestamp == host.live + (i - 1) * minute);
        CHECK(bar.open == last && bar.high == last && bar.low == last && bar.close == last);
        CHECK(bar.volume == 0);
    }
}

// No print ends minute 1. The time moves on to second 180, over minute 2 and
// minute 3. Without the quiet bars nothing trades and two bars are calculated.
void the_time_alone_brings_it(ClockHost& host) {
    host.at_close = [](ClockHost& h) { if (h.calculations == 2) (void)put(h, tx(h.way)); };
    host.play(prints_run(), still(1), {{0, 0.0}, {30, 0.0}, {180, std::nullopt}});
    expect_fills(host, {{60, 0, 1}});
    CHECK(host.calculations == 4);
    expect_opens(host, {0, 0, 0, 0});
}

// One is held since second 0. Its close, sent at the end of minute 1, trades
// where the quiet minute opens and not at the next print, -6.
void a_market_close_trades_in_it(ClockHost& host) {
    host.at_close = [](ClockHost& h) {
        if (h.calculations == 1) (void)put(h, tx(h.way));
        if (h.calculations == 2) (void)put(h, flat());
    };
    host.play(prints_run(), still(1), {{0, 0.0}, {30, 0.0}, {120, -6.0}, {150, -6.0}});
    expect_fills(host, {{0, 0, 1}, {60, 0, -1}});
    CHECK(host.calculations == 3);
    expect_opens(host, {0, 0, 0, -6});
}

// The last price, 0, has already reached a limit at 1. The order sent at the end
// of minute 1 trades where the quiet minute opens and not at the next print, -3.
void a_reached_limit_trades_in_it(ClockHost& host) {
    host.at_close = [](ClockHost& h) {
        if (h.calculations != 2) return;
        auto request = tx(h.way);
        request.trigger = no::Limit{h.at(1)};
        (void)put(h, request);
    };
    host.play(prints_run(), still(1), {{0, 0.0}, {30, 0.0}, {120, -3.0}, {150, -3.0}});
    expect_fills(host, {{60, 0, 1}});
    CHECK(host.calculations == 3);
    expect_opens(host, {0, 0, 0, -3});
}

// The order sent at the end of minute 1 trades where the quiet minute opens, at 0.
// Its child, a trail without a start, begins at the next print, -3. The page: "Nobody
// has traded at this price: market orders and limits can fill there, while a stop, a
// stop-limit and a trail wait for the next print". So the stop is -5, and the print at
// -4 leaves it alone. Begun at 0, it would sell at the first print, -3. The next best
// is 1, and the print at -2 is past the stop at -1.
void a_childs_trail_starts_behind_it(ClockHost& host) {
    host.at_close = [](ClockHost& h) {
        if (h.calculations != 2) return;
        auto child = flat();
        child.owner = no::WaitForApplied{put(h, tx(h.way))};
        child.trigger = no::Trail{2, std::nullopt};
        (void)put(h, child);
    };
    host.play(prints_run(), still(1),
              {{0, 0.0}, {30, 0.0}, {120, -3.0}, {130, -4.0}, {140, 1.0}, {150, -2.0}});
    expect_fills(host, {{60, 0, 1}, {150, -2, -1}});
}

// No print has come yet: the last price is the warmup's close. The time moves
// over the first live minute alone.
void it_can_be_the_first_live_minute(ClockHost& host) {
    host.at_close = [](ClockHost& h) { if (h.calculations == 1) (void)put(h, tx(h.way)); };
    host.play(prints_run(), still(1), {{60, std::nullopt}});
    expect_fills(host, {{0, 0, 1}});
    CHECK(host.calculations == 2);
    expect_opens(host, {0, 0});
}

// Bars of five minutes. The bar of seconds 0 to 300 has one print, 0, in its
// first minute. The next one opens in a quiet minute: its one hook and its
// opening are at second 300 at the last price, 0. Its only print, one unit at 7,
// comes in its third minute, and quiet minutes add no volume.
// Without them the bar opens at second 450 at 7.
void a_longer_bar_opens_in_it(ClockHost& host) {
    host.live = T + 5 * minute;
    host.at_close = [](ClockHost& h) { if (h.calculations == 2) (void)put(h, tx(h.way)); };
    host.play(prints_run("5"), still(5), {{0, 0.0}, {450, 7.0}, {600, std::nullopt}});
    expect_fills(host, {{300, 0, 1}});
    expect_opens(host, {0, 0, 0});
    REQUIRE(host.bars.size() == 3);
    const Bar& bar = host.bars.back();
    CHECK(bar.timestamp == host.live + 5 * minute);
    CHECK(bar.open == host.at(0) && bar.close == host.at(7));
    CHECK(bar.high == std::max(host.at(0), host.at(7)));
    CHECK(bar.low == std::min(host.at(0), host.at(7)));
    CHECK(bar.volume == 1);
}

// Hours of 09:30 to 16:00, Monday to Friday. Friday's 15:58 prints and 15:59 is
// quiet. The weekend makes nothing. Monday's 09:30 is quiet, and 09:31 prints 5.
// The order sent at the end of Friday trades at Monday's opening, at 0.
void closed_hours_make_nothing(ClockHost& host) {
    constexpr std::int64_t friday = T + 4 * day + (15 * 60 + 57) * minute;
    constexpr std::int64_t monday = T + 7 * day + (9 * 60 + 30) * minute;
    host.live = friday + minute;
    host.at_close = [](ClockHost& h) { if (h.calculations == 3) (void)put(h, tx(h.way)); };
    auto run = prints_run();
    run.session = "0930-1600:23456";
    const double opening = static_cast<double>(monday - host.live) / 1000;
    host.play(run, still(1, friday), {{0, 0.0}, {opening + 60, 5.0}});
    expect_fills(host, {{opening, 0, 1}});
    expect_opens(host, {0, 0, 0, 0, 5});
    std::vector<std::int64_t> labels;
    for (const Bar& bar : host.bars) labels.push_back(bar.timestamp);
    CHECK(labels == std::vector<std::int64_t>({friday, friday + minute, friday + 2 * minute, monday}));
}

// The time moves over the quiet minutes 2, 3 and 4 in one call or in several,
// on their bounds or inside them. The order sent at the end of minute 2 trades
// where minute 3 opens.
void the_time_in_pieces(int way) {
    const std::vector<std::vector<double>> calls{{240}, {60, 120, 180, 240}, {90, 135, 240}};
    for (const auto& call : calls) {
        ClockHost host;
        host.way = way;
        host.at_close = [](ClockHost& h) { if (h.calculations == 3) (void)put(h, tx(h.way)); };
        std::vector<Step> steps{{0, 0.0}, {30, 0.0}};
        for (const double second : call) steps.push_back({second, std::nullopt});
        host.play(prints_run(), still(1), steps);
        expect_fills(host, {{120, 0, 1}});
        CHECK(host.calculations == 5);
        expect_opens(host, {0, 0, 0, 0, 0});
    }
}

// One feed in one call, print by print, and with the time moved in between.
// Minutes 2 to 4 are quiet. The buy of minute 1's end trades at second 60, the
// close of minute 3's end at second 180, both at the last price, 0.
void the_feed_in_pieces(int way) {
    for (const int pieces : {0, 1, 2}) {
        ClockHost host;
        host.way = way;
        host.at_close = [](ClockHost& h) {
            if (h.calculations == 2) (void)put(h, tx(h.way));
            if (h.calculations == 4) (void)put(h, flat());
        };
        const TradeTick prints[] = {{host.live, 1, host.at(0), 1},
                                    {host.live + 30000, 2, host.at(0), 1},
                                    {host.live + 240000, 3, host.at(1), 1},
                                    {host.live + 270000, 4, host.at(1), 1}};
        host.begin(prints_run(), still(1));
        if (pieces == 0) {
            REQUIRE(host.stream_push_ticks(prints, 4));
        } else {
            for (const auto& print : prints) {
                if (pieces == 2) REQUIRE(host.stream_advance_time(print.timestamp));
                REQUIRE(host.stream_push_tick(print));
            }
        }
        REQUIRE(host.stream_end(false));
        completed(host);
        expect_fills(host, {{60, 0, 1}, {180, 0, -1}});
        CHECK(host.calculations == 5);
        expect_opens(host, {0, 0, 0, 0, 0, 1});
    }
}

// ---- the end of a bar --------------------------------------------------------
// Minute 1 prints 0 at seconds 0 and 30, minute 2 prints 5 at seconds 60 and 90.

const std::vector<Step> jump{{0, 0.0}, {30, 0.0}, {60, 5.0}, {90, 5.0}};

// Sent at minute 1's last print. A match at the bar's end would pay 0.
void a_market_order_waits_for_the_next_print(ClockHost& host) {
    host.at_print = [](ClockHost& h) { if (h.prints == 2) (void)put(h, tx(h.way)); };
    host.play(prints_run(), still(1), jump);
    expect_fills(host, {{60, 5, 1}});
}

// A limit at 1, sent when the price is 0. The market goes on at 5, so no print
// reaches it. A match at the bar's end would trade it at 0.
void a_limit_waits_for_the_next_print(ClockHost& host) {
    host.at_print = [](ClockHost& h) {
        if (h.prints != 2) return;
        auto request = tx(h.way);
        request.trigger = no::Limit{h.at(1)};
        (void)put(h, request);
    };
    host.play(prints_run(), still(1), jump);
    expect_fills(host, {});
}

// One is held since second 0. Its close at a stop of 1 is sent when the price
// is 0. The market goes on at 5, so no print reaches it.
void a_stop_waits_for_the_next_print(ClockHost& host) {
    host.at_close = [](ClockHost& h) { if (h.calculations == 1) (void)put(h, tx(h.way)); };
    host.at_print = [](ClockHost& h) {
        if (h.prints != 2) return;
        auto request = flat();
        request.trigger = no::Stop{h.at(1)};
        (void)put(h, request);
    };
    host.play(prints_run(), still(1), jump);
    expect_fills(host, {{0, 0, 1}});
}

// A limit at -1 trades at minute 1's last print. The market close that its
// notice sends goes out at the next print, 5, and not at -1.
void a_reply_to_a_fill_waits_for_the_next_print(ClockHost& host) {
    host.at_close = [](ClockHost& h) {
        if (h.calculations != 1) return;
        auto request = tx(h.way);
        request.trigger = no::Limit{h.at(-1)};
        (void)put(h, request);
    };
    host.at_fill = [](ClockHost& h) { if (h.notified.size() == 1) (void)put(h, flat()); };
    host.play(prints_run(), still(1), {{0, 0.0}, {30, -1.0}, {60, 5.0}, {90, 5.0}});
    expect_fills(host, {{30, -1, 1}, {60, 5, -1}});
}

// A run that calculates at every print. The order comes from the calculation
// of minute 1's last one.
void an_order_of_a_print_calculation_waits(ClockHost& host) {
    auto run = prints_run();
    run.calculation = NativeCalculationTrigger::EveryModeledPoint;
    host.after_print = [](ClockHost& h) { if (h.prints == 2) (void)put(h, tx(h.way)); };
    host.play(run, still(1), jump);
    expect_fills(host, {{60, 5, 1}});
}

// The stream ends behind the last print and finishes the bar. No print follows,
// so nothing trades.
void a_bar_finished_early_trades_nothing(ClockHost& host) {
    host.at_print = [](ClockHost& h) { if (h.prints == 2) (void)put(h, tx(h.way)); };
    host.play(prints_run(), still(1), {{0, 0.0}, {30, 0.0}}, true);
    CHECK(host.calculations == 2);
    expect_fills(host, {});
}

// A run that trades behind the closing calculation has a round at minute 1's
// end, second 60, at its close, 0.
void a_run_that_trades_at_the_close_does(ClockHost& host) {
    auto run = prints_run();
    run.close_execution = NativeCloseExecution::AfterCalculation;
    host.at_print = [](ClockHost& h) { if (h.prints == 2) (void)put(h, tx(h.way)); };
    host.play(run, still(1), jump);
    expect_fills(host, {{60, 0, 1}});
}

template <class Row>
void both_ways(const std::string& name, Row row) {
    for (const int way : {1, -1}) {
        const std::string label = name + (way > 0 ? ", long" : ", short");
        r4_test::test(label.c_str(), [&] { row(way); });
    }
}

void both_ways(const std::string& name, void (*row)(ClockHost&)) {
    both_ways(name, [row](int way) {
        ClockHost host;
        host.way = way;
        row(host);
    });
}
}  // namespace

int main() {
    both_ways("a market order trades in a quiet minute", a_market_order_trades_in_it);
    both_ways("three quiet minutes are three flat bars", three_of_them_are_three_flat_bars);
    both_ways("the time alone brings a quiet minute", the_time_alone_brings_it);
    both_ways("a market close trades in a quiet minute", a_market_close_trades_in_it);
    both_ways("a reached limit trades in a quiet minute", a_reached_limit_trades_in_it);
    both_ways("a child's trail starts behind a quiet minute", a_childs_trail_starts_behind_it);
    both_ways("the first live minute can be a quiet one", it_can_be_the_first_live_minute);
    both_ways("a longer bar opens in its quiet minute", a_longer_bar_opens_in_it);
    both_ways("closed hours make nothing", closed_hours_make_nothing);
    both_ways("the time in pieces", the_time_in_pieces);
    both_ways("the feed in pieces", the_feed_in_pieces);
    both_ways("a market order waits at the bar's end", a_market_order_waits_for_the_next_print);
    both_ways("a limit waits at the bar's end", a_limit_waits_for_the_next_print);
    both_ways("a stop waits at the bar's end", a_stop_waits_for_the_next_print);
    both_ways("a reply to a fill waits at the bar's end", a_reply_to_a_fill_waits_for_the_next_print);
    both_ways("an order of a print's calculation waits", an_order_of_a_print_calculation_waits);
    both_ways("a bar finished early trades nothing", a_bar_finished_early_trades_nothing);
    both_ways("a run that trades at the close does", a_run_that_trades_at_the_close_does);
    std::printf("%d checks, %d failures\n", r4_test::checks, r4_test::failures);
    return r4_test::failures == 0 ? 0 : 1;
}
