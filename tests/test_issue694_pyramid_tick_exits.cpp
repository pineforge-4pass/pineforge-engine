/*
 * Named tick exits over pyramided entries.
 *
 * With pyramiding, one entry id can open several trades:
 *
 *     strategy.entry("L", strategy.long)                       // twice
 *     strategy.exit("X", "L", profit = 50000, loss = 50000)    // every bar
 *
 * A profit or loss given in ticks is a distance from an entry's own fill
 * price, so each fill of "L" has its own bracket: 500.00 away from its own
 * price, for its own quantity. FIFO reports the oldest open trade first.
 * While a named exit covers the position, a later entry with that id
 * gets its own bracket at the fill.
 *
 * Every row drives the real source host over real bars and reads the trades
 * the engine closed. The expected exits are computed here from the row's own
 * inputs: each fill bar's open plus or minus the tick distance. Rows marked
 * "red-on-base" fail on a tree that prices every lot from the position's
 * average; rows marked "control" hold on both trees.
 *
 * Output: for each row a RUN line, one OBSERVED and one EXPECTED line per
 * trade, and a PASS or FAIL line; then one SUMMARY line. Exit status 1 when a
 * row failed.
 */

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kTick = 0.01;
constexpr std::int64_t kFirstBarMs = 400008LL * 3600000LL;
constexpr std::int64_t kBarMs = 60000LL;

int rows_run = 0;
int rows_failed = 0;

Bar bar_at(int index, double open, double high, double low, double close) {
    Bar bar{};
    bar.open = open;
    bar.high = high;
    bar.low = low;
    bar.close = close;
    bar.volume = 1000.0;
    bar.timestamp = kFirstBarMs + static_cast<std::int64_t>(index) * kBarMs;
    return bar;
}

// The strategy.exit("X", "L", ...) call of one bar.
struct ExitPlan {
    bool call = false;
    double profit_ticks = kNaN;
    double loss_ticks = kNaN;
    double stop = kNaN;  // a priced stop, for the control that uses no ticks
    double qty = kNaN;
    double percent = 100.0;
};

ExitPlan ticks(double profit_ticks, double loss_ticks) {
    ExitPlan plan;
    plan.call = true;
    plan.profit_ticks = profit_ticks;
    plan.loss_ticks = loss_ticks;
    return plan;
}

ExitPlan priced_stop(double stop) {
    ExitPlan plan;
    plan.call = true;
    plan.stop = stop;
    return plan;
}

class PyramidHost;

struct Script {
    bool is_long = true;
    bool close_any = false;
    // Whether a bar calls strategy.exit before strategy.entry.
    bool exit_before_entry = false;
    // strategy.entry("L", ...) calls: (bar, quantity). Each fills at the next
    // bar's open.
    std::vector<std::pair<int, double>> entries;
    std::function<ExitPlan(int)> exit_at;
    std::function<void(PyramidHost&, int)> after_orders;
};

class PyramidHost final : public source::PineStrategyHost {
public:
    explicit PyramidHost(Script script) : script_(std::move(script)) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.close_entries_rule_any = script_.close_any;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_mintick(kTick);
    }

    void on_source_bar(const Bar&) override {
        const int bar = calls_++;
        const ExitPlan plan = script_.exit_at ? script_.exit_at(bar) : ExitPlan{};
        if (script_.exit_before_entry) place("L", plan);
        for (const auto& entry : script_.entries) {
            if (entry.first != bar) continue;
            strategy_entry("L", script_.is_long, kNaN, kNaN, entry.second);
        }
        if (!script_.exit_before_entry) place("L", plan);
        if (script_.after_orders) script_.after_orders(*this, bar);
    }

    using PineStrategyHost::strategy_close;
    using PineStrategyHost::strategy_entry;
    using PineStrategyHost::strategy_exit_cancel_bracket;

    void place(const char* id, const ExitPlan& plan) {
        if (!plan.call) return;
        strategy_exit("X", id, kNaN, plan.stop, kNaN, kNaN, kNaN, plan.percent, "",
                      plan.qty, "", plan.profit_ticks, plan.loss_ticks);
    }

private:
    Script script_;
    int calls_ = 0;
};

struct Row {
    double entry = kNaN;
    double exit = kNaN;
    double quantity = kNaN;
    bool is_long = true;
    int entry_bar = -1;
    int exit_bar = -1;
    bool open_at_end = false;
};

