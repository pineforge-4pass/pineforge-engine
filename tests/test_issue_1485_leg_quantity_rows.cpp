/*
 * test_issue_1485_leg_quantity_rows.cpp
 *
 * A held position carries its own strategy.exit stop legs. On one bar the
 * script first calls a stop strategy.entry on the other side, then those
 * exits, all at one level, and a later bar trades through the level inside
 * its path. The entry fills first, as a reversal, and each leg the fill
 * reaches then opens its own lot on the new side at that price.
 *
 * Rows:
 *   - q1, each long to short and short to long: pyramiding 2, two held
 *     trades of 1 ("L1", "L2"), an entry of 1, one leg on each trade with no
 *     quantity of its own. The entry closes both trades, one row each, and
 *     opens its lot of 1; each leg opens a lot of its own trade's size, 1:
 *     the position ends at 3 on the new side. TradingView, measured
 *     2026-12-09.
 *   - q2, each long to short and short to long: held 1, an entry of 1, the
 *     leg on the whole trade, margin 50 on both sides. The entry's lot and
 *     the leg's lot open as at margin 100: the position ends at 2 on the new
 *     side. TradingView, measured 2026-12-09.
 *   - q2 twin, each long to short and short to long: the same at margin 100,
 *     the guard of q2 (the shape of
 *     tests/test_issue_1502_stop_reversal_lot_per_leg.cpp:291).
 *     TradingView, measured 2026-12-09.
 *   - p2, long to short: held 3, a close-only turn, the leg's own quantity
 *     1. The entry takes the held trade's exit in one row of 3 and the leg
 *     opens its lot of 1, by the rule of CHANGELOG.md:96-97 (a leg with its
 *     own quantity opens its lot after a close-only turn too). Not measured
 *     on TradingView.
 *   - p4, long to short: held 2, a close-only turn, the leg on 50 percent of
 *     the trade and no quantity of its own. That leg opens no lot, so the
 *     entry does not move ahead of it: the leg closes its 1 as a bracket exit
 *     and the entry closes the other 1, by the rule of CHANGELOG.md:93-95 (a
 *     close-only entry moves ahead only of the stop leg at its level that
 *     opens its own lot there). Not measured on TradingView.
 *
 * The bars and the money are invented and each expected value is derived by
 * hand. Equity 1000, point value 1, tick 1, quantity step 1, no commission,
 * default size 150% of equity. The held trades fill at 100. The close-only
 * entry has no quantity: a sell stop at 70 sizes to floor(1500 / 70) = 21
 * units, 2100 at the signal mark, more than the equity 1000, so it only
 * closes.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr char kHeldId[] = "Held";
constexpr char kTurnId[] = "Turn";
constexpr char kLegId[] = "Held Exit";
constexpr char kLossComment[] = "Held Stop";
constexpr int kTieBar = 2;  // the only bar that reaches the level
int failures = 0;

// A held trade the script opens on bar 0: its entry id and size.
using HeldLot = std::pair<std::string, double>;

// A held trade's exit leg called on bar 1 after the turn.
struct Leg {
    std::string id;
    std::string from_entry;
    std::string loss_comment;
    double qty = kNaN;        // NaN: no quantity of its own
    double percent = 100.0;
};

// A row of a held trade that the tie bar closes at the level: the trade's
// entry id, the closing order's id, whether it closed as a bracket exit, and
// its size.
using HeldRow = std::tuple<std::string, std::string, bool, double>;

struct Shape {
    std::string name;
    bool held_long = true;
    int pyramiding = 0;             // 0: the config's own default
    double margin = 100.0;          // margin_long and margin_short
    std::vector<HeldLot> held;
    double turn_qty = kNaN;         // NaN: the default size (close-only)
    std::vector<Leg> legs;
    std::vector<HeldRow> expected_held_rows;
    // The new side's lots at the level on the tie bar: signal and size.
    std::vector<std::pair<std::string, double>> expected_lots;
    double expected_units = kNaN;   // the position after the tie bar
};

Bar mk_bar(int64_t ts, double o, double h, double l, double c) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = 1.0; b.timestamp = ts;
    return b;
}

// The level: 70 from a held long (the tie bar trades down to its low), 130
// from a held short (up to its high).
double level(bool held_long) {
    return held_long ? 70.0 : 130.0;
}

// The held trades fill at 100 on bar 1; the turn and the legs are called on
// bar 1; bar 2 reaches the level inside its path.
std::vector<Bar> chart_bars(bool held_long) {
    return held_long
        ? std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                           mk_bar(3000, 100, 100, 70, 85), mk_bar(4000, 85, 86, 84, 85),
                           mk_bar(5000, 85, 86, 84, 85)}
        : std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                           mk_bar(3000, 100, 130, 99, 115), mk_bar(4000, 115, 116, 114, 115),
                           mk_bar(5000, 115, 116, 114, 115)};
}

// The signal of a lot in the trade list: the order's comment, else its id.
std::string signal(const std::string& id, const std::string& comment) {
    return comment.empty() ? id : comment;
}

struct OpenLot {
    std::string signal;
    int bar = -1;
    double price = kNaN;
    double size = kNaN;  // unsigned
    bool is_long = false;
};

class LegQuantityScript final : public source::PineStrategyHost {
public:
    explicit LegQuantityScript(const Shape& shape) : shape_(shape) {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_pointvalue(1.0);
        source::PineStrategyConfig config;
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 150.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = shape.margin;
        config.margin_short = shape.margin;
        if (shape.pyramiding > 0) config.pyramiding = shape.pyramiding;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    std::vector<OpenLot> open_after_turn;
    double units_after_turn = kNaN;

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        const double at = level(shape_.held_long);
        if (index == 0) {
            for (const auto& lot : shape_.held)
                strategy_entry(lot.first, shape_.held_long, kNaN, kNaN, lot.second);
        } else if (index == 1) {
            // The reversing stop entry first, then the held trades' exits.
            strategy_entry(kTurnId, !shape_.held_long, kNaN, at, shape_.turn_qty);
            for (const auto& leg : shape_.legs) {
                strategy_exit_with_leg_comments(
                    leg.id, leg.from_entry, kNaN, at, kNaN, kNaN, kNaN, leg.percent,
                    {}, leg.qty, {}, kNaN, kNaN, std::nullopt, leg.loss_comment);
            }
        }
        if (index == kTieBar + 1) {
            units_after_turn = signed_position_size();
            const bool side_long = signed_position_size() > 0.0;
            for (int i = 0; i < 8; ++i) {
                const std::string id = open_trade_entry_id(i);
                if (id.empty()) break;
                open_after_turn.push_back({signal(id, open_trade_entry_comment(i)),
                                           open_trade_entry_bar_index(i),
                                           open_trade_entry_price(i),
                                           std::fabs(open_trade_size(i)), side_long});
            }
        }
    }

private:
    Shape shape_;
};

void run_row(const Shape& shape) {
    LegQuantityScript script(shape);
    const std::vector<Bar> bars = chart_bars(shape.held_long);
    script.run(bars.data(), static_cast<int>(bars.size()));
    const double at = level(shape.held_long);
    const bool new_long = !shape.held_long;

    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    expect(script.last_error().empty(), "run error: " + script.last_error());

    // The held trades' rows the tie bar closes at the level.
    std::vector<HeldRow> held_rows;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (trade.is_long == shape.held_long && trade.exit_bar_index == kTieBar
            && trade.exit_price == at) {
            held_rows.emplace_back(trade.entry_id, trade.exit_id, trade.exit_from_bracket,
                                   std::fabs(trade.qty));
        }
    }
    std::string held_seen;
    for (const auto& row : held_rows) {
        held_seen += " '" + std::get<0>(row) + "' by '" + std::get<1>(row) + "' bracket "
            + (std::get<2>(row) ? "true " : "false ") + std::to_string(std::get<3>(row));
    }
    if (held_seen.empty()) held_seen = " none";
    auto expected_held = shape.expected_held_rows;
    std::sort(expected_held.begin(), expected_held.end());
    std::sort(held_rows.begin(), held_rows.end());
    expect(held_rows == expected_held, "held rows at the turn:" + held_seen);

    // The new side's lots opened on the tie bar at the level, closed since or
    // still open after it.
    std::vector<std::pair<std::string, double>> lots;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (trade.is_long == new_long && trade.entry_bar_index == kTieBar
            && trade.entry_price == at)
            lots.push_back({signal(trade.entry_id, trade.entry_comment), std::fabs(trade.qty)});
    }
    for (const auto& lot : script.open_after_turn) {
        if (lot.is_long == new_long && lot.bar == kTieBar && lot.price == at)
            lots.push_back({lot.signal, lot.size});
    }
    std::string seen;
    for (const auto& lot : lots)
        seen += " '" + lot.first + "' " + std::to_string(lot.second);
    if (seen.empty()) seen = " none";
    auto expected_lots = shape.expected_lots;
    std::sort(expected_lots.begin(), expected_lots.end());
    std::sort(lots.begin(), lots.end());
    expect(lots == expected_lots, "new lots:" + seen);

    expect(script.units_after_turn == shape.expected_units,
           "position after the turn " + std::to_string(script.units_after_turn) + ", expected "
               + std::to_string(shape.expected_units) + "; new lots:" + seen);

    if (why.empty()) {
        std::printf("PASS %s\n", shape.name.c_str());
    } else {
        std::printf("FAIL %s: %s\n", shape.name.c_str(), why.c_str());
        ++failures;
    }
}

// Held 1, an admitted turn of 1, the leg on the whole trade with its loss
// comment: the entry's lot and the leg's lot, 2 on the new side.
Shape one_lot_admitted_turn(bool held_long, double margin) {
    Shape s;
    s.held_long = held_long;
    s.margin = margin;
    s.held = {{kHeldId, 1.0}};
    s.turn_qty = 1.0;
    s.legs = {Leg{kLegId, kHeldId, kLossComment}};
    s.expected_held_rows = {HeldRow{kHeldId, kTurnId, false, 1.0}};
    s.expected_lots = {{kTurnId, 1.0}, {kLossComment, 1.0}};
    s.expected_units = held_long ? -2.0 : 2.0;
    return s;
}

std::vector<Shape> rows() {
    std::vector<Shape> out;
    for (const bool held_long : {true, false}) {
        const std::string dir = held_long ? "long_to_short" : "short_to_long";
        {
            // TradingView, measured 2026-12-09.
            Shape s;
            s.name = "q1_pyramided_legs_own_trade_" + dir;
            s.held_long = held_long;
            s.pyramiding = 2;
            s.held = {{"L1", 1.0}, {"L2", 1.0}};
            s.turn_qty = 1.0;
            s.legs = {Leg{"X1", "L1", "X1 Stop"}, Leg{"X2", "L2", "X2 Stop"}};
            s.expected_held_rows = {HeldRow{"L1", kTurnId, false, 1.0},
                                    HeldRow{"L2", kTurnId, false, 1.0}};
            s.expected_lots = {{kTurnId, 1.0}, {"X1 Stop", 1.0}, {"X2 Stop", 1.0}};
            s.expected_units = held_long ? -3.0 : 3.0;
            out.push_back(s);
        }
        {
            // TradingView, measured 2026-12-09.
            Shape s = one_lot_admitted_turn(held_long, 50.0);
            s.name = "q2_margin_50_leg_lot_" + dir;
            s.pyramiding = 1;
            out.push_back(s);
        }
        {
            // TradingView, measured 2026-12-09.
            Shape s = one_lot_admitted_turn(held_long, 100.0);
            s.name = "q2_twin_margin_100_leg_lot_" + dir;
            s.pyramiding = 1;
            out.push_back(s);
        }
    }
    {
        // CHANGELOG.md:96-97: after a close-only turn the leg with its own
        // quantity opens its lot of that quantity; the entry closes all 3.
        Shape s;
        s.name = "p2_close_only_own_quantity_below_held_long_to_short";
        s.held = {{kHeldId, 3.0}};
        s.legs = {Leg{kLegId, kHeldId, kLossComment, 1.0}};
        s.expected_held_rows = {HeldRow{kHeldId, kTurnId, false, 3.0}};
        s.expected_lots = {{kLossComment, 1.0}};
        s.expected_units = -1.0;
        out.push_back(s);
    }
    {
        // CHANGELOG.md:93-95: a leg that opens no lot keeps its place ahead
        // of a close-only entry and closes its part as a bracket exit.
        Shape s;
        s.name = "p4_close_only_part_percent_leg_keeps_its_place_long_to_short";
        s.held = {{kHeldId, 2.0}};
        s.legs = {Leg{kLegId, kHeldId, kLossComment, kNaN, 50.0}};
        s.expected_held_rows = {HeldRow{kHeldId, kLegId, true, 1.0},
                                HeldRow{kHeldId, kTurnId, false, 1.0}};
        s.expected_lots = {};
        s.expected_units = 0.0;
        out.push_back(s);
    }
    return out;
}

}  // namespace

int main() {
    std::printf("=== test_issue_1485_leg_quantity_rows ===\n");
    for (const Shape& shape : rows()) run_row(shape);
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
