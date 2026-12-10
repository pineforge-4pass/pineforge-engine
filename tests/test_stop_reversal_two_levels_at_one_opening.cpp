/*
 * test_stop_reversal_two_levels_at_one_opening.cpp
 *
 * A held trade carries its own strategy.exit stop leg. On one bar the script
 * first calls a stop strategy.entry on the other side, then that exit. The
 * rows follow TradingView measurements of this case, long and short
 * mirrored, and each row sets its own pyramiding. Which order fills first
 * follows where the entry's stop stood at its sending bar's close:
 *   - Resting there, and the next bar opens past both levels, under
 *     pyramiding 1 and 0: the entry fills first, at that open, as a
 *     reversal: it closes the held trade under the entry's id and opens its
 *     own lot; the exit then fills at the same open and opens a second lot
 *     of the held size, listed under the exit's comment.
 *   - Already through there, and the next bar opens past both levels: the
 *     exit fills first and closes the held trade under its own id; the
 *     entry then trades from flat one lot of its own units plus the held
 *     size, and no second lot opens.
 *   - Already through there, and the next bar opens past the entry's level
 *     only: the entry fills first, at that open, as a reversal, and opens
 *     its own lot; the exit never fills, though the path reaches its level
 *     later.
 *   - Resting there, and the path reaches the exit's level first inside the
 *     bar, then the entry's: the exit closes the held trade under its own
 *     id; the entry then trades from flat one lot of its own units plus the
 *     held size, at its level.
 * Also asserted:
 *   - Resting, the entry's level nearer the close and reached first inside
 *     the bar: the entry fills first, as a reversal, and opens its own lot;
 *     the exit, beyond it, opens nothing.
 *   - One resting level that the path reaches inside the bar, under
 *     pyramiding 1 and 0: the entry fills first, as a reversal, and the exit
 *     opens its own lot of the new side there (the shape the stop reversal
 *     exit credit test pins at pyramiding 1).
 *   - That shape under pyramiding 0 with the new side's own exit
 *     (from_entry = the entry's id), called on bar 2 with its stop beyond
 *     the new side's entry and reached on bar 3: it closes the entry's lot
 *     only; the exit's lot keeps the exit's id and comment and stays open.
 *   - No row books a margin call, the row with large equity included.
 *
 * The bars and the money are invented and each expected value is derived by
 * hand. Equity 1000 unless a row says otherwise, point value 1, tick 1,
 * quantity step 1, no commission, margin 100 on both sides, default size
 * fixed 1. The held trade of 1 fills at 100 and the sending bar closes at
 * 100; every order here trades the default size.
 */

#include <cmath>
#include <cstdio>
#include <limits>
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
constexpr char kComment[] = "Held Exit Note";
constexpr char kTurnExitId[] = "Turn Exit";
constexpr char kTurnExitNote[] = "Turn Exit Note";
int failures = 0;

// ExitFirst: the exit closes the held trade at its level, and the entry then
// opens one lot from flat of its own units plus the held size it was placed
// against. TurnFirst: the entry closes the held trade as a reversal and opens
// its own lot; the exit opens none, at any price. TurnWithBothLots: the entry
// closes the held trade as a reversal and opens its own lot, and the exit
// opens a separate lot of the held size at the same print.
enum class Order { ExitFirst, TurnFirst, TurnWithBothLots };

struct Shape {
    std::string name;
    int pyramiding = 1;
    double capital = 1000.0;
    bool held_long = true;
    double turn_stop = kNaN;
    double leg_stop = kNaN;
    double leg_limit = kNaN;
    std::vector<Bar> bars;          // bar 2 reaches the stops
    double exit_price = kNaN;       // where bar 2 closes the held trade
    double turn_price = kNaN;       // where bar 2 opens the entry's lot
    double turn_lot = 1.0;          // the size of the entry's lot
    Order expected = Order::ExitFirst;
    double units_after = kNaN;      // the signed position on bar 3
    // Set: bar 2's script calls strategy.exit(from_entry = the entry's id)
    // with its stop here, beyond the new side's entry; bar 3 reaches it.
    double turn_exit_stop = kNaN;
};

Bar mk_bar(int64_t ts, double o, double h, double l, double c) {
    Bar b;
    b.open = o; b.high = h; b.low = l; b.close = c; b.volume = 1.0; b.timestamp = ts;
    return b;
}

// The signal TradingView's list shows: the order's comment, else its id.
std::string signal(const std::string& id, const std::string& comment) {
    return comment.empty() ? id : comment;
}