Row expect(double entry, double exit, double quantity, bool is_long, int entry_bar, int exit_bar,
           bool open_at_end = false) {
    return {entry, exit, quantity, is_long, entry_bar, exit_bar, open_at_end};
}

bool near(double left, double right) {
    return std::isfinite(left) && std::isfinite(right) && std::fabs(left - right) <= 1e-6;
}

const char* side_name(bool is_long) { return is_long ? "long" : "short"; }

// The report lists closed trades in fill order, followed by the open lot
// if one remains. Its mark at the final close is not a fill.
void check_trades(const char* row, const char* kind, const Script& script,
                  const std::vector<Bar>& bars, std::vector<Row> want,
                  std::optional<Row> want_open = std::nullopt) {
    PyramidHost host(script);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    const std::string error = host.last_error();
    if (want_open) want.push_back(*want_open);
    std::vector<Row> got;
    bool open_matches = true;
    for (int index = 0; index < host.report_trade_count(); ++index) {
        const Trade trade = host.get_report_trade(index);
        if (trade.open_at_end) {
            open_matches = want_open && trade.entry_bar_index == want_open->entry_bar
                && trade.entry_price == want_open->entry && trade.qty == want_open->quantity
                && trade.is_long == want_open->is_long;
        }
        got.push_back({trade.entry_price, trade.exit_price, trade.qty, trade.is_long,
                       trade.entry_bar_index, trade.exit_bar_index, trade.open_at_end});
    }
    bool pass = error.empty() && open_matches && got.size() == want.size();
    for (std::size_t index = 0; pass && index < want.size(); ++index) {
        pass = got[index].is_long == want[index].is_long
            && got[index].open_at_end == want[index].open_at_end
            && near(got[index].entry, want[index].entry)
            && near(got[index].exit, want[index].exit)
            && near(got[index].quantity, want[index].quantity)
            && got[index].entry_bar == want[index].entry_bar
            && got[index].exit_bar == want[index].exit_bar;
    }
    ++rows_run;
    if (!pass) ++rows_failed;
    std::printf("ROW %s RUN kind=%s trades=%zu expected_trades=%zu error=\"%s\"\n",
                row, kind, got.size(), want.size(), error.c_str());
    for (std::size_t index = 0; index < got.size(); ++index) {
        std::printf("ROW %s OBSERVED trade=%zu side=%s entry=%.8f exit=%.8f qty=%.8f "
                    "entry_bar=%d exit_bar=%d open=%d\n",
                    row, index, side_name(got[index].is_long), got[index].entry,
                    got[index].exit, got[index].quantity, got[index].entry_bar,
                    got[index].exit_bar, got[index].open_at_end);
    }
    for (std::size_t index = 0; index < want.size(); ++index) {
        std::printf("ROW %s EXPECTED trade=%zu side=%s entry=%.8f exit=%.8f qty=%.8f "
                    "entry_bar=%d exit_bar=%d open=%d\n",
                    row, index, side_name(want[index].is_long), want[index].entry,
                    want[index].exit, want[index].quantity, want[index].entry_bar,
                    want[index].exit_bar, want[index].open_at_end);
    }
    std::printf("ROW %s %s\n", row, pass ? "PASS" : "FAIL");
}

// The reported shape: two market entries of one unit, a 500.00 bracket in
// ticks called on every bar after the entry call. The fills are bar 1's and
// bar 3's opens, 40010 and 39996; bar 5 falls through both stops, 39510 and
// 39496. The prices are made up.
std::vector<Bar> reported_bars() {
    return {
        bar_at(0, 40000.00, 40015.00, 39990.00, 40000.00),
        bar_at(1, 40010.00, 40015.00, 39990.00, 40000.00),
        bar_at(2, 40000.00, 40015.00, 39980.00, 39985.00),
        bar_at(3, 39996.00, 40005.00, 39975.00, 39995.00),
        bar_at(4, 39995.00, 40005.00, 39955.00, 39965.00),
        bar_at(5, 39965.00, 39970.00, 39455.00, 39475.00),
        bar_at(6, 39475.00, 39480.00, 39470.00, 39475.00),
    };
}

