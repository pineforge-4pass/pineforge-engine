/*
 * test_issue_1502_stop_reversal_lot_per_leg.cpp
 *
 * A held long carries its own strategy.exit stop leg. On one bar the script
 * first calls a stop strategy.entry on the other side, then that exit, both at
 * one level, and a later bar reaches the level inside its path. The entry
 * fills first, as a reversal; an entry whose opening costs more than the
 * equity only closes. The leg's stop then fills too, as the new side's lot at
 * that price, of the full closed size, listed under the leg's id (its comment
 * when it has one, by the exit's comment rule); the entry books no lot of its
 * own. The bar magnifier does not change this: with it on, the close-only
 * turn still keeps that bar's new-side lot.
 *
 * Rows, each long to short:
 *   - f: held 3, a close-only turn, the leg without a comment, the bar
 *     magnifier on: one short of 3 under the leg's id;
 *   - k: the same with the bar magnifier off;
 *   - k: held 1, an admitted turn of 1, the leg for the whole trade: the
 *     entry's lot and the leg's lot;
 *   - k: held 1, a close-only turn: the leg's lot only;
 *   - k: held 3, a close-only turn: the leg's lot of 3.
 * The last three are one-lot shapes the existing stop reversal tests already
 * pin, re-run here; their legs carry a loss comment, as there.
 *
 * The bars and the money are invented and each expected value is derived by
 * hand. Equity 1000, point value 1, tick 1, quantity step 1, no commission,
 * margin 100 on both sides, default size 150% of equity. The held long fills
 * at 100. An entry of 1 costs 100 at the signal mark 100, under the equity,
 * so it may open. The close-only entry has no quantity: a sell stop at 70
 * sizes to floor(1500 / 70) = 21 units, 2100 at the signal mark, more than
 * the equity 1000, so it only closes. A held 3 closed at 70 leaves equity
 * 1000 - 90 = 910; the new lot of 3 at 70 needs 210.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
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
constexpr double kLevel = 70.0;     // the turn's stop and the leg's stop
constexpr double kLegLimit = 120.0;
constexpr int kTieBar = 2;          // the only bar that reaches the level
int failures = 0;

struct Shape {
    std::string name;
    double held_qty = 1.0;
    double turn_qty = kNaN;                // NaN: the default size (close-only)
    bool loss_comment = false;             // the leg's loss comment (the pinned rows)
    bool magnifier = false;
    // The new side's lots at the level on the tie bar: signal and size.
    std::vector<std::pair<std::string, double>> expected_lots;
};

Bar mk_bar(int64_t ts, double o, double h, double l, double c) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = 1.0; b.timestamp = ts;
    return b;
}

// The chart bars: the held long fills at 100 on bar 1, the turn and the leg
// are called on bar 1, bar 2 trades down to 70 inside its path.
const double kChart[4][4] = {
    {100, 100, 100, 100},
    {100, 101, 99, 100},
    {100, 100, 70, 85},
    {85, 86, 84, 85},
};

std::vector<Bar> chart_bars() {
    std::vector<Bar> bars;
    for (int i = 0; i < 4; ++i)
        bars.push_back(mk_bar(1000 * (i + 1), kChart[i][0], kChart[i][1], kChart[i][2], kChart[i][3]));
    return bars;
}

// The same chart bars as 15 one-minute bars each, for a 15-minute script with
// the bar magnifier: each chart bar's range is traded in its eighth minute.
std::vector<Bar> minute_bars() {
    constexpr int64_t kStart = 1699920000000;  // a 15-minute boundary
    std::vector<Bar> bars;
    for (int i = 0; i < 4; ++i) {
        const double o = kChart[i][0], h = kChart[i][1], l = kChart[i][2], c = kChart[i][3];
        for (int m = 0; m < 15; ++m) {
            const int64_t ts = kStart + (static_cast<int64_t>(i) * 15 + m) * 60000;
            if (m < 7) bars.push_back(mk_bar(ts, o, o, o, o));
            else if (m == 7) bars.push_back(mk_bar(ts, o, h, l, c));
            else bars.push_back(mk_bar(ts, c, c, c, c));
        }
    }
    return bars;
}

// The signal TradingView's list shows: the order's comment, else its id.
std::string signal(const std::string& id, const std::string& comment) {
    return comment.empty() ? id : comment;
}

// A fill on the tie bar. Only that bar reaches the level, so with the bar
// magnifier the price alone marks it and the bar index is not read.
bool on_tie_bar(const Shape& shape, int bar_index) {
    return shape.magnifier || bar_index == kTieBar;
}

struct OpenLot {
    std::string signal;
    int bar = -1;
    double price = kNaN;
    double size = kNaN;  // unsigned
    bool is_long = false;
};

class LegScript final : public source::PineStrategyHost {
public:
    explicit LegScript(const Shape& shape) : shape_(shape) {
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
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    std::vector<OpenLot> open_after_turn;
    double units_after_turn = kNaN;

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry(kHeldId, true, kNaN, kNaN, shape_.held_qty);
        } else if (index == 1) {
            // The reversing stop entry first, then the held long's exit.
            strategy_entry(kTurnId, false, kNaN, kLevel, shape_.turn_qty);
            if (shape_.loss_comment) {
                strategy_exit_with_leg_comments(
                    kLegId, kHeldId, kLegLimit, kLevel, kNaN, kNaN, kNaN, 100.0,
                    {}, kNaN, {}, kNaN, kNaN, std::nullopt,
                    std::string{kLossComment});
            } else {
                strategy_exit(kLegId, kHeldId, kLegLimit, kLevel);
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
    LegScript script(shape);
    const std::vector<Bar> bars = shape.magnifier ? minute_bars() : chart_bars();
    if (shape.magnifier)
        script.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    else
        script.run(bars.data(), static_cast<int>(bars.size()));

    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    expect(script.last_error().empty(), "run error: " + script.last_error());

    // The held long closes on the tie bar at the level, all of it.
    double held_closed = 0.0;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (trade.entry_id == kHeldId && trade.is_long && on_tie_bar(shape, trade.exit_bar_index)
            && trade.exit_price == kLevel) {
            held_closed += std::fabs(trade.qty);
        }
    }
    expect(held_closed == shape.held_qty,
           "held long closed at the level: " + std::to_string(held_closed));

    // The new side's lots opened on the tie bar at the level, closed since or
    // still open after it.
    std::vector<std::pair<std::string, double>> lots;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (!trade.is_long && on_tie_bar(shape, trade.entry_bar_index) && trade.entry_price == kLevel)
            lots.push_back({signal(trade.entry_id, trade.entry_comment), std::fabs(trade.qty)});
    }
    for (const auto& lot : script.open_after_turn) {
        if (!lot.is_long && on_tie_bar(shape, lot.bar) && lot.price == kLevel)
            lots.push_back({lot.signal, lot.size});
    }
    std::string seen;
    for (const auto& lot : lots)
        seen += " '" + lot.first + "' " + std::to_string(lot.second);
    if (seen.empty()) seen = " none";

    // The position turns short on the tie bar, by the sum of the new lots.
    double expected_units = 0.0;
    for (const auto& lot : shape.expected_lots) expected_units -= lot.second;
    expect(script.units_after_turn < 0.0,
           "position after the turn " + std::to_string(script.units_after_turn)
               + ", expected short; new lots:" + seen);
    expect(script.units_after_turn == expected_units,
           "position after the turn " + std::to_string(script.units_after_turn)
               + ", expected " + std::to_string(expected_units) + "; new lots:" + seen);

    // Exactly the expected lots, by signal and size, and no other.
    auto expected = shape.expected_lots;
    auto actual = lots;
    std::sort(expected.begin(), expected.end());
    std::sort(actual.begin(), actual.end());
    expect(actual == expected, "new lots:" + seen);

    // The entry books no lot of its own unless the row expects one.
    const bool turn_expected = std::any_of(shape.expected_lots.begin(), shape.expected_lots.end(),
        [](const auto& lot) { return lot.first == kTurnId; });
    const bool turn_seen = std::any_of(lots.begin(), lots.end(),
        [](const auto& lot) { return lot.first == kTurnId; });
    expect(turn_seen == turn_expected, "a lot under the entry's own id:" + seen);

    // Without an entry lot, the new side holds the full held size.
    if (!turn_expected) {
        double new_units = 0.0;
        for (const auto& lot : lots) new_units += lot.second;
        expect(new_units == shape.held_qty, "the new lots sum to " + std::to_string(new_units)
                                                + ", the held size is "
                                                + std::to_string(shape.held_qty));
    }

    if (why.empty()) {
        std::printf("PASS %s\n", shape.name.c_str());
    } else {
        std::printf("FAIL %s: %s\n", shape.name.c_str(), why.c_str());
        ++failures;
    }
}

std::vector<Shape> rows() {
    std::vector<Shape> out;
    {
        // TradingView basis: one stored stop-reversal reading (12-09), one short of the full size under the stop leg's id.
        Shape s;
        s.name = "f_close_only_magnifier_long_to_short";
        s.held_qty = 3.0;
        s.magnifier = true;
        s.expected_lots = {{kLegId, 3.0}};
        out.push_back(s);
    }
    {
        Shape s;
        s.name = "k_close_only_leg_id_long_to_short";
        s.held_qty = 3.0;
        s.expected_lots = {{kLegId, 3.0}};
        out.push_back(s);
    }
    {
        Shape s;
        s.name = "k_one_lot_admitted_turn_long_to_short";
        s.turn_qty = 1.0;
        s.loss_comment = true;
        s.expected_lots = {{kTurnId, 1.0}, {kLossComment, 1.0}};
        out.push_back(s);
    }
    {
        Shape s;
        s.name = "k_one_lot_close_only_long_to_short";
        s.loss_comment = true;
        s.expected_lots = {{kLossComment, 1.0}};
        out.push_back(s);
    }
    {
        Shape s;
        s.name = "k_held3_close_only_long_to_short";
        s.held_qty = 3.0;
        s.loss_comment = true;
        s.expected_lots = {{kLossComment, 3.0}};
        out.push_back(s);
    }
    return out;
}

}  // namespace

int main() {
    std::printf("=== test_issue_1502_stop_reversal_lot_per_leg ===\n");
    for (const Shape& shape : rows()) run_row(shape);
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