struct OpenLot {
    std::string signal;
    int bar = -1;
    double price = kNaN;
    double size = kNaN;  // unsigned
    bool is_long = false;
    std::string id;
};

class OpeningScript final : public source::PineStrategyHost {
public:
    explicit OpeningScript(const Shape& shape) : shape_(shape) {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_pointvalue(1.0);
        source::PineStrategyConfig config;
        config.initial_capital = shape.capital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = shape.pyramiding;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    std::vector<OpenLot> open_after;
    double units_after = kNaN;

    std::string exit_comment(int i) const { return closed_trade_exit_comment(i); }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry(kHeldId, shape_.held_long, kNaN, kNaN, kNaN);
        } else if (index == 1) {
            // The reversing stop entry first, then the held trade's exit.
            strategy_entry(kTurnId, !shape_.held_long, kNaN, shape_.turn_stop, kNaN);
            strategy_exit(kLegId, kHeldId, shape_.leg_limit, shape_.leg_stop, kNaN, kNaN, kNaN,
                          100.0, kComment, kNaN);
        } else if (index == 2) {
            // The new side's own exit, bound to the entry's id.
            if (std::isfinite(shape_.turn_exit_stop)) {
                strategy_exit(kTurnExitId, kTurnId, kNaN, shape_.turn_exit_stop, kNaN, kNaN, kNaN,
                              100.0, kTurnExitNote, kNaN);
            }
        } else if (index == 3) {
            units_after = signed_position_size();
            const bool side_long = units_after > 0.0;
            for (int i = 0; i < 8; ++i) {
                const std::string id = open_trade_entry_id(i);
                if (id.empty()) break;
                open_after.push_back({signal(id, open_trade_entry_comment(i)),
                                      open_trade_entry_bar_index(i), open_trade_entry_price(i),
                                      std::fabs(open_trade_size(i)), side_long, id});
            }
        }
    }

private:
    Shape shape_;
};

// A lot of the new side with this signal, opened on bar 2 at this price, of
// this size (NaN: any size), closed since or still open on bar 3.
bool new_side_lot(const OpeningScript& script, const std::string& lot_signal, double price,
                  bool new_long, double size) {
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (signal(trade.entry_id, trade.entry_comment) == lot_signal
            && trade.entry_bar_index == 2 && trade.entry_price == price
            && trade.is_long == new_long && (std::isnan(size) || std::fabs(trade.qty) == size)) {
            return true;
        }
    }
    for (const auto& lot : script.open_after) {
        if (lot.signal == lot_signal && lot.bar == 2 && lot.price == price
            && lot.is_long == new_long && (std::isnan(size) || lot.size == size)) {
            return true;
        }
    }
    return false;
}

// Any lot with this signal, on any bar at any price, closed since or still
// open on bar 3.
bool any_lot(const OpeningScript& script, const std::string& lot_signal) {
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (signal(trade.entry_id, trade.entry_comment) == lot_signal) return true;
    }
    for (const auto& lot : script.open_after) {
        if (lot.signal == lot_signal) return true;
    }
    return false;
}

int margin_call_rows(const OpeningScript& script) {
    int count = 0;
    for (int i = 0; i < script.trade_count(); ++i) {
        if (script.exit_comment(i) == std::string("Margin call")) ++count;
    }
    return count;
}