// The same two prices in the other order: the older entry is the lower one,
// so the newer entry's stop is reached first (bar 5) and the older entry's a
// bar later (bar 6).
std::vector<Bar> reversed_bars() {
    return {
        bar_at(0, 39990.00, 40000.00, 39980.00, 39990.00),
        bar_at(1, 39996.00, 40005.00, 39985.00, 39995.00),
        bar_at(2, 39995.00, 40010.00, 39990.00, 40005.00),
        bar_at(3, 40010.00, 40015.00, 40000.00, 40010.00),
        bar_at(4, 40010.00, 40015.00, 39960.00, 39965.00),
        bar_at(5, 39965.00, 39970.00, 39500.00, 39505.00),
        bar_at(6, 39505.00, 39508.00, 39480.00, 39485.00),
        bar_at(7, 39485.00, 39490.00, 39480.00, 39485.00),
    };
}

// Fills at 100 (bar 1) and 104 (bar 3); bar 4 reaches 94 and not 90; bar 5
// reaches 88.
std::vector<Bar> unequal_bars() {
    return {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2, 100.0, 104.5, 99.5, 104.0),
        bar_at(3, 104.0, 105.0, 103.0, 104.0),
        bar_at(4, 104.0, 104.5, 93.5, 95.0),
        bar_at(5, 95.0, 95.5, 87.0, 88.0),
        bar_at(6, 88.0, 88.5, 87.5, 88.0),
    };
}

// Short entries at 100 (bar 1) and 104 (bar 3); bar 5 rises through 110 and
// 114.
std::vector<Bar> short_bars() {
    return {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2, 100.0, 104.5, 99.5, 104.0),
        bar_at(3, 104.0, 104.5, 103.5, 104.0),
        bar_at(4, 104.0, 104.5, 103.5, 104.0),
        bar_at(5, 104.0, 115.0, 103.5, 114.5),
        bar_at(6, 114.5, 115.0, 114.0, 114.5),
    };
}

// Fills at 100 (bar 1) and 104 (bar 3). Bar 3 itself falls to 93, below the
// second entry's own 94. Bar 4 opens at 91.5, below 94, and falls to 89.
std::vector<Bar> cutoff_bars() {
    return {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2, 100.0, 104.5, 99.5, 104.0),
        bar_at(3, 104.0, 104.5, 93.0, 95.0),
        bar_at(4, 91.5, 92.0, 89.0, 89.5),
        bar_at(5, 89.5, 90.0, 89.0, 89.5),
    };
}

// Fills at 100 (bar 1) and 104 (bar 3); bar 5 falls through 90.
std::vector<Bar> priced_stop_bars() {
    return {
        bar_at(0, 100.0, 100.5, 99.5, 100.0),
        bar_at(1, 100.0, 100.5, 99.5, 100.0),
        bar_at(2, 100.0, 104.5, 99.5, 104.0),
        bar_at(3, 104.0, 104.5, 103.5, 104.0),
        bar_at(4, 104.0, 104.5, 103.5, 104.0),
        bar_at(5, 104.0, 104.5, 89.0, 89.5),
        bar_at(6, 89.5, 90.0, 89.0, 89.5),
    };
}

// The hourly bars, traced by hand under CrossoverHost's script below. The entry
// condition is `cross || (held > 0 && rally)`; `rally` is evaluated only on bars
// where `cross` is false and a position is open. Each entry is 10 % of the
// equity at its signal bar, divided by that bar's close and floored to
// 0.00001. Each fill's bracket is 500.00 from its own price. EMA weights: fast
// 2/10, slow 2/22.
//   0-20  close 1,000: both EMAs are 1,000.
//   21    close 1,100: fast 1,020 crosses slow 1,009.09. Entry 1 is asked for:
//         10 % of 10,000 at 1,100 is 0.90909.
//   22    entry 1 fills at its open, 1,100: stop 600. Close 1,000: fast 1,016,
//         and rally's first value is false.
//   23    close 1,100: fast 1,032.8; rally crosses (1,000 <= 1,016, then
//         1,100 > 1,032.8). Entry 2 is asked for, one entry is open, cap two.
//         Its open profit is 0.90909 * (1,100 - 1,100) = 0, so entry 2 is 10 %
//         of 10,000 at 1,100 again: 0.90909, the same size as entry 1.
//   24    entry 2 fills at its open, 1,200: stop 700. Close 1,000 is below
//         fast 1,026.24: no rally.
//   25    low 650: entry 2's stop 700 fills for 0.90909 and, first in, first
//         out, closes all of entry 1 at 700. 600 is not reached. Close 1,000 is
//         below fast 1,020.99: no rally.
//   26    low 550: entry 1's stop 600 fills for 0.90909 and closes all of
//         entry 2 at 600. Close 1,000 is below fast 1,016.79: no rally.
// The sizes are equal, so each stop closes one whole trade: two closed trades.
// Unequal sizes would split entry 1 into two closed rows.
std::vector<Bar> hourly_bars() {
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 1000.0,
                        kFirstBarMs
                            + static_cast<std::int64_t>(bars.size()) * 3600000LL});
    };
    for (int index = 0; index < 21; ++index) add(1000, 1000, 1000, 1000);
    add(1000, 1100, 1000, 1100);  // 21: first crossover.
    add(1100, 1110, 1000, 1000);  // 22: first fill, no second crossover.
    add(1000, 1200, 1000, 1100);  // 23: second crossover, sized like the first.
    add(1200, 1250, 1000, 1000);  // 24: second fill, no rally entry.
    add(1200, 1210, 650, 1000);   // 25: reaches only the 700 stop.
    add(700, 1000, 550, 1000);    // 26: reaches the 600 stop.
    return bars;
}

