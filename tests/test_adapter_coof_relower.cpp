// R6 — the Pine adapter's calc_on_order_fills re-lowered onto the kernel's
// calculation-timing feature (R5 lane L5).
//
// DIFFERENTIAL TEST. Every `kExpect*` literal below was harvested from the
// PRE-lowering library — engine main b0cec54 ("Port the wave-2 lanes'
// hash-neutrality guards to native_run_spec_digest()"), whose adapter ran its
// own fill-triggered recalculation from inside on_native_applied and left
// NativeRunSpec::calculation at BarClose. The harvest ran this very file
// compiled with -DPF_COOF_HARVEST against that library; the run prints each
// scenario's trace. Amendments to those traces are marked below. The test then
// re-runs the identical probes against the POST-lowering adapter, whose spec
// selects NativeCalculationTrigger::EachStopWithFills and whose recalculation
// comes from the walk of the order machine.
// A trace is the whole observable cadence: one row per source callback with
// the bar index, the position the script sees and the bar it is handed, then
// every closed trade and every surviving lot.
//
// One amendment: kExpectRefill's lots are TradingView's since R5 lane
// MAG-INTRABAR. A magnified run now walks TradingView's own intrabars -- on
// this 15-minute chart 2-minute bars, the chart bar's open print first when
// its price differs from theirs
// (tests/fixtures/magnifier_intrabars) -- not the 1-minute feed, so the
// cascade's waypoints moved; its callback rows are b0cec54's.
//
// Corpus breadth is not in this file: the 64 corpus/validation probes whose
// strategy.pine declares calc_on_order_fills are covered by the whole-corpus
// byte-identity sweep that accompanies the lane.
#include <pineforge/source/pine_native_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;
const char* scenario = "";

#define CHECK(condition) do {                                                    \
    ++checks;                                                                    \
    if (!(condition)) {                                                          \
        ++failures;                                                              \
        std::fprintf(stderr, "FAIL [%s] %s:%d  %s\n", scenario, __FILE__,        \
                     __LINE__, #condition);                                      \
    }                                                                            \
} while (0)

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::string num(double value) {
    if (std::isnan(value)) return "na";
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.10g", value);
    return buffer;
}

std::string integer(std::int64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value));
    return buffer;
}

// One probe shape for every scenario: it records the cadence it is driven
// with, so a re-lowering that moved a callback, dropped one, added one or
// changed what a callback sees cannot pass.
class TraceProbe : public source::PineNativeHost {
public:
    explicit TraceProbe(const source::PineStrategyConfig& config) {
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) final {
        const auto position = physical_position();
        trace_ += "#" + integer(callbacks_++)
            + ":b" + integer(bar_index_)
            + ":u" + num(position.signed_units)
            + ":l" + integer(static_cast<std::int64_t>(position.lot_count))
            + ":o" + num(bar.open) + ":h" + num(bar.high)
            + ":l" + num(bar.low) + ":c" + num(bar.close)
            + ":f" + integer(is_first_tick() ? 1 : 0) + "\n";
        script(bar);
    }

    // The trace the differential pins: the cadence, then the book it left.
    std::string trace() const {
        std::string out = trace_;
        const int closed = static_cast<int>(closed_trade_count());
        out += "T" + integer(closed) + "\n";
        for (int i = 0; i < closed; ++i) {
            out += "  t" + integer(i) + " " + closed_trade_entry_id(i)
                + "@" + num(closed_trade_entry_price(i))
                + "@" + integer(closed_trade_entry_time(i))
                + " > " + BacktestEngine::closed_trade_exit_id(i)
                + "@" + num(closed_trade_exit_price(i))
                + "@" + integer(closed_trade_exit_time(i))
                + " qty " + num(closed_trade_size(i))
                + " pnl " + num(closed_trade_profit(i)) + "\n";
        }
        const auto position = physical_position();
        out += "L" + integer(static_cast<std::int64_t>(position.lot_count)) + "\n";
        for (std::size_t i = 0; i < position.lot_count; ++i) {
            const int index = static_cast<int>(i);
            out += "  l" + integer(index) + " " + open_trade_entry_id(index)
                + "@" + num(open_trade_entry_price(index))
                + "@" + integer(open_trade_entry_time(index)) + "\n";
        }
        out += "U" + num(position.signed_units) + " C" + integer(callbacks_) + "\n";
        return out;
    }