void run_row(const Shape& shape) {
    OpeningScript script(shape);
    script.run(shape.bars.data(), static_cast<int>(shape.bars.size()));

    std::string why;
    const auto expect = [&](bool ok, const std::string& what) {
        if (!ok && why.empty()) why = what;
    };
    expect(script.last_error().empty(), "run error: " + script.last_error());
    // The held trade's row that bar 2 closes: exactly one.
    int held_index = -1;
    int held_rows = 0;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (trade.entry_id == kHeldId && trade.exit_bar_index == 2) {
            ++held_rows;
            held_index = i;
        }
    }
    expect(held_rows == 1, "held rows on bar 2: " + std::to_string(held_rows));
    const bool new_long = !shape.held_long;
    if (held_index >= 0) {
        const Trade held = script.get_trade(held_index);
        expect(held.is_long == shape.held_long, "held side");
        expect(held.entry_price == 100.0, "held entry price");
        expect(std::fabs(held.qty) == 1.0, "held size");
        expect(held.exit_price == shape.exit_price,
               "held exit price " + std::to_string(held.exit_price));
        const char* closer = shape.expected == Order::ExitFirst ? kLegId : kTurnId;
        expect(held.exit_id == closer, "held trade closed by '" + held.exit_id + "', expected '"
                                           + closer + "'");
    }
    expect(new_side_lot(script, kTurnId, shape.turn_price, new_long, shape.turn_lot),
           "no lot of " + std::to_string(shape.turn_lot) + " under the entry's id");
    if (shape.expected == Order::TurnWithBothLots) {
        expect(new_side_lot(script, kComment, shape.turn_price, new_long, 1.0),
               "no lot of 1 under the exit's comment");
    } else {
        expect(!any_lot(script, kComment), "a lot under the exit's comment");
    }
    expect(margin_call_rows(script) == 0, "a margin call");
    if (std::isfinite(shape.turn_exit_stop)) {
        // The entry's own exit closes the entry's lot alone, on bar 3 at its
        // stop; the exit's lot keeps the exit's id and comment and stays open.
        int turn_exit_rows = 0;
        bool turn_lot_closed = false;
        for (int i = 0; i < script.trade_count(); ++i) {
            const Trade trade = script.get_trade(i);
            if (trade.exit_id != kTurnExitId) continue;
            ++turn_exit_rows;
            turn_lot_closed = trade.entry_id == kTurnId && trade.exit_bar_index == 3
                && trade.exit_price == shape.turn_exit_stop && std::fabs(trade.qty) == 1.0;
        }
        expect(turn_exit_rows == 1 && turn_lot_closed,
               "the entry's own exit did not close the entry's lot alone");
        bool leg_lot_open = false;
        for (const auto& lot : script.open_after) {
            if (lot.id == kLegId && lot.signal == kComment && lot.size == 1.0) leg_lot_open = true;
        }
        expect(leg_lot_open, "the exit's lot is not open on bar 3 under the exit's id and comment");
    }
    expect(script.units_after == shape.units_after,
           "position on bar 3: " + std::to_string(script.units_after));
    if (why.empty()) {
        std::printf("PASS %s\n", shape.name.c_str());
    } else {
        std::printf("FAIL %s: %s\n", shape.name.c_str(), why.c_str());
        ++failures;
    }
}

// The held trade's bars before bar 2: its entry is called on bar 0 and fills
// at bar 1's open; bar 1 calls the entry and the exit and closes at 100.
std::vector<Bar> lead_bars() {
    return {mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100)};
}

Shape with_bars(Shape s, const Bar& event, const Bar& after) {
    s.bars = lead_bars();
    s.bars.push_back(event);
    s.bars.push_back(after);
    return s;
}

// The same shape under another name, pyramiding setting and equity.
Shape with_setting(Shape s, const std::string& name, int pyramiding, double capital) {
    s.name = name;
    s.pyramiding = pyramiding;
    s.capital = capital;
    return s;
}

