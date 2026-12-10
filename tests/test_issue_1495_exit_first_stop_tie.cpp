/*
 * test_issue_1495_exit_first_stop_tie.cpp
 *
 * A held trade of 1 carries its own strategy.exit stop leg on the whole
 * trade, with a loss comment. On one bar the script first calls that exit,
 * then a stop strategy.entry of 1 on the other side, both at one level, and a
 * later bar reaches the level inside its path.
 *
 * Measured on TradingView with owned scripts (2026-12-09), #1495, with the
 * exit called first: the held trade closes first, under the exit's loss
 * comment, at the level; the reversing entry then fills on the same bar at
 * the size it had when called, its own 1 plus the held 1, as one lot of 2 of
 * the new side under the entry's signal; no lot opens under the exit's loss
 * comment. (With the entry called first the same shape books two lots of the
 * new side; that order is not in this test.)
 *
 * Each row copies the strategy() call of the reading it cites: pyramiding 1,
 * fixed size 1, process_orders_on_close and calc_on_order_fills off, and the
 * initial capital set below; it passes no slippage, commission or margin.
 * The rows assert only the facts above.
 *
 * All bars are invented. Tick 1, quantity step 1, point value 1.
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
    double level = kNaN;      // the exit's stop and the entry's stop
    double leg_limit = kNaN;  // the exit's limit, never reached; NaN: none
    std::vector<Bar> bars;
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

class ExitFirstScript final : public source::PineStrategyHost {
public:
    explicit ExitFirstScript(const Shape& shape) : shape_(shape) {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_pointvalue(1.0);
        source::PineStrategyConfig config;
        config.initial_capital = 1e9;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
    }

    std::vector<OpenLot> open_after_turn;

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry(kHeldId, shape_.held_long, kNaN, kNaN, 1.0);
        } else if (index == 1) {
            // The held trade's exit first, on the whole trade (no quantity),
            // with its loss comment; then the reversing stop entry of 1.
            strategy_exit_with_leg_comments(
                kLegId, kHeldId, shape_.leg_limit, shape_.level, kNaN, kNaN, kNaN, 100.0,
                {}, kNaN, {}, kNaN, kNaN, std::nullopt, std::string{kLossComment});
            strategy_entry(kTurnId, !shape_.held_long, kNaN, shape_.level, 1.0);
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

// Whether a lot with this signal exists, closed since or still open after
// the turn, of the new side and opened on the tie bar; `sizes_ok` is false
// when one such lot has another size than `size`.
bool new_side_lot(const ExitFirstScript& script, const std::string& lot_signal, bool new_long,
                  double size, bool& sizes_ok) {
    bool found = false;
    sizes_ok = true;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (signal(trade.entry_id, trade.entry_comment) == lot_signal
            && trade.entry_bar_index == kTieBar && trade.is_long == new_long) {
            found = true;
            sizes_ok = sizes_ok && std::fabs(trade.qty) == size;
        }
    }
    for (const auto& lot : script.open_after_turn) {
        if (lot.signal == lot_signal && lot.bar == kTieBar && lot.is_long == new_long) {
            found = true;
            sizes_ok = sizes_ok && lot.size == size;
        }
    }
    return found;
}

// Any lot with this signal, on any bar at any price, closed since or still
// open after the turn.
bool any_lot(const ExitFirstScript& script, const std::string& lot_signal) {
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (signal(trade.entry_id, trade.entry_comment) == lot_signal) return true;
    }
    for (const auto& lot : script.open_after_turn) {
        if (lot.signal == lot_signal) return true;
    }
    return false;
}

void run_row(const Shape& shape) {
    ExitFirstScript script(shape);
    script.run(shape.bars.data(), static_cast<int>(shape.bars.size()));

    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    expect(script.last_error().empty(), "run error: " + script.last_error());
    // The held trade's row that the tie bar closes: exactly one.
    int held_index = -1;
    int held_rows = 0;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (trade.entry_id == kHeldId && trade.exit_bar_index == kTieBar) {
            ++held_rows;
            held_index = i;
        }
    }
    expect(held_rows == 1, "held rows at the tie: " + std::to_string(held_rows));
    if (held_index >= 0) {
        const Trade held = script.get_trade(held_index);
        const std::string held_signal = signal(held.exit_id, held.exit_comment);
        expect(held_signal == kLossComment,
               "held trade closed under '" + held_signal + "', expected the exit's loss comment");
        expect(held.exit_price == shape.level, "held exit price");
    }
    const bool new_long = !shape.held_long;
    bool sizes_ok = true;
    const bool turn_lot = new_side_lot(script, kTurnId, new_long, 2.0, sizes_ok);
    expect(turn_lot && sizes_ok, std::string("entry lot: ")
                                     + (turn_lot ? (sizes_ok ? "one of 2" : "not one lot of 2")
                                                 : "none on the tie bar"));
    expect(!any_lot(script, kLossComment), "a lot under the exit's loss comment");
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
        // Held long, the exit with a limit as well as the stop. Measured on
        // TradingView with owned scripts (2026-12-09).
        // The level 70, reached inside the tie bar as it trades down to its
        // low; the exit also carries a limit at 120, never reached.
        Shape s;
        s.name = "exit_first_long_to_short";
        s.held_long = true;
        s.level = 70.0;
        s.leg_limit = 120.0;
        s.bars = {mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                  mk_bar(3000, 100, 100, 70, 85), mk_bar(4000, 85, 86, 84, 85)};
        out.push_back(s);
    }
    {
        // Held short, a stop-only exit. Measured on TradingView with owned
        // scripts (2026-12-09).
        // The level 130, reached inside the tie bar as it trades up to its
        // high; the exit has no limit.
        Shape s;
        s.name = "exit_first_short_to_long";
        s.held_long = false;
        s.level = 130.0;
        s.bars = {mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                  mk_bar(3000, 100, 130, 99, 115), mk_bar(4000, 115, 116, 114, 115)};
        out.push_back(s);
    }
    return out;
}

}  // namespace

int main() {
    std::printf("=== test_issue_1495_exit_first_stop_tie ===\n");
    for (const Shape& shape : rows()) run_row(shape);
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