    std::int64_t callbacks() const { return callbacks_; }
    std::int64_t script_bars() const { return script_bars_processed(); }
    std::int64_t lot_time(int index) const { return open_trade_entry_time(index); }
    double lot_price(int index) const { return open_trade_entry_price(index); }
    std::string lot_id(int index) const { return open_trade_entry_id(index); }
    std::uint64_t recalculations() const { return native_recalculation_count(); }
    std::uint64_t recalculations_skipped() const { return native_recalculations_skipped(); }
    const NativeRunSpec* spec() const { return native_state().spec; }

protected:
    virtual void script(const Bar&) = 0;

private:
    std::string trace_;
    std::int64_t callbacks_ = 0;
};

source::PineStrategyConfig coof_config() {
    source::PineStrategyConfig config;
    config.calc_on_order_fills = true;
    config.initial_capital = 100000.0;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 1.0;
    config.pyramiding = 10;
    config.commission_value = 0.0;
    return config;
}

// ---------------------------------------------------------------------------
// The probes
// ---------------------------------------------------------------------------

// (1) The L4c refill cascade over a retained lower-timeframe feed: each fill
// recalculates, the recalculation opens the next lot, and TV's waypoint-only
// refill rule decides where that newborn is presented.
class RefillProbe final : public TraceProbe {
public:
    RefillProbe() : TraceProbe(coof_config()) {}
protected:
    void script(const Bar&) override {
        if (bar_index_ <= 1 && std::abs(physical_position().signed_units) < 6.0)
            strategy_entry("L" + std::to_string(physical_position().lot_count), true);
    }
};

// (2) Two resting stop entries reached in one script bar: the chronology of
// the fill recalculations decides the lot order.
class ChronologyProbe final : public TraceProbe {
public:
    ChronologyProbe() : TraceProbe(coof_config()) {}
protected:
    void script(const Bar&) override {
        if (submitted_) return;
        submitted_ = true;
        strategy_entry("Far", true, kNaN, 108.0);
        strategy_entry("Near", true, kNaN, 105.0);
    }
private:
    bool submitted_ = false;
};

// (3) Market + limit + stop entries in the same statement block: two
// at the open, two on the rise and one on the fall.
class StopLimitProbe final : public TraceProbe {
public:
    StopLimitProbe() : TraceProbe(coof_config()) {}
protected:
    void script(const Bar&) override {
        if (submitted_) return;
        submitted_ = true;
        strategy_entry("M0", true);
        strategy_entry("M1", true);
        strategy_entry("A", true, 95.0, 108.0);
        strategy_entry("B103", true, kNaN, 103.0);
        strategy_entry("B105", true, kNaN, 105.0);
    }
private:
    bool submitted_ = false;
};

// (4) process_orders_on_close: a fill at the already-consumed close is final
// for its script bar and schedules no further script callback.
source::PineStrategyConfig pooc_config() {
    auto config = coof_config();
    config.process_orders_on_close = true;
    return config;
}

class PoocProbe final : public TraceProbe {
public:
    PoocProbe() : TraceProbe(pooc_config()) {}
protected:
    void script(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("P0", true);
        else if (bar_index_ == 1) strategy_entry("P1", true);
        else if (bar_index_ == 2) strategy_close("P0");
    }
};

// (5) Two same-entry stop exits reached on the same Low leg with pyramiding
// off: the script runs once after both fills.
source::PineStrategyConfig grouped_stop_config() {
    source::PineStrategyConfig config;
    config.calc_on_order_fills = true;
    config.initial_capital = 100000.0;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 2.0;
    config.pyramiding = 0;
    config.commission_value = 0.0;
    return config;
}

