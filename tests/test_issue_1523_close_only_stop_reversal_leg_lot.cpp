/*
 * test_issue_1523_close_only_stop_reversal_leg_lot.cpp
 *
 * A held trade carries its own strategy.exit stop leg on the whole trade. On
 * one bar the script first calls a stop strategy.entry on the other side,
 * then that exit, both at one level, and a later bar reaches the level inside
 * its path. The reversing entry has no quantity, so it takes the default size
 * of 150% of equity; with margin 100 on both sides and no commission its
 * opening costs more than the equity, so the entry only closes.
 *
 * Measured on TradingView with owned scripts (2026-12-09), #1523: the held
 * trade's exit goes to the reversing entry in one row, the entry opens no
 * lot, and the exit's stop opens a separate lot of the new side at that
 * level, under the exit's loss comment. From a held short it does what it
 * does from a held long, mirrored.
 *
 * The rows come from the test of the #1485 work, its close-only rows with the
 * exit for the whole trade, where the short-to-long twins were left out. Here
 * both directions run:
 *   - held 1, close-only turn, the exit for the whole trade;
 *   - held 3, close-only turn, the exit for the whole trade.
 * Both directions check the exit's lot at the held size, as measured on
 * TradingView with owned scripts (2026-12-09) for each side.
 *
 * All bars are invented and each expected value is derived by hand. Point
 * value 1, tick 1, quantity step 1.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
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
constexpr int kTieBar = 2;  // the bar that reaches both stops
int failures = 0;

struct Shape {
    std::string name;
    bool held_long = true;
    double held_qty = 1.0;
    double turn_stop = kNaN;
    double leg_limit = kNaN;
    double leg_stop = kNaN;
    std::vector<Bar> bars;
    double leg_lot = 1.0;  // the size of the exit's lot; NaN: any size
};

Bar mk_bar(std::int64_t ts, double o, double h, double l, double c) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = 1.0; b.timestamp = ts;
    return b;
}

// The signal of a lot or an exit: the order's comment, else its id.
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

class CreditScript final : public source::PineStrategyHost {
public:
    explicit CreditScript(const Shape& shape) : shape_(shape) {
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

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry(kHeldId, shape_.held_long, kNaN, kNaN, shape_.held_qty);
        } else if (index == 1) {
            // The reversing stop entry first, with no quantity (the default
            // size, which only closes), then the held trade's exit on the
            // whole trade (no quantity) with its loss comment.
            strategy_entry(kTurnId, !shape_.held_long, kNaN, shape_.turn_stop, kNaN);
            strategy_exit_with_leg_comments(
                kLegId, kHeldId, shape_.leg_limit, shape_.leg_stop, kNaN, kNaN, kNaN, 100.0,
                {}, kNaN, {}, kNaN, kNaN, std::nullopt, std::string{kLossComment});
        }
        if (index == kTieBar + 1) {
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

// A lot of the new side with this signal, opened at this bar and price, of
// this size (NaN: any size), closed since or still open after the turn.
bool new_side_lot(const CreditScript& script, const std::string& lot_signal, int bar,
                  double price, bool new_long, double size) {
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (signal(trade.entry_id, trade.entry_comment) == lot_signal
            && trade.entry_bar_index == bar && trade.entry_price == price
            && trade.is_long == new_long && (std::isnan(size) || std::fabs(trade.qty) == size)) {
            return true;
        }
    }
    for (const auto& lot : script.open_after_turn) {
        if (lot.signal == lot_signal && lot.bar == bar && lot.price == price
            && lot.is_long == new_long && (std::isnan(size) || lot.size == size)) {
            return true;
        }
    }
    return false;
}

void run_row(const Shape& shape) {
    CreditScript script(shape);
    script.run(shape.bars.data(), static_cast<int>(shape.bars.size()));

    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    expect(script.last_error().empty(), "run error: " + script.last_error());
    // The held trade's row that the turn's bar closes: exactly one.
    int held_index = -1;
    int held_rows = 0;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (trade.entry_id == kHeldId && trade.exit_bar_index == kTieBar) {
            ++held_rows;
            held_index = i;
        }
    }
    expect(held_rows == 1, "held rows at the turn: " + std::to_string(held_rows));
    if (held_index >= 0) {
        const Trade held = script.get_trade(held_index);
        const bool new_long = !shape.held_long;
        const double price = shape.turn_stop;
        expect(held.is_long == shape.held_long, "held side");
        expect(std::fabs(held.qty) == shape.held_qty, "held size");
        expect(held.exit_price == price, "held exit price");
        const bool to_leg = held.exit_from_bracket && held.exit_id == kLegId;
        const bool to_turn = !held.exit_from_bracket && held.exit_id == kTurnId
            && signal(held.exit_id, held.exit_comment) == kTurnId;
        const bool turn_any = new_side_lot(script, kTurnId, kTieBar, price, new_long, kNaN);
        const bool leg_any = new_side_lot(script, kLossComment, kTieBar, price, new_long, kNaN);
        const bool leg_lot =
            new_side_lot(script, kLossComment, kTieBar, price, new_long, shape.leg_lot);
        const std::string credit = std::string("exit id '") + held.exit_id + "', from bracket "
            + (held.exit_from_bracket ? "true" : "false") + ", entry lot "
            + (turn_any ? "yes" : "no") + ", leg lot "
            + (leg_any ? (leg_lot ? "yes" : "wrong size") : "no");
        expect(to_leg || (to_turn && (turn_any || leg_any)), "third order: " + credit);
        expect(to_turn && leg_lot && !turn_any,
               "expected the reversal and the leg's lot only: " + credit);
    }
    if (why.empty()) {
        std::printf("PASS %s\n", shape.name.c_str());
    } else {
        std::printf("FAIL %s: %s\n", shape.name.c_str(), why.c_str());
        ++failures;
    }
}

// The turn at one level reached inside the event bar: 70 from a held long
// (the bar trades down to its low), 130 from a held short (up to its high).
Shape turn_shape(bool held_long) {
    Shape s;
    s.held_long = held_long;
    s.turn_stop = held_long ? 70.0 : 130.0;
    s.leg_stop = s.turn_stop;
    s.leg_limit = held_long ? 120.0 : 60.0;
    s.bars = held_long
        ? std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                           mk_bar(3000, 100, 100, 70, 85), mk_bar(4000, 85, 86, 84, 85)}
        : std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                           mk_bar(3000, 100, 130, 99, 115), mk_bar(4000, 115, 116, 114, 115)};
    return s;
}

// A held trade of 3.
Shape held_three(bool held_long) {
    Shape s = turn_shape(held_long);
    s.held_qty = 3.0;
    return s;
}

std::vector<Shape> rows() {
    std::vector<Shape> out;
    for (const bool held_long : {true, false}) {
        const char* dir = held_long ? "long_to_short" : "short_to_long";
        const auto named = [&](Shape s, const char* stem) {
            s.name = std::string(stem) + dir;
            return s;
        };
        {
            // Held 1, close-only turn, the exit for the whole trade: the
            // exit's lot is 1 from either side. Measured on TradingView with
            // owned scripts (2026-12-09).
            Shape s = turn_shape(held_long);
            s.leg_lot = 1.0;
            out.push_back(named(s, "close_only_leg_lot_"));
        }
        {
            // Held 3, close-only turn, the exit for the whole trade: the
            // exit's lot is 3 from either side. Measured on TradingView with
            // owned scripts (2026-12-09).
            Shape s = held_three(held_long);
            s.leg_lot = 3.0;
            out.push_back(named(s, "held3_close_only_"));
        }
    }
    return out;
}

}  // namespace

int main() {
    std::printf("=== test_issue_1523_close_only_stop_reversal_leg_lot ===\n");
    for (const Shape& shape : rows()) run_row(shape);
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