class CrossoverHost final : public source::PineStrategyHost {
public:
    explicit CrossoverHost(int pyramiding) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.initial_capital = 10000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10;
        config.pyramiding = pyramiding;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_type("crypto");
        set_syminfo_mintick(kTick);
        set_syminfo_metadata("mincontract", 0.00001);
        set_syminfo_metadata("series_origin_ms", kFirstBarMs);
    }

    void on_source_bar(const Bar& bar) override {
        first_possible_entry.push_back(next_entry_);
        const double fast = fast_.compute(bar.close);
        const double slow = slow_.compute(bar.close);
        const bool cross = trend_.compute(fast, slow);
        const double held = signed_position_size();
        if (held == 0) next_entry_ = pine_bar_index() + 1;
        // The script asks for the second crossover only when the first is false
        // and a position is open, so its history holds those bars alone.
        if (cross || (held > 0 && rally_.compute(bar.close, fast))) {
            strategy_entry("Long", true);
        }
        strategy_exit("Long exit", "Long", kNaN, kNaN, kNaN, kNaN, kNaN, 100, "", kNaN,
                      "", 50000, 50000);
    }

    // A bracket cannot outlive a flat book. At a bar's intrabar fill the
    // last observed calculation was at the preceding bar's close.
    std::vector<int> first_possible_entry;

private:
    int next_entry_ = 0;
    ta::EMA fast_{9};
    ta::EMA slow_{21};
    ta::Crossover trend_;
    ta::Crossover rally_;
};