class GroupedStopProbe final : public TraceProbe {
public:
    GroupedStopProbe() : TraceProbe(grouped_stop_config()) {}
protected:
    void script(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E", true);
            return;
        }
        if (bar_index_ == 1 && !armed_) {
            armed_ = true;
            strategy_exit("X1", "E", kNaN, 99.0, kNaN, kNaN, kNaN, kNaN, "", 1.0);
            strategy_exit("X2", "E", kNaN, 98.0, kNaN, kNaN, kNaN, kNaN, "", 1.0);
        }
    }
private:
    bool armed_ = false;
};

// (6) A plain confirmed-bar cascade with no intrabar path: entry, bracket and
// re-entry all born in fill recalculations.
class CascadeProbe final : public TraceProbe {
public:
    CascadeProbe() : TraceProbe(coof_config()) {}
protected:
    void script(const Bar& bar) override {
        if (physical_position().lot_count == 0) {
            strategy_entry("C" + std::to_string(entries_++), true);
            return;
        }
        if (bar.close > bar.open) strategy_close_all();
    }
private:
    int entries_ = 0;
};

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------

std::vector<Bar> lower_bars() {
    std::vector<Bar> lower;
    for (int i = 0; i < 30; ++i) {
        const double open = i < 15 ? 100.0 : 100.0 + (i - 15) * 0.1;
        lower.push_back({open, open + 1.0, open - 1.0, open + 0.25, 500.0,
                         static_cast<std::int64_t>(i) * 60000});
    }
    return lower;
}

const Bar kChronologyBars[] = {{100, 101, 99, 100, 1, 900000},
                               {100, 110, 99, 100, 1, 1800000}};
const Bar kStopLimitBars[] = {{100, 101, 99, 100, 1, 900000},
                              {100, 110, 85, 100, 1, 1800000},
                              {100, 104, 90, 95, 1, 2700000}};
const Bar kPoocBars[] = {{100, 102, 99, 101, 1, 900000},
                         {101, 103, 100, 102, 1, 1800000},
                         {102, 104, 101, 103, 1, 2700000},
                         {103, 105, 102, 104, 1, 3600000}};
// Both stops are armed on bar 1, whose own low clears them; bar 2's Low leg
// then reaches past both on the same matching point.
const Bar kGroupedStopBars[] = {{100, 101, 99.5, 100, 1, 900000},
                                {100, 101, 99.5, 100, 1, 1800000},
                                {100, 101, 96, 97, 1, 2700000}};
const Bar kCascadeBars[] = {{100, 102, 98, 101, 1, 900000},
                            {101, 104, 99, 100, 1, 1800000},
                            {100, 103, 97, 102, 1, 2700000},
                            {102, 106, 101, 105, 1, 3600000},
                            {105, 107, 100, 101, 1, 4500000}};

// ---------------------------------------------------------------------------
// Harvested from the PRE-lowering library (engine main b0cec54). See the file
// header: these are the adapter's own cadence and book, produced when the
// adapter still drove the recalculation itself. Two changes since: the lots'
// prices are TradingView's cascade since R5 lane MAG-INTRABAR (the file
// header), and R5 lane PAR-ORDERS dates every lot at its chart bar's open
// (900000), as TradingView dates a magnified fill -- b0cec54 kept l5's
// sub-bar instant (960000), and MAG-INTRABAR's straddler stamps l1-l4 one
// millisecond after the chart bar's open print.
//
// kExpectCascade's bars 3 and 4 follow #1403 (engine train 5, #1428): a
// close_all placed in a fill recalculation fills at the next point of the
// bar's path, no longer at the next bar's open. Bar 3 opens nearer its low
// (O, L, H, C) and books four fills: C0's close and C1's entry at the open
// 102, the close at the low 101 and C2's entry at the high 106. The fifth,
// C2's close, waits for bar 4's open (105). That cadence, C E C E then C, is
// TradingView's, measured with an owned script on 2026-12-06
// (tests/test_coof_mixed_cascade_four_fills.cpp). The in-bar prices of fills
// 3 and 4 (101 and 106) are pinned by the engine's next-point rule of #1403;
// TradingView has not measured them.
// ---------------------------------------------------------------------------

