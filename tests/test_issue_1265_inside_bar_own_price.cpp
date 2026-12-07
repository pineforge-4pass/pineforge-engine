#include "l4a_native_route_guard.hpp"

#include <cstdint>
#include <cstdio>
#include <limits>

// Issue #1265. With the bar magnifier on the chart's own bars there is no finer
// feed: the engine walks a synthesized path of four samples per bar (O, the
// extreme nearer the open, the other extreme, C), each one a one-price point.
// A stop or limit priced strictly inside the bar that a later sample crosses
// fills at its own price, not at that sample's price, on both sides. One priced
// at the bar's exact high or low fills there, and one the bar opens past fills
// at the open. The script, the bars and the run call are built the way
// tests/test_intraday_loss_synth_fill_point.cpp builds them (its Strategy
// constructor, its on_native_applied_event record, its trade-list read and its
// run call), without the loss cap. Every price below is on the tick of 1.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60000;
constexpr std::int64_t start = 1704067200000LL;  // a 00:00 UTC open
constexpr double unset = std::numeric_limits<double>::quiet_NaN();

// What the first bar's calculation places:
//   EntryStop, EntryLimit: strategy.entry with that price, from flat.
//   OrderLimit: strategy.order with a limit, from flat.
//   ExitLimitHeld: a market strategy.entry the other way, which fills at the
//     first bar's close (process_orders_on_close), and a strategy.exit limit
//     that rests from the next bar on.
//   ExitLimitFillBar: a strategy.entry stop the other way at entry_stop, and a
//     strategy.exit limit, live once that entry fills inside the fill bar.
enum class Kind { EntryStop, EntryLimit, OrderLimit, ExitLimitHeld, ExitLimitFillBar };

struct Row {
    const char* name;
    Kind kind;
    bool buy;         // the side of the order under test
    double level;     // its price
    Bar fill_bar;     // the second bar, whose path reaches it
    double expected;  // its fill price on that bar
    double entry_stop = unset;  // ExitLimitFillBar only
};

class Strategy final : public source::PineStrategyHost {
public:
    explicit Strategy(const Row& row) : row_(row) {
        source::PineStrategyConfig config;
        config.pyramiding = 1;
        config.calc_on_order_fills = false;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_path_order(0);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        switch (row_.kind) {
        case Kind::EntryStop:
            strategy_entry("e", row_.buy, unset, row_.level, 1.0);
            break;
        case Kind::EntryLimit:
            strategy_entry("e", row_.buy, row_.level, unset, 1.0);
            break;
        case Kind::OrderLimit:
            strategy_order("o", row_.buy, 1.0, row_.level);
            break;
        case Kind::ExitLimitHeld:
            strategy_entry("e", !row_.buy, unset, unset, 1.0);
            strategy_exit("x", "e", row_.level, unset);
            break;
        case Kind::ExitLimitFillBar:
            strategy_entry("e", !row_.buy, unset, row_.entry_stop, 1.0);
            strategy_exit("x", "e", row_.level, unset);
            break;
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext& context) override {
        if (event.opened_units != 0) {
            ++entries;
            entry_bar = context.coordinate.interval_index;
            entry_price = event.resolved_price;
        }
    }

    int entries = 0, entry_bar = -1;
    double entry_price = unset;

private:
    const Row& row_;
};

bool equal(const Row& row, const char* field, double actual, double expected, int line) {
    if (actual == expected) return true;
    std::fprintf(stderr, "%s FAIL %s:%d: %s expected %g, got %g\n",
                 row.name, __FILE__, line, field, expected, actual);
    return false;
}

bool check_row(const Row& row) {
    Strategy strategy(row);
    // The first bar closes at 500, where every fill bar but the two gap bars
    // opens: no priced order of a row is reached at that close (only the
    // market entry of an ExitLimitHeld row fills there). The last bar is quiet.
    const double c = row.fill_bar.close;
    const Bar bars[] = {{500, 502, 497, 500, 1, start}, row.fill_bar,
                        {c, c + 1, c - 1, c, 1, start + 2 * minute}};
    strategy.run(bars, 3, "1", "1", true, 4, MagnifierDistribution::ENDPOINTS);
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected status 0 and empty error, got %d (%s)\n",
                     row.name, strategy.last_run_status(), strategy.last_error().c_str());
        return false;
    }

#define CHECK_EQ(actual, expected) equal(row, #actual, (actual), (expected), __LINE__)
    if (row.kind != Kind::ExitLimitHeld && row.kind != Kind::ExitLimitFillBar) {
        return CHECK_EQ(strategy.entries, 1) && CHECK_EQ(strategy.entry_bar, 1)
            && CHECK_EQ(strategy.entry_price, row.expected);
    }

    int closes = 0, entry_bar = -1, exit_bar = -1;
    double entry_price = unset, exit_price = unset;
    for (int i = 0; i < strategy.trade_count(); ++i) {
        const auto& trade = strategy.get_trade(i);
        if (trade.open_at_end) continue;
        ++closes;
        entry_bar = trade.entry_bar_index;
        entry_price = trade.entry_price;
        exit_bar = trade.exit_bar_index;
        exit_price = trade.exit_price;
    }
    if (!CHECK_EQ(closes, 1)) {
        std::fprintf(stderr, "%s exit NOT COMPARED: expected 1 closed trade, got %d\n",
                     row.name, closes);
        return false;
    }
    if (row.kind == Kind::ExitLimitFillBar
        && (!CHECK_EQ(entry_bar, 1) || !CHECK_EQ(entry_price, row.entry_stop))) {
        std::fprintf(stderr, "%s exit NOT COMPARED: expected the entry on the fill bar at %g, "
                     "got bar %d at %g\n", row.name, row.entry_stop, entry_bar, entry_price);
        return false;
    }
    const bool bar_ok = CHECK_EQ(exit_bar, 1);
    const bool price_ok = CHECK_EQ(exit_price, row.expected);