// Not measured on TradingView: the bars are invented and every expected value
// is derived by hand here, from the trace above hourly_bars(). Both entries
// are 0.90909, and each tick bracket is 50,000 * 0.01 = 500: the stops are 600
// (fill 1,100) and 700 (fill 1,200). Bar 25 reaches 700 but not 600, and bar
// 26 reaches 600. FIFO therefore reports the older entry at 700 on bar 25 and
// the newer entry at 600 on bar 26 when the cap is two. With cap one the add
// on bar 23 is refused, so the first entry closes at 600 on bar 26. The
// control sets bar 26's low to 650: the 600 stop is not reached, so one fewer
// trade closes.
void check_crossover(const std::vector<Bar>& bars, int pyramiding) {
    CrossoverHost host(pyramiding);
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    const bool pyramid = pyramiding == 2;
    const char* row = pyramid ? "hourly-crossover-pyramid" : "hourly-crossover-single";
    std::vector<int> openings;
    for (int i = 0; i < host.report_trade_count(); ++i) {
        openings.push_back(host.get_report_trade(i).entry_bar_index);
    }
    int other_level = 0;
    int invalid = 0;
    int first_stop = 0;
    int second_stop = 0;
    double first_exit = kNaN;
    double second_exit = kNaN;
    for (int i = 0; i < host.trade_count(); ++i) {
        const Trade t = host.get_trade(i);
        const int entry = t.entry_bar_index;
        const int exit = t.exit_bar_index;
        if (entry < 0 || entry > exit || exit >= static_cast<int>(bars.size())
            || exit >= static_cast<int>(host.first_possible_entry.size()) || !t.is_long
            || t.entry_id != "Long" || t.exit_id != "Long exit" || !(t.qty > 0)
            || !near(t.entry_price, bars[entry].open)) {
            ++invalid;
            continue;
        }
        const auto at_level = [&](int origin) {
            return near(std::fabs(t.exit_price - bars[origin].open), 500.0);
        };
        if (!at_level(entry)) {
            ++other_level;
            bool found = false;
            for (const int origin : openings) {
                if (origin >= host.first_possible_entry[exit] && origin <= exit
                    && at_level(origin)) {
                    found = true;
                    break;
                }
            }
            if (!found) ++invalid;
        }
        if (entry == 22) {
            first_exit = t.exit_price;
            if (exit == 25 && near(t.exit_price, 700.0)) ++first_stop;
        }
        if (entry == 24) {
            second_exit = t.exit_price;
            if (exit == 26 && near(t.exit_price, 600.0)) ++second_stop;
        }
    }
    const int want_closed = pyramid ? 2 : 1;
    const int expected_other = pyramid ? 2 : 0;
    std::printf("ROW %s OBSERVED closed=%d other_level=%d invalid=%d exit_22=%.2f "
                "exit_24=%.2f first_possible=%zu error=\"%s\"\n", row,
                host.trade_count(), other_level, invalid, first_exit, second_exit,
                host.first_possible_entry.size(), host.last_error().c_str());
    std::printf("ROW %s EXPECTED closed=%d other_level=%d invalid=0 exit_22=%.2f "
                "exit_24=%.2f first_possible=%zu\n", row, want_closed, expected_other,
                pyramid ? 700.0 : 600.0, pyramid ? 600.0 : kNaN, bars.size());
    const bool pass = host.last_error().empty() && host.first_possible_entry.size() == bars.size()
        && host.trade_count() == want_closed && invalid == 0 && other_level == expected_other
        && (pyramid ? (first_stop == 1 && second_stop == 1) : near(first_exit, 600.0));
    std::printf("ROW %s RUN kind=%s\n", row, pyramid ? "red-on-base" : "control");
    std::printf("ROW %s %s\n", row, pass ? "PASS" : "FAIL");
    ++rows_run;
    if (!pass) ++rows_failed;

    auto control_bars = bars;
    control_bars.back().low = 650.0;
    control_bars.back().close = 650.0;
    CrossoverHost control(pyramiding);
    control.run(control_bars.data(), static_cast<int>(control_bars.size()), "60", "60");
    const int changed = control.trade_count();
    const int expected = pyramid ? 1 : 0;
    const bool ready = host.last_error().empty() && control.last_error().empty();
    const bool control_pass = ready && host.trade_count() == want_closed && changed == expected;
    if (!ready) {
        std::printf("ROW %s CONTROL NOT COMPARED: baseline error=\"%s\" changed error=\"%s\" "
                    "expected both empty\n", row, host.last_error().c_str(),
                    control.last_error().c_str());
    }
    std::printf("ROW %s CONTROL %s baseline_closed=%d/%d changed_closed=%d/%d "
                "baseline_error=\"%s\" changed_error=\"%s\" expected_empty\n",
                row, control_pass ? "PASS" : "FAIL", host.trade_count(), want_closed,
                changed, expected, host.last_error().c_str(), control.last_error().c_str());
    if (!control_pass) ++rows_failed;
}

Script script_of(bool is_long, bool exit_before_entry,
                 std::vector<std::pair<int, double>> entries,
                 std::function<ExitPlan(int)> exit_at) {
    Script script;
    script.is_long = is_long;
    script.exit_before_entry = exit_before_entry;
    script.entries = std::move(entries);
    script.exit_at = std::move(exit_at);
    return script;
}

}  // namespace