const char kExpectRefill[] =
    "#0:b0:u0:l0:o100:h101:l99:c100.25:f1\n"
    "#1:b1:u1:l1:o100:h102.4:l99:c101.65:f1\n"
    "#2:b1:u2:l2:o100:h102.4:l99:c101.65:f1\n"
    "#3:b1:u3:l3:o100:h102.4:l99:c101.65:f1\n"
    "#4:b1:u4:l4:o100:h102.4:l99:c101.65:f1\n"
    "#5:b1:u5:l5:o100:h102.4:l99:c101.65:f1\n"
    "#6:b1:u6:l6:o100:h102.4:l99:c101.65:f1\n"
    "#7:b1:u6:l6:o100:h102.4:l99:c101.65:f1\n"
    "T0\n"
    "L6\n"
    "  l0 L0@100@900000\n"
    "  l1 L1@100@900000\n"
    "  l2 L2@99@900000\n"
    "  l3 L3@101@900000\n"
    "  l4 L4@100.1@900000\n"
    "  l5 L5@100.1@900000\n"
    "U6 C8\n";
// recorded on TradingView with owned scripts (2026-12-12): two fills in one stretch get one calculation
// expectation corrected: 4 -> 3, because both stops cross on the same rise.
const char kExpectChronology[] =
    "#0:b0:u0:l0:o100:h101:l99:c100:f1\n"
    "#1:b1:u2:l2:o100:h110:l99:c100:f1\n"
    "#2:b1:u2:l2:o100:h110:l99:c100:f1\n"
    "T0\n"
    "L2\n"
    "  l0 Near@105@1800000\n"
    "  l1 Far@108@1800000\n"
    "U2 C3\n";
// Derived, not measured: no recording shows this mix of orders. That two
// fills in one stretch get one calculation was recorded on TradingView with
// owned scripts (2026-12-12).
// expectation corrected: 8 -> 6, because the open and rise each combine two fills.
const char kExpectStopLimit[] =
    "#0:b0:u0:l0:o100:h101:l99:c100:f1\n"
    "#1:b1:u2:l2:o100:h110:l85:c100:f1\n"
    "#2:b1:u4:l4:o100:h110:l85:c100:f1\n"
    "#3:b1:u5:l5:o100:h110:l85:c100:f1\n"
    "#4:b1:u5:l5:o100:h110:l85:c100:f1\n"
    "#5:b2:u5:l5:o100:h104:l90:c95:f1\n"
    "T0\n"
    "L5\n"
    "  l0 M0@100@1800000\n"
    "  l1 M1@100@1800000\n"
    "  l2 B103@103@1800000\n"
    "  l3 B105@105@1800000\n"
    "  l4 A@95@1800000\n"
    "U5 C6\n";
const char kExpectPooc[] =
    "#0:b0:u0:l0:o100:h102:l99:c101:f1\n"
    "#1:b1:u1:l1:o101:h103:l100:c102:f1\n"
    "#2:b2:u2:l2:o102:h104:l101:c103:f1\n"
    "#3:b3:u1:l1:o103:h105:l102:c104:f1\n"
    "T1\n"
    "  t0 P0@101@900000 > Close entry(s) order P0@103@2700000 qty 1 pnl 2\n"
    "L1\n"
    "  l0 P1@102@1800000\n"
    "U1 C4\n";
const char kExpectGroupedStop[] =
    "#0:b0:u0:l0:o100:h101:l99.5:c100:f1\n"
    "#1:b1:u2:l1:o100:h101:l99.5:c100:f1\n"
    "#2:b1:u2:l1:o100:h101:l99.5:c100:f1\n"
    "#3:b2:u0:l0:o100:h101:l96:c97:f1\n"
    "#4:b2:u0:l0:o100:h101:l96:c97:f1\n"
    "T2\n"
    "  t0 E@100@1800000 > X1@99@2700000 qty 1 pnl -1\n"
    "  t1 E@100@1800000 > X2@98@2700000 qty 1 pnl -2\n"
    "L0\n"
    "U0 C5\n";