std::vector<Shape> rows() {
    std::vector<Shape> out;
    {
        // Both stops rest below the sending close; the bar opens past both:
        // the reversal fills first, then the exit opens its own lot. Measured
        // under pyramiding 1 and 0; the large equity copy books no margin call.
        Shape s;
        s.name = "long_resting_stops_open_past_both_pyramiding_1";
        s.held_long = true;
        s.turn_stop = 90.0;
        s.leg_stop = 95.0;
        s.exit_price = 85.0;
        s.turn_price = 85.0;
        s.expected = Order::TurnWithBothLots;
        s.units_after = -2.0;
        s = with_bars(s, mk_bar(3000, 85, 86, 84, 85), mk_bar(4000, 85, 86, 84, 85));
        out.push_back(s);
        out.push_back(
            with_setting(s, "long_resting_stops_open_past_both_pyramiding_0", 0, 1000.0));
        out.push_back(
            with_setting(s, "long_resting_stops_open_past_both_large_equity", 1, 100000.0));
    }
    {
        // The mirror from a held short: both stops rest above the sending close.
        Shape s;
        s.name = "short_resting_stops_open_past_both_pyramiding_1";
        s.held_long = false;
        s.turn_stop = 110.0;
        s.leg_stop = 105.0;
        s.exit_price = 115.0;
        s.turn_price = 115.0;
        s.expected = Order::TurnWithBothLots;
        s.units_after = 2.0;
        s = with_bars(s, mk_bar(3000, 115, 116, 114, 115), mk_bar(4000, 115, 116, 114, 115));
        out.push_back(s);
        out.push_back(
            with_setting(s, "short_resting_stops_open_past_both_pyramiding_0", 0, 1000.0));
    }
    {
        // Both stops already through at the sending close (sell stops above
        // it); the bar opens past both: the exit fills first, then the entry
        // opens one lot of 2 from flat at the same open, and no second lot.
        Shape s;
        s.name = "long_through_stops_open_past_both";
        s.held_long = true;
        s.turn_stop = 104.0;
        s.leg_stop = 102.0;
        s.exit_price = 98.0;
        s.turn_price = 98.0;
        s.turn_lot = 2.0;
        s.expected = Order::ExitFirst;
        s.units_after = -2.0;
        out.push_back(with_bars(s, mk_bar(3000, 98, 99, 97, 98), mk_bar(4000, 98, 99, 97, 98)));
    }
    {
        // The mirror from a held short: buy stops below the sending close.
        Shape s;
        s.name = "short_through_stops_open_past_both";
        s.held_long = false;
        s.turn_stop = 96.0;
        s.leg_stop = 98.0;
        s.exit_price = 102.0;
        s.turn_price = 102.0;
        s.turn_lot = 2.0;
        s.expected = Order::ExitFirst;
        s.units_after = 2.0;
        out.push_back(
            with_bars(s, mk_bar(3000, 102, 103, 101, 102), mk_bar(4000, 102, 103, 101, 102)));
    }
    {
        // Invented bars; the basis is the fill path's trigger threshold;
        // TradingView's handling of an off-grid close is not measured.
        // The sending close, 100.3, is off the tick grid; the entry's sell stop
        // at 100.2 lies between it and its grid value 100. The stop's own
        // trigger on the grid (100.5, the level the fill path fires at) is
        // already reached at that close, so the entry counts as through, as
        // the exit's stop at 102 does: the bar opening past both fills the
        // exit first, then the entry opens one lot of 2 from flat.
        Shape s;
        s.name = "long_through_stop_off_grid_close_open_past_both";
        s.held_long = true;
        s.turn_stop = 100.2;
        s.leg_stop = 102.0;
        s.exit_price = 98.0;
        s.turn_price = 98.0;
        s.turn_lot = 2.0;
        s.expected = Order::ExitFirst;
        s.units_after = -2.0;
        s.bars = {mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100.3),
                  mk_bar(3000, 98, 99, 97, 98), mk_bar(4000, 98, 99, 97, 98)};
        out.push_back(s);
    }
    {
        // Invented bars; the basis is the fill path's trigger threshold;
        // TradingView's handling of an off-grid close is not measured.
        // The mirror: close 99.7, the entry's buy stop at 99.8, its trigger on
        // the grid 99.5; the exit's buy stop at 98.
        Shape s;
        s.name = "short_through_stop_off_grid_close_open_past_both";
        s.held_long = false;
        s.turn_stop = 99.8;
        s.leg_stop = 98.0;
        s.exit_price = 102.0;
        s.turn_price = 102.0;
        s.turn_lot = 2.0;
        s.expected = Order::ExitFirst;
        s.units_after = 2.0;
        s.bars = {mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 99.7),
                  mk_bar(3000, 102, 103, 101, 102), mk_bar(4000, 102, 103, 101, 102)};
        out.push_back(s);
    }
    {
        // Both stops already through at the sending close; the bar opens past
        // the entry's level only and reaches the exit's level later: the
        // reversal fills at the open and opens its own lot; the exit never
        // fills, on this bar or the next.
        Shape s;
        s.name = "long_through_stops_open_past_entry_level_only";
        s.held_long = true;
        s.turn_stop = 104.0;
        s.leg_stop = 102.0;
        s.exit_price = 103.0;
        s.turn_price = 103.0;
        s.expected = Order::TurnFirst;
        s.units_after = -1.0;
        out.push_back(
            with_bars(s, mk_bar(3000, 103, 103, 101, 102), mk_bar(4000, 102, 103, 101, 102)));
    }
    {
        // The mirror from a held short.
        Shape s;
        s.name = "short_through_stops_open_past_entry_level_only";
        s.held_long = false;
        s.turn_stop = 96.0;
        s.leg_stop = 98.0;
        s.exit_price = 97.0;
        s.turn_price = 97.0;
        s.expected = Order::TurnFirst;
        s.units_after = 1.0;
        out.push_back(with_bars(s, mk_bar(3000, 97, 99, 97, 98), mk_bar(4000, 98, 99, 97, 98)));
    }
    {
        // Both stops rest; the path reaches the exit's level first: the exit
        // closes the held long, then the entry opens one lot of 2 from flat.
        Shape s;
        s.name = "long_resting_exit_level_first_in_path";
        s.held_long = true;
        s.turn_stop = 90.0;
        s.leg_stop = 95.0;
        s.exit_price = 95.0;
        s.turn_price = 90.0;
        s.turn_lot = 2.0;
        s.expected = Order::ExitFirst;
        s.units_after = -2.0;
        out.push_back(with_bars(s, mk_bar(3000, 100, 101, 85, 88), mk_bar(4000, 88, 89, 87, 88)));
    }
    {
        // The mirror from a held short.
        Shape s;
        s.name = "short_resting_exit_level_first_in_path";
        s.held_long = false;
        s.turn_stop = 110.0;
        s.leg_stop = 105.0;
        s.exit_price = 105.0;
        s.turn_price = 110.0;
        s.turn_lot = 2.0;
        s.expected = Order::ExitFirst;
        s.units_after = 2.0;
        out.push_back(
            with_bars(s, mk_bar(3000, 100, 115, 99, 112), mk_bar(4000, 112, 113, 111, 112)));
    }
    {
        // The path reaches the entry's level first: the entry closes the held
        // long as a reversal and opens its own lot; the exit, beyond it, opens
        // nothing.
        Shape s;
        s.name = "long_resting_entry_level_first_in_path";
        s.held_long = true;
        s.turn_stop = 95.0;
        s.leg_stop = 90.0;
        s.exit_price = 95.0;
        s.turn_price = 95.0;
        s.expected = Order::TurnFirst;
        s.units_after = -1.0;
        out.push_back(with_bars(s, mk_bar(3000, 100, 101, 85, 88), mk_bar(4000, 88, 89, 87, 88)));
    }
    {
        // The mirror from a held short.
        Shape s;
        s.name = "short_resting_entry_level_first_in_path";
        s.held_long = false;
        s.turn_stop = 105.0;
        s.leg_stop = 110.0;
        s.exit_price = 105.0;
        s.turn_price = 105.0;
        s.expected = Order::TurnFirst;
        s.units_after = 1.0;
        out.push_back(
            with_bars(s, mk_bar(3000, 100, 115, 99, 112), mk_bar(4000, 112, 113, 111, 112)));
    }
    {
        // One level reached inside the path, as the stop reversal exit credit test
        // pins it: the entry fills first as a reversal, and the exit opens its own lot.
        Shape s;
        s.name = "long_resting_one_level_in_path";
        s.held_long = true;
        s.turn_stop = 70.0;
        s.leg_stop = 70.0;
        s.leg_limit = 120.0;
        s.exit_price = 70.0;
        s.turn_price = 70.0;
        s.expected = Order::TurnWithBothLots;
        s.units_after = -2.0;
        s = with_bars(s, mk_bar(3000, 100, 100, 70, 85), mk_bar(4000, 85, 86, 84, 85));
        out.push_back(s);
        out.push_back(with_setting(s, "long_resting_one_level_in_path_pyramiding_0", 0, 1000.0));
        // Under pyramiding 0, bar 2's script also calls the new short side's own
        // exit (from_entry = the entry's id) with a stop at 90, which bar 3
        // reaches: it closes the entry's lot only; the exit's lot stays open.
        Shape own =
            with_setting(s, "long_resting_one_level_entry_own_exit_pyramiding_0", 0, 1000.0);
        own.turn_exit_stop = 90.0;
        own.units_after = -1.0;
        out.push_back(
            with_bars(own, mk_bar(3000, 100, 100, 70, 85), mk_bar(4000, 85, 92, 84, 88)));
    }
    {
        // The mirror from a held short.
        Shape s;
        s.name = "short_resting_one_level_in_path";
        s.held_long = false;
        s.turn_stop = 130.0;
        s.leg_stop = 130.0;
        s.leg_limit = 60.0;
        s.exit_price = 130.0;
        s.turn_price = 130.0;
        s.expected = Order::TurnWithBothLots;
        s.units_after = 2.0;
        s = with_bars(s, mk_bar(3000, 100, 130, 99, 115), mk_bar(4000, 115, 116, 114, 115));
        out.push_back(s);
        out.push_back(with_setting(s, "short_resting_one_level_in_path_pyramiding_0", 0, 1000.0));
        // The mirror: the new long side's own exit at 110, reached on bar 3.
        Shape own =
            with_setting(s, "short_resting_one_level_entry_own_exit_pyramiding_0", 0, 1000.0);
        own.turn_exit_stop = 110.0;
        own.units_after = 1.0;
        out.push_back(
            with_bars(own, mk_bar(3000, 100, 130, 99, 115), mk_bar(4000, 115, 116, 108, 112)));
    }
    return out;
}

}  // namespace

int main() {
    std::printf("=== test_stop_reversal_two_levels_at_one_opening ===\n");
    for (const Shape& shape : rows()) run_row(shape);
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