int main() {
    const double distance = 50000.0 * kTick;  // 500.00
    const auto hourly = hourly_bars();
    check_crossover(hourly, 2);
    check_crossover(hourly, 1);

    // ---- The reported shape: each fill closes at its own stop --------------
    {
        const std::vector<Bar> bars = reported_bars();
        const double first = bars[1].open;
        const double second = bars[3].open;
        check_trades("long.each-entry-own-stop", "red-on-base",
                     script_of(true, false, {{0, 1.0}, {2, 1.0}},
                               [](int) { return ticks(50000.0, 50000.0); }),
                     bars,
                     {expect(first, first - distance, 1.0, true, 1, 5),
                      expect(second, second - distance, 1.0, true, 3, 5)});
        // One entry only: its bracket is 500.00 from its own fill on both trees.
        check_trades("control.long.single-entry", "control",
                     script_of(true, false, {{0, 1.0}},
                               [](int) { return ticks(50000.0, 50000.0); }),
                     bars, {expect(first, first - distance, 1.0, true, 1, 5)});
    }

    // ---- First in, first out: the newer entry's stop is reached first and
    // closes the older trade; the older entry's stop then closes the newer.
    {
        const std::vector<Bar> bars = reversed_bars();
        const double older = bars[1].open;
        const double newer = bars[3].open;
        check_trades("long.fifo-closes-oldest-at-newer-stop", "red-on-base",
                     script_of(true, false, {{0, 1.0}, {2, 1.0}},
                               [](int) { return ticks(50000.0, 50000.0); }),
                     bars,
                     {expect(older, newer - distance, 1.0, true, 1, 5),
                      expect(newer, older - distance, 1.0, true, 3, 6)});
        auto script = script_of(true, false, {{0, 1.0}, {2, 1.0}},
                                [](int) { return ticks(kNaN, 50000.0); });
        script.close_any = true;
        check_trades("long.any-closes-triggering-entry", "red-on-base", script, bars,
                     {expect(newer, newer - distance, 1.0, true, 3, 5),
                      expect(older, older - distance, 1.0, true, 1, 6)});
        script.entries = {{0, 1.0}};
        script.after_orders = [](PyramidHost& host, int bar) {
            if (bar == 2) host.strategy_entry("B", true, kNaN, kNaN, 1.0);
            if (bar >= 2) host.place("B", ticks(kNaN, 50000));
        };
        check_trades("long.same-exit-id-different-entries", "red-on-base", script, bars,
                     {expect(newer, newer - distance, 1.0, true, 3, 5),
                      expect(older, older - distance, 1.0, true, 1, 6)});
    }

    // ---- Unequal quantities, and a changed distance ------------------------
    // Two units at 100 and one at 104, loss = 1000 ticks: stops 90 (two
    // units) and 94 (one unit). Bar 4 reaches 94: one unit of the older trade
    // closes. From bar 4's close the script asks for 1200 ticks: the older
    // entry's stop moves to 88 and still holds two units, the two that are
    // open, across both trades.
    {
        const std::vector<Bar> bars = unequal_bars();
        const double older = bars[1].open;
        const double newer = bars[3].open;
        check_trades("long.unequal-sizes-and-repriced-distance", "red-on-base",
                     script_of(true, false, {{0, 2.0}, {2, 1.0}},
                               [](int bar) { return ticks(kNaN, bar >= 4 ? 1200.0 : 1000.0); }),
                     bars,
                     {expect(older, newer - 1000.0 * kTick, 1.0, true, 1, 4),
                      expect(older, older - 1200.0 * kTick, 1.0, true, 1, 5),
                      expect(newer, older - 1200.0 * kTick, 1.0, true, 3, 5)});
    }

    // ---- The short side ------------------------------------------------------
    {
        const std::vector<Bar> bars = short_bars();
        const double first = bars[1].open;
        const double second = bars[3].open;
        check_trades("short.each-entry-own-stop", "red-on-base",
                     script_of(false, false, {{0, 1.0}, {2, 1.0}},
                               [](int) { return ticks(1000.0, 1000.0); }),
                     bars,
                     {expect(first, first + 1000.0 * kTick, 1.0, false, 1, 5),
                      expect(second, second + 1000.0 * kTick, 1.0, false, 3, 5)});
        auto script = script_of(true, false, {{0, 2.0}, {2, 1.0}},
            [](int bar) { return bar <= 3 ? ticks(1000.0, kNaN) : ExitPlan{}; });
        script.after_orders = [](PyramidHost& host, int bar) {
            if (bar == 3) host.strategy_close("L", "", 1);
        };
        // Derived from rule 7, not measured
        // expectation corrected: 3 closes -> 2 closes and 1 open lot, because
        // the close puts both exits to sleep. Only the first lot loses units
        // at the fill, so only its target wakes up (rules 10 and 15).
        check_trades("long.profit-on-remaining-units", "red-on-base", script, bars,
                     {expect(first, bars[4].open, 1.0, true, 1, 4),
                      expect(first, first + 1000.0 * kTick, 1.0, true, 1, 5)},
                     expect(second, bars.back().close, 1.0, true, 3, 6, true));
    }

    // The standing exit covers the second entry as soon as it fills.
    // FIFO lists the older trade at the new stop and the newer one at 90.
    {
        const std::vector<Bar> bars = cutoff_bars();
        const double older = bars[1].open;
        const double newer = bars[3].open;
        check_trades("long.entry-after-exit-call-waits-for-next-call", "red-on-base",
                     script_of(true, true, {{0, 1.0}, {2, 1.0}},
                               [](int) { return ticks(kNaN, 1000.0); }),
                     bars,
                     // Derived, not measured: rules 9 and 12a give the new lot a 104 - 10 stop before bar 3 reaches 93.
                     {expect(older, newer - 1000.0 * kTick, 1.0, true, 1, 3),
                      expect(newer, older - 1000.0 * kTick, 1.0, true, 3, 4)});
        check_trades("long.pending-add-gets-stop-at-fill", "red-on-base",
                     script_of(true, false, {{0, 1.0}, {2, 1.0}},
                               [](int bar) { return bar == 2 ? ticks(kNaN, 1000) : ExitPlan{}; }),
                     bars, {expect(older, newer - 1000 * kTick, 1.0, true, 1, 3),
                            expect(newer, older - 1000 * kTick, 1.0, true, 3, 4)});
    }

    // ---- Control: a priced stop is one level for the whole entry id ---------
    {
        const std::vector<Bar> bars = priced_stop_bars();
        check_trades("control.long.priced-stop-both-entries", "control",
                     script_of(true, false, {{0, 1.0}, {2, 1.0}},
                               [](int) { return priced_stop(90.0); }),
                     bars,
                     {expect(bars[1].open, 90.0, 1.0, true, 1, 5),
                      expect(bars[3].open, 90.0, 1.0, true, 3, 5)});
        auto repriced = script_of(true, false, {{0, 1.0}, {2, 1.0}}, [](int bar) {
            return bar < 4 ? ticks(500.0, 500.0) : priced_stop(90.0);
        });
        check_trades("control.tick-exit-replaced-by-price", "control", repriced, bars,
                     {expect(100.0, 90.0, 1.0, true, 1, 5),
                      expect(104.0, 90.0, 1.0, true, 3, 5)});
    }
    {
        auto bars = short_bars();
        bars.push_back(bar_at(7, 114.5, 115.0, 114.0, 114.5));
        for (bool units : {true, false}) {
            auto partial = script_of(true, false, {{0, 2.0}}, [units](int bar) {
                if (bar == 1) return ticks(kNaN, 1000);
                if (bar != 2) return ExitPlan{};
                auto plan = ticks(1000, kNaN);
                if (units) plan.qty = 1;
                else plan.percent = 50;
                return plan;
            });
            partial.after_orders = [](PyramidHost& host, int bar) {
                if (bar == 5) host.strategy_close("L", "", 1);
            };
            check_trades(units ? "control.reissue-qty" : "reissue-qty-percent",
                         units ? "control" : "red-on-base", partial, bars,
                         {expect(100, 110, 1, true, 1, 5), expect(100, 114.5, 1, true, 1, 6)});
        }
        auto reverse = script_of(true, false, {{0, 1.0}, {2, 1.0}},
            [](int bar) { return bar <= 3 ? ticks(1000, 1000) : ExitPlan{}; });
        reverse.after_orders = [](PyramidHost& host, int bar) {
            if (bar == 3) host.strategy_entry("S", false, kNaN, kNaN, 1);
            if (bar == 5) host.strategy_close("S");
        };
        check_trades("control.reversal-retires-both-brackets", "control", reverse, bars,
                     {expect(100, 104, 1, true, 1, 4), expect(104, 104, 1, true, 3, 4),
                      expect(104, 114.5, 1, false, 4, 6)});
        auto cancel = script_of(true, false, {{0, 1.0}, {2, 1.0}}, [](int bar) {
            if (bar == 4 || bar == 5) return ExitPlan{};
            return ticks(1000, 1000);
        });
        cancel.after_orders = [](PyramidHost& host, int bar) {
            if (bar == 4) host.strategy_exit_cancel_bracket("X", "L");
        };
        check_trades("control.withdraw-and-reissue", "control", cancel, bars,
                     {expect(100, 114.5, 1, true, 1, 7), expect(104, 114.5, 1, true, 3, 7)});
    }

    std::printf("SUMMARY rows=%d passed=%d failed=%d\n", rows_run,
                rows_run - rows_failed, rows_failed);
    return rows_failed == 0 ? 0 : 1;
}