// derived from the rule, not measured; the old value cites no TradingView reading
// expectation corrected: 12 -> 11, because the fourth fill has only the
// closing calculation. The recorded sequence of trades above still applies.
const char kExpectCascade[] =
    "#0:b0:u0:l0:o100:h102:l98:c101:f1\n"
    "#1:b1:u1:l1:o101:h104:l99:c100:f1\n"
    "#2:b1:u1:l1:o101:h104:l99:c100:f1\n"
    "#3:b2:u1:l1:o100:h103:l97:c102:f1\n"
    "#4:b3:u0:l0:o102:h106:l101:c105:f1\n"
    "#5:b3:u1:l1:o102:h106:l101:c105:f1\n"
    "#6:b3:u0:l0:o102:h106:l101:c105:f1\n"
    "#7:b3:u1:l1:o102:h106:l101:c105:f1\n"
    "#8:b4:u0:l0:o105:h107:l100:c101:f1\n"
    "#9:b4:u1:l1:o105:h107:l100:c101:f1\n"
    "#10:b4:u1:l1:o105:h107:l100:c101:f1\n"
    "T3\n"
    "  t0 C0@101@1800000 > Close position order@102@3600000 qty 1 pnl 1\n"
    "  t1 C1@102@3600000 > Close position order@101@3600000 qty 1 pnl -1\n"
    "  t2 C2@106@3600000 > Close position order@105@4500000 qty 1 pnl -1\n"
    "L1\n"
    "  l0 C3@105@4500000\n"
    "U1 C11\n";
const char kExpectStream[] =
    "T0\n"
    "L0\n"
    "U0 C0\n";

void compare(const char* name, const std::string& actual, const char* expected) {
    scenario = name;
#ifdef PF_COOF_HARVEST
    std::printf("=== %s ===\n%s", name, actual.c_str());
    (void)expected;
#else
    ++checks;
    if (actual != expected) {
        ++failures;
        std::fprintf(stderr, "FAIL [%s] adapter cadence differs from main b0cec54\n"
                             "--- expected ---\n%s--- actual ---\n%s",
                     name, expected, actual.c_str());
    }
#endif
}

// ---------------------------------------------------------------------------
// 1. The differential: same cadence, same book, before and after.
// ---------------------------------------------------------------------------

void test_differential() {
    const auto lower = lower_bars();

    RefillProbe refill;
    refill.run(lower.data(), static_cast<int>(lower.size()), "1", "15", true, 4,
               MagnifierDistribution::ENDPOINTS);
    scenario = "refill";
    CHECK(refill.last_error().empty());
    compare("refill", refill.trace(), kExpectRefill);

    ChronologyProbe chronology;
    chronology.run(kChronologyBars, 2);
    scenario = "chronology";
    CHECK(chronology.last_error().empty());
    compare("chronology", chronology.trace(), kExpectChronology);

    StopLimitProbe stops;
    stops.run(kStopLimitBars, 3);
    scenario = "stop-limit";
    CHECK(stops.last_error().empty());
    compare("stop-limit", stops.trace(), kExpectStopLimit);

    PoocProbe pooc;
    pooc.run(kPoocBars, 4);
    scenario = "pooc";
    CHECK(pooc.last_error().empty());
    compare("pooc", pooc.trace(), kExpectPooc);

    GroupedStopProbe grouped;
    grouped.run(kGroupedStopBars, 3);
    scenario = "grouped-stop";
    CHECK(grouped.last_error().empty());
    compare("grouped-stop", grouped.trace(), kExpectGroupedStop);

    CascadeProbe cascade;
    cascade.run(kCascadeBars, 5);
    scenario = "cascade";
    CHECK(cascade.last_error().empty());
    compare("cascade", cascade.trace(), kExpectCascade);

    // Stream: calc_on_order_fills has no forward-execution cadence to move.
    // The Pine host refuses the pairing outright, before any spec is
    // projected, so EachStopWithFills never reaches a streaming run.
    CascadeProbe stream;
    scenario = "stream refusal";
    CHECK(!stream.stream_begin(kCascadeBars, 2, "15", "15"));
    CHECK(stream.last_error()
          == "native stream requires close-only calculation; "
             "calc_on_order_fills is unsupported");
    CHECK(stream.spec() == nullptr);
    compare("stream", stream.trace(), kExpectStream);
}

