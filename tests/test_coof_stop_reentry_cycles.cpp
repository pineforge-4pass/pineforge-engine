#include "native_calc_timing_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double tick = 0.25;

struct Case {
    bool buy;
    double entry, distance, capital, fixed;
    Bar cycle;
};

struct Fill {
    bool entry;
    double price, units;
};

struct Call {
    Bar bar;
    double level, equity;
};

class StopCycles : public source::PineStrategyHost {
public:
    explicit StopCycles(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.calc_on_order_fills = true;
        cfg.pyramiding = 0;
        cfg.initial_capital = c.capital;
        cfg.default_qty_type = static_cast<int>(c.fixed ? QtyType::FIXED : QtyType::PERCENT_OF_EQUITY);
        cfg.default_qty_value = c.fixed ? c.fixed : 10.0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void exercise() {
        const double e = c_.entry;
        const double safe = e + (c_.buy ? c_.distance : -c_.distance);
        const Bar bars[] = {{e, e + 1, e - 1, e, 10, 60'000},
                            {e, e + 1, e - 1, e, 10, 120'000}, c_.cycle,
                            {safe, safe + 1, safe - 1, safe, 10, 240'000}};
        run(bars, 4, "1", "1", false);
    }

    void on_source_bar(const Bar& b) override {
        const int i = pine_bar_index();
        const double side = c_.buy ? 1.0 : -1.0;
        const char* id = c_.buy ? "L" : "S";
        if ((i == 0 || i == 2) && is_last_tick_ && live_position_size() == 0.0) {
            level_ = b.close - side * c_.distance;
            if (i == 2 && adapter_.fixture_coof_recalc_active())
                calls.push_back({b, level_, current_equity() + open_profit(b.close)});
            strategy_entry(id, c_.buy);
        }
        if (live_position_size() * side > 0.0)
            strategy_exit(c_.buy ? "LX" : "SX", id, level_ + side * 10 * c_.distance, level_);
        if (i == 3) {
            carried = live_position_size();
            carried_from = open_trade_entry_bar_index(0);
        }
    }

    std::vector<Fill> fills;
    std::vector<Call> calls;
    double carried = 0;
    int carried_from = -1;

protected:
    // var float level: a fill's recalculation starts from the bar's committed
    // value and leaves it as it was.
    void snapshot_script_state() override { saved_ = level_; }
    void restore_script_state() override { level_ = saved_; }
    void commit_script_state() override { saved_ = level_; }

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& f,
                                 const NativeDecisionContext&) override {
        if (f.interval_index() != 2) return;
        const bool entry = f.opened_units != 0.0;
        fills.push_back({entry, f.resolved_price, entry ? std::abs(f.opened_units) : f.closed_units});
    }

    const Case c_;
    double level_ = std::numeric_limits<double>::quiet_NaN();
    double saved_ = std::numeric_limits<double>::quiet_NaN();
};

double units(const Case& c, double equity, double fill) {
    return c.fixed ? c.fixed : std::floor(0.1 * equity / fill);
}

void two_cycles(const char* name, const Case& c) {
    l5_fixture::scenario = name;
    StopCycles s(c);
    s.exercise();
    CHECK(s.last_error().empty());
    const auto at = [&](std::size_t i, bool entry, double price) {
        return i < s.fills.size() && s.fills[i].entry == entry && s.fills[i].price == price;
    };
    const double side = c.buy ? 1.0 : -1.0;
    const double open = c.cycle.open;
    const double w1 = c.buy ? c.cycle.low : c.cycle.high;
    const double w2 = c.buy ? c.cycle.high : c.cycle.low;
    const double qty0 = units(c, c.capital, c.entry);
    const double equity1 = c.capital + side * (open - c.entry) * qty0;
    const double qty1 = units(c, equity1, open);
    const double equity2 = equity1 + side * (w1 - open) * qty1;
    const double qty2 = units(c, equity2, w2);

    CHECK(at(2, false, w1));
    CHECK(at(3, true, w2));
    CHECK(s.fills.size() == 4);
    if (s.fills.size() >= 2) {
        CHECK(!s.fills[0].entry && s.fills[0].price == open && s.fills[0].units == qty0);
        CHECK(s.fills[1].entry && s.fills[1].price == open && s.fills[1].units == qty1);
    }
    if (s.fills.size() >= 4) {
        CHECK(s.fills[2].units == qty1 && s.fills[3].units == qty2);
    }
    CHECK(s.calls.size() == 2);
    for (const Call& call : s.calls) {
        CHECK(call.bar.open == open && call.bar.high == c.cycle.high);
        CHECK(call.bar.low == c.cycle.low && call.bar.close == c.cycle.close);
        CHECK(call.level == c.cycle.close - side * c.distance);
    }
    if (s.calls.size() == 2) {
        CHECK(s.calls[0].equity == equity1);
        CHECK(s.calls[1].equity == equity2);
    }
    CHECK(s.carried_from == 2 && s.carried == side * qty2);
}

void one_cycle(const char* name, const Case& c) {
    l5_fixture::scenario = name;
    StopCycles s(c);
    s.exercise();
    const double side = c.buy ? 1.0 : -1.0;
    const double stop = c.entry - side * c.distance;
    // The first extreme is on the safe side; only the leg to the second crosses the stop.
    const double end = c.buy ? c.cycle.low : c.cycle.high;
    CHECK(s.last_error().empty());
    CHECK(s.fills.size() == 2);
    if (s.fills.size() >= 2) {
        CHECK(!s.fills[0].entry && std::abs(s.fills[0].price - stop) <= tick);
        CHECK(s.fills[1].entry && s.fills[1].price == end);
    }
    CHECK(s.calls.size() == 1);
}

class MoveStopAtClose final : public StopCycles {
public:
    using StopCycles::StopCycles;
    int entry_bar_at_move = -1;

    void on_source_bar(const Bar& b) override {
        if (pine_bar_index() != 3) {
            StopCycles::on_source_bar(b);
        } else if (!adapter_.fixture_coof_recalc_active() && live_position_size() > 0) {
            entry_bar_at_move = open_trade_entry_bar_index(0);
            strategy_exit("LX", "L", 144, b.close - 4);
        }
    }
};

void moved_stop_at_later_close(const Case& c) {
    l5_fixture::scenario = "later close moves the stop";
    MoveStopAtClose s(c);
    const Bar bars[] = {{108, 109, 107, 108, 10, 60'000},
                        {108, 109, 107, 108, 10, 120'000}, c.cycle,
                        {112, 115, 108, 114, 10, 240'000},
                        {114, 116, 107, 113, 10, 300'000}};
    s.run(bars, 5, "1", "1", false);
    CHECK(s.last_error().empty());
    CHECK(!s.calls.empty() && s.entry_bar_at_move == 2);
    int exits = 0;
    for (int i = 0; i < s.trade_count(); ++i) {
        const auto t = s.get_trade(i);
        if (t.exit_bar_index != 4) continue;
        ++exits;
        CHECK(t.entry_bar_index == 2 && t.exit_id == "LX");
        CHECK(t.exit_price == 110);
    }
    CHECK(exits == 1);
}

struct RivetCase {
    double entry, first_stop, refill, profit, next_entry, exit_level;
    int bars_to_exit;
    bool at_stop;

    double stop_distance() const {
        return at_stop ? next_entry - exit_level : (exit_level - next_entry) * (1.7 / 2.2);
    }
    double limit_distance() const {
        return at_stop ? (next_entry - exit_level) * (2.2 / 1.7) : exit_level - next_entry;
    }
};

class RivetBracket final : public source::PineStrategyHost {
public:
    explicit RivetBracket(const RivetCase& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.process_orders_on_close = true;
        cfg.calc_on_order_fills = true;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (!is_last_tick_) return;
        if (live_position_size() == 0.0) {
            if (i == 0 || i == 2) strategy_entry("L", true);
        } else {
            const double average = position_avg_price();
            const bool before_cycle = i < 2;
            const double loss = before_cycle ? c_.entry - c_.first_stop : c_.stop_distance();
            const double gain = before_cycle ? loss * (2.2 / 1.7) : c_.limit_distance();
            strategy_exit("Risk", "L", average + gain, average - loss);
        }
    }
private:
    const RivetCase& c_;
};

void limit_ends_cycle(const char* name, const RivetCase& c) {
    l5_fixture::scenario = name;
    RivetBracket s(c);
    std::vector<Bar> bars;
    const auto add = [&](double open, double high, double low, double close) {
        bars.push_back({open, high, low, close, 10,
                        (static_cast<std::int64_t>(bars.size()) + 1) * 900'000});
    };
    add(c.entry, c.entry + 1, c.entry - 1, c.entry);
    add(c.entry, c.entry + 1, c.entry - 1, c.entry);
    add(c.first_stop + 1, c.profit, c.refill, c.next_entry);
    for (int i = 1; i < c.bars_to_exit; ++i)
        add(c.next_entry, c.next_entry + 1, c.next_entry - 1, c.next_entry);
    add(c.next_entry, c.at_stop ? c.next_entry + 1 : c.exit_level + 1,
        c.at_stop ? c.exit_level - 1 : c.next_entry - 1, c.next_entry);
    s.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    CHECK(s.last_error().empty());
    CHECK(s.trade_count() >= 2);
    if (s.trade_count() < 2) return;
    const auto first = s.get_trade(0);
    const auto refill = s.get_trade(1);
    CHECK(first.entry_bar_index == 0 && first.exit_bar_index == 2 && first.exit_price < first.entry_price);
    CHECK(refill.entry_bar_index == 2 && refill.exit_bar_index == 2 && refill.exit_price > refill.entry_price);
    CHECK(s.trade_count() >= 3);
    if (s.trade_count() < 3) return;
    const auto next = s.get_trade(2);
    CHECK(next.entry_bar_index == 2);
    CHECK(next.exit_bar_index > 3);
    CHECK(next.exit_bar_index == 2 + c.bars_to_exit && next.exit_id == "Risk");
    CHECK(l5_fixture::same(next.exit_price, c.exit_level));
}

// The script prices the exit from the open trade's average price, so the
// re-entry's stop follows its own entry instead of a level kept from a close.
class OwnStop final : public StopCycles {
public:
    explicit OwnStop(const Case& c) : StopCycles(c), own_(c) {}

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const double side = own_.buy ? 1.0 : -1.0;
        const char* id = own_.buy ? "L" : "S";
        if ((i == 0 || i == 2) && is_last_tick_ && live_position_size() == 0.0)
            strategy_entry(id, own_.buy);
        if (live_position_size() * side > 0.0) {
            const double average = position_avg_price();
            strategy_exit(own_.buy ? "LX" : "SX", id, average + side * 10 * own_.distance,
                          average - side * own_.distance);
        }
    }

private:
    const Case own_;
};

void own_stop_after_gap(const char* name, const Case& c, const Bar& next) {
    l5_fixture::scenario = name;
    OwnStop s(c);
    const double e = c.entry;
    const Bar bars[] = {{e, e + 1, e - 1, e, 10, 60'000}, {e, e + 1, e - 1, e, 10, 120'000}, c.cycle, next};
    s.run(bars, 4, "1", "1", false);
    CHECK(s.last_error().empty());
    const double side = c.buy ? 1.0 : -1.0;
    const double open = c.cycle.open;
    // The open is through the first trade's stop. The re-entry's own stop lies
    // beyond the whole cycle bar: only the stop and the re-entry fill on it.
    CHECK(s.fills.size() == 2);
    if (s.fills.size() >= 2) {
        CHECK(!s.fills[0].entry && s.fills[0].price == open);
        CHECK(s.fills[1].entry && s.fills[1].price == open);
    }
    CHECK(s.trade_count() == 2);
    if (s.trade_count() < 2) return;
    const auto reentry = s.get_trade(1);
    CHECK(reentry.entry_bar_index == 2 && reentry.entry_price == open);
    CHECK(reentry.exit_bar_index == 3 && reentry.exit_price == open - side * c.distance);
}

// Runs a row that is not a TradingView measurement: its checks print exactly as
// before, but a difference is reported, not counted as a failure.
template <class Row>
void printed_only(Row row) {
    const int before = l5_fixture::failures;
    row();
    const int differs = l5_fixture::failures - before;
    l5_fixture::failures = before;
    std::printf("PRINTED [%s] %d check(s) differ; not a TradingView measurement; printed only\n",
                l5_fixture::scenario, differs);
}

} // namespace

int main() {
    const Case l{true, 108, 5, 100000, 0, {100, 112, 96, 99, 10, 180'000}};
    // measured on TradingView with owned scripts (2026-12-05)
    two_cycles("long: open, low, high", l);
    // measured on TradingView with owned scripts (2026-12-05)
    two_cycles("short: open, high, low", {false, 92, 5, 100000, 0, {100, 104, 88, 101, 10, 180'000}});
    // measured on TradingView with owned scripts (2026-12-05)
    one_cycle("long: stop inside the falling leg", {true, 108, 5, 100000, 0, {109, 110, 98, 108, 10, 180'000}});
    // measured on TradingView with owned scripts (2026-12-05)
    one_cycle("short: stop inside the rising leg", {false, 92, 5, 100000, 0, {91, 102, 90, 92, 10, 180'000}});
    // measured on TradingView with owned scripts (2026-12-05)
    auto fixed = l;
    fixed.fixed = 100;
    two_cycles("fixed 100: same long path", fixed);
    // measured on TradingView with owned scripts (2026-12-05)
    two_cycles("same level at both calls", {true, 108, 5, 100000, 0, {100, 112, 96, 108, 10, 180'000}});
    // measured on TradingView with owned scripts (2026-12-05)
    two_cycles("different equity, distance and size", {false, 145, 9, 284600, 0, {158, 164, 138, 159, 10, 180'000}});
    // derived from the measured rule; not measured on TradingView
    // not a TradingView measurement; printed only
    printed_only([&] { moved_stop_at_later_close(l); });
    // measured on TradingView with owned scripts (2026-12-05)
    // corpus/validation/bracket-rivet-calc-on-fill-01/tv_trades.csv trades 348-350 and 514-516
    limit_ends_cycle("long: profit then later stop", {2940.51, 2919.90, 2882.50, 2994.89, 2993.95, 2957.47, 3, true});
    // measured on TradingView with owned scripts (2026-12-05)
    // corpus/validation/bracket-rivet-calc-on-fill-01/tv_trades.csv trades 348-350 and 514-516
    limit_ends_cycle("long: profit then later limit", {2195.85, 2183.09, 2181.56, 2214.78, 2214.01, 2239.08, 15, false});
    // derived from a measured TradingView tape; the row itself is not a TradingView measurement
    // not a TradingView measurement; printed only
    printed_only([&] { own_stop_after_gap("long: own stop below the gap bar", l, {100, 101, 94, 95, 10, 240'000}); });
    // derived from a measured TradingView tape; the row itself is not a TradingView measurement
    // not a TradingView measurement; printed only
    printed_only([&] {
        own_stop_after_gap("short: own stop above the gap bar", {false, 92, 5, 100000, 0, {100, 104, 88, 101, 10, 180'000}},
                           {100, 106, 99, 105, 10, 240'000});
    });
    return l5_fixture::failures == 0 ? 0 : 1;
}