#undef CHECK_EQ
    return bar_ok && price_ok;
}
} // namespace

int main() {
    // rise walks O 500, L 496, H 520, C 510: its low is nearer the open.
    // fall walks O 500, H 504, L 480, C 490: its high is nearer the open.
    const Bar rise{500, 520, 496, 510, 1, start + minute};
    const Bar fall{500, 504, 480, 490, 1, start + minute};
    // The same walks with a close past the exit level, for the exits that go
    // live at their entry's fill on the second extreme: the close reaches them.
    const Bar rise_late{500, 520, 496, 515, 1, start + minute};
    const Bar fall_late{500, 504, 480, 485, 1, start + minute};
    // Bars that open past 512 (gap_up) and past 488 (gap_down), each still
    // holding that level strictly inside its range.
    const Bar gap_up{515, 518, 505, 510, 1, start + minute};
    const Bar gap_down{485, 495, 482, 490, 1, start + minute};
    const Row rows[] = {
        // RED at the base: each of these fills at the price of the sample that
        // crosses it (shown after "base"), not at its own level.

        // The rule #1265 states: a strategy.order sell limit at 512, crossed on
        // the rising leg by the sample at H 520 (base 520).
        {"order_limit_sell_inside", Kind::OrderLimit, false, 512, rise, 512},
        // The rule #1265 states: a strategy.order buy limit at 488, crossed on
        // the falling leg by the sample at L 480 (base 480).
        {"order_limit_buy_inside", Kind::OrderLimit, true, 488, fall, 488},
        // The rule #1265 states: a long's strategy.exit limit at 512, resting
        // from the first bar, crossed by the sample at H 520 (base 520).
        {"exit_limit_sell_held_inside", Kind::ExitLimitHeld, false, 512, rise, 512},
        // The rule #1265 states: a short's strategy.exit limit at 488, resting
        // from the first bar, crossed by the sample at L 480 (base 480).
        {"exit_limit_buy_held_inside", Kind::ExitLimitHeld, true, 488, fall, 488},
        // The rule #1265 states: a long entered by a stop at 505 at the sample
        // H 520; its exit limit at 512 goes live there and is reached by the
        // sample at C 515 (base 515).
        {"exit_limit_sell_fill_bar", Kind::ExitLimitFillBar, false, 512, rise_late, 512, 505},
        // The rule #1265 states: a short entered by a stop at 495 at the sample
        // L 480; its exit limit at 488 goes live there and is reached by the
        // sample at C 485 (base 485).
        {"exit_limit_buy_fill_bar", Kind::ExitLimitFillBar, true, 488, fall_late, 488, 495},

        // GUARD rows: these pass at the base and with the change.

        // Measured on TradingView with owned scripts (#1265): a long stop entry
        // inside the bar fills at its own price.
        {"entry_stop_buy_inside", Kind::EntryStop, true, 512, rise, 512},
        // The rule #1265 states: the same on the sell side.
        {"entry_stop_sell_inside", Kind::EntryStop, false, 488, fall, 488},
        // Measured on TradingView with owned scripts (#1265): a short limit entry
        // inside the bar fills at its own price.
        {"entry_limit_sell_inside", Kind::EntryLimit, false, 512, rise, 512},
        // The rule #1265 states: the same for a buy limit on the falling leg.
        {"entry_limit_buy_inside", Kind::EntryLimit, true, 488, fall, 488},

        // The rule #1265 states: an order priced at the bar's exact high or low
        // is not affected and fills there.
        {"entry_stop_buy_at_high", Kind::EntryStop, true, 520, rise, 520},
        {"entry_stop_sell_at_low", Kind::EntryStop, false, 480, fall, 480},
        {"entry_limit_sell_at_high", Kind::EntryLimit, false, 520, rise, 520},
        {"entry_limit_buy_at_low", Kind::EntryLimit, true, 480, fall, 480},
        {"order_limit_sell_at_high", Kind::OrderLimit, false, 520, rise, 520},
        {"order_limit_buy_at_low", Kind::OrderLimit, true, 480, fall, 480},
        {"exit_limit_sell_held_at_high", Kind::ExitLimitHeld, false, 520, rise, 520},
        {"exit_limit_buy_held_at_low", Kind::ExitLimitHeld, true, 480, fall, 480},

        // The open gap, which the rule #1265 states leaves as it is: a bar that
        // opens past the level fills the order at that open.
        {"entry_stop_buy_open_past", Kind::EntryStop, true, 512, gap_up, 515},
        {"entry_limit_sell_open_past", Kind::EntryLimit, false, 512, gap_up, 515},
        {"order_limit_sell_open_past", Kind::OrderLimit, false, 512, gap_up, 515},
        {"order_limit_buy_open_past", Kind::OrderLimit, true, 488, gap_down, 485},
        {"exit_limit_sell_held_open_past", Kind::ExitLimitHeld, false, 512, gap_up, 515},
        {"exit_limit_buy_held_open_past", Kind::ExitLimitHeld, true, 488, gap_down, 485},
    };
    int failures = 0;
    for (const auto& row : rows) {
        const bool ok = check_row(row);
        std::fprintf(stderr, "%s %s\n", row.name, ok ? "PASS" : "FAIL");
        if (!ok) ++failures;
    }
    return failures == 0 ? 0 : 1;
}