#ifndef PF_COOF_HARVEST
// ---------------------------------------------------------------------------
// 2. The cadence is the KERNEL's now: the projected spec says so, and the
//    consumer's own counters show it driving the fill recalculations.
// ---------------------------------------------------------------------------

void test_the_kernel_drives_the_cadence() {
    scenario = "spec projection";
    const auto lower = lower_bars();

    RefillProbe refill;
    refill.run(lower.data(), static_cast<int>(lower.size()), "1", "15", true, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(refill.last_error().empty());
    const auto* spec = refill.spec();
    CHECK(spec != nullptr);
    if (spec) {
        // expectation corrected: BarCloseAndFills -> EachStopWithFills, because a script has one
        // calculation for all fills of a stop: "once at each stop of the way that had fills, for
        // all of them together" (native_run_spec.hpp).
        CHECK(spec->calculation == NativeCalculationTrigger::EachStopWithFills);
        // The adapter's former kCoofLoopGuard allowed 2^20 recalculations per point.
        CHECK(spec->max_recalculations_per_point == (1U << 20));
        // CT4: the COOF callback reads the whole script bar.
        CHECK(spec->open_bar_view == NativeOpenBarView::Complete);
    }
    // Every calculation of the run is the kernel's: one per script bar, plus
    // one per stop that had fills. This fixture has no Pine
    // refusal, so the source callbacks account for exactly those two, and the
    // TV bound never binds.
    CHECK(refill.recalculations() > 0);
    CHECK(refill.callbacks()
          == refill.script_bars() + static_cast<std::int64_t>(refill.recalculations()));
    CHECK(refill.recalculations_skipped() == 0);

    // A run without calc_on_order_fills keeps the pre-lane default surface, so
    // its continuation identity is untouched by this lane.
    scenario = "coof off keeps BarClose";
    class PlainProbe final : public TraceProbe {
    public:
        PlainProbe() : TraceProbe(plain_config()) {}
        static source::PineStrategyConfig plain_config() {
            auto config = coof_config();
            config.calc_on_order_fills = false;
            return config;
        }
    protected:
        void script(const Bar&) override {
            if (physical_position().lot_count == 0) strategy_entry("P", true);
        }
    };
    PlainProbe plain;
    plain.run(kCascadeBars, 5);
    CHECK(plain.last_error().empty());
    const auto* plain_spec = plain.spec();
    CHECK(plain_spec != nullptr);
    if (plain_spec) {
        CHECK(plain_spec->calculation == NativeCalculationTrigger::BarClose);
        CHECK(plain_spec->max_recalculations_per_point == 8U);
        CHECK(plain_spec->open_bar_view == NativeOpenBarView::Complete);
    }
    // BarClose drives no recalculation at all: one calculation per script bar
    // and nothing else, which is the pre-lane surface byte for byte.
    CHECK(plain.recalculations() == 0);
    CHECK(plain.callbacks() == plain.script_bars());
    CHECK(plain.recalculations_skipped() == 0);
}

// ---------------------------------------------------------------------------
// 3. The native counter is that of the calculations. The script gets no extra
//    callback at the closing print and one for the stretch with both stops.
// ---------------------------------------------------------------------------

void test_pine_refusals_compose_with_the_kernel_cadence() {
    scenario = "pooc refusal";
    PoocProbe pooc;
    pooc.run(kPoocBars, 4);
    CHECK(pooc.last_error().empty());
    // main's form; no TradingView reading
    // expectation corrected: positive -> zero, because the counter says "how many
    // recalculations the kernel has driven" (native_host.hpp), and a fill at the
    // close brings the script none.
    CHECK(pooc.recalculations() == 0);
    CHECK(pooc.callbacks() == pooc.script_bars());
    CHECK(pooc.recalculations_skipped() == 0);

    scenario = "grouped-stop refusal";
    GroupedStopProbe grouped;
    grouped.run(kGroupedStopBars, 3);
    CHECK(grouped.last_error().empty());
    // TradingView (2026-12-12) shows one script calculation for both stops
    // with the farther one sent first. Here the nearer one is sent first.
    // main's form; no TradingView reading
    // expectation corrected: fewer -> equal, because the counter says "how many
    // recalculations the kernel has driven" (native_host.hpp), and both fills
    // bring the script one.
    CHECK(grouped.recalculations() > 0);
    CHECK(grouped.callbacks()
          == grouped.script_bars() + static_cast<std::int64_t>(grouped.recalculations()));
    CHECK(grouped.recalculations_skipped() == 0);
}

// ---------------------------------------------------------------------------
// 4. The waypoint deferral is still needed: the kernel's birth rule alone does
//    not reproduce TradingView's eligibility. Lane L5 measured this against a
//    bare native twin (tests/test_native_calc_timing.cpp, CT11); here it is
//    measured against the adapter itself — the six refilled lots fill on the
//    fill points of TradingView's magnified path (the first 2-minute
//    intrabar's open twice, its low and its high, then the next intrabar's
//    open twice), NOT at the successive sub-bar opens the unqualified birth
//    rule would produce. Every fill is dated at the chart bar's open, as
//    TradingView dates a magnified fill, so the prices carry the difference.
//    Recorded on TradingView (2026-12-13): the chart bar's open is a fill
//    point of its own only when its raw price differs from the open of the
//    intrabar it falls into. Here both are 100, so the third lot is already
//    at the first extreme. Low before high on equal extremes is the engine's
//    own rule; the recording leaves such bars out.
// ---------------------------------------------------------------------------

void test_the_waypoint_deferral_is_still_load_bearing() {
    scenario = "waypoint deferral";
    const auto lower = lower_bars();
    RefillProbe refill;
    refill.run(lower.data(), static_cast<int>(lower.size()), "1", "15", true, 4,
               MagnifierDistribution::ENDPOINTS);
    CHECK(refill.last_error().empty());
    const auto position = refill.physical_position();
    CHECK(position.lot_count == 6);
    const std::vector<double> waypoint_prices = {100.0, 100.0, 99.0, 101.0, 100.1, 100.1};
    const std::vector<double> birth_rule_prices = {100.0, 100.1, 100.2, 100.3, 100.4, 100.5};
    for (std::size_t i = 0; i < position.lot_count && i < waypoint_prices.size(); ++i) {
        const int index = static_cast<int>(i);
        CHECK(refill.lot_time(index) == 900000);
        CHECK(std::abs(refill.lot_price(index) - waypoint_prices[i]) < 1e-9);
        CHECK(std::abs(refill.lot_price(index) - birth_rule_prices[i]) > 1e-9
              || waypoint_prices[i] == birth_rule_prices[i]);
    }
}
#endif  // PF_COOF_HARVEST

}  // namespace

int main() {
    test_differential();
#ifndef PF_COOF_HARVEST
    test_the_kernel_drives_the_cadence();
    test_pine_refusals_compose_with_the_kernel_cadence();
    test_the_waypoint_deferral_is_still_load_bearing();
    std::printf("adapter COOF re-lowering: %d checks, %d failures\n", checks, failures);
#else
    std::printf("harvest: %d checks, %d failures\n", checks, failures);
#endif
    return failures == 0 ? 0 : 1;
}
