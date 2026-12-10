/*
 * test_issue_1485_stop_reversal_exit_credit.cpp
 *
 * A held trade carries its own strategy.exit stop leg. On one bar the script
 * first calls a stop strategy.entry on the other side, then that exit, both at
 * one level, and a later bar reaches the level inside its path. TradingView
 * credits the held trade's exit to the reversing entry (not a bracket exit),
 * in one row of the units the entry closes. An entry that may open books its
 * own lot at its own quantity; an entry whose opening costs more than the
 * equity only closes. Either way the exit's stop also fills, as a separate lot
 * of the new side at that price. Its signal is the exit's loss comment, or its
 * comment when only that is set. Its size is the exit's own remaining
 * quantity: the held size at the call for an exit on the whole trade, else the
 * exit's quantity. An exit whose quantity its take-profit already used opens
 * no lot. The exit's lot closes only by strategy.close_all; the entry's own
 * lot closes by its bracket or by strategy.close of its id.
 *
 * Rows that run, each long to short and short to long, except the two marked
 * "long to short only".
 * Held 1, on TV req1485s RESULT-R1 (12-09):
 *   - admitted turn, the exit for the whole trade (A s1);
 *   - admitted turn, the exit's own quantity 1 (B q0);
 *   - close-only turn, the exit for the whole trade, long to short only (B q1);
 *   - close-only turn, the exit's own quantity 1 (B q2);
 *   - admitted turn, the exit with a comment and no loss comment (B q3);
 *   - which order closes which lot after an admitted turn (A s1, B "What
 *     closes them").
 * Held 3, on TV req1485s RESULT-R2 (12-09):
 *   - admitted turn of 1, the exit for the whole trade: lots of 1 and 3 (C h0);
 *   - admitted turn of 1, the exit's own quantity 3: lots of 1 and 3 (C h1);
 *   - admitted turn of 1, the exit's own quantity 1: lots of 1 and 1 (C h2);
 *   - close-only turn, the exit for the whole trade: only the lot of 3, long to
 *     short only (C h3);
 *   - the spent exit: its take-profit closes 1 on an earlier bar; the turn then
 *     closes the other 2 in one row and opens its lot of 1; the exit opens no
 *     lot (C, the spent leg).
 * Held 2, on TV's x25 shape read (12-10, margin 50): a turn of the default
 * size that may open, then a second stop entry on the turn's side, then the
 * exit for the whole trade with neither comment, its stop at the turn's
 * level. The turn takes the held trade's exit and opens its own lot; the
 * exit opens a lot of the held size 2, under the exit's id, as the next
 * trade after the turn's lot:
 *   - the second entry not reached (6 of the 14 records with a new long, 4
 *     of the 11 with a new short);
 *   - the second entry reached later on the bar, its lot after the exit's
 *     (6 with a new long, 6 with a new short).
 *   The read also names 3 records where the second entry is first in trade
 *   order and takes the held trade's exit (2 with a new long, 1 with a new
 *   short). It does not name what puts it first, so no row builds that
 *   order.
 * Not in this test, not measured yet: a close-only turn whose exit rests at
 * another level that one opening gap reaches with it.
 * Not in this test, measured but not fixed here: the close-only turn from a
 * held short with the exit for the whole trade (B q1 and C h3, short to
 * long). It is tracked in its own issue.
 *
 * The bars and the money are invented and each expected value is derived by
 * hand. Equity 1000, point value 1, tick 1, quantity step 1, no commission,
 * margin 100 on both sides, default size 150% of equity. The held trade (1 or
 * 3) fills at 100. An entry of 1 costs 100 at the signal mark 100, under the
 * equity, so it may open. The close-only entries have no quantity: a sell
 * stop at 70 sizes to floor(1500 / 70) = 21 units, 2100 at the signal mark,
 * and a buy stop at 130 to floor(1500 / 130) = 11 units, 1100; both cost more
 * than the equity 1000, so either entry only closes. A held 3 at the turn's
 * price 70 (130) leaves equity 1000 - 90 = 910 and needs 210 (390); after the
 * turn the lots of 1 and 3 need 280 (520) of 910. In the spent rows the
 * take-profit at 110 (90) first closes 1 of the 3 with a gain of 10.
 * The x25 rows use margin 50 on both sides, a default size of 50% of equity
 * and pyramiding 3, so the second entry may add to the new side. The turn's
 * own lot is floor(500 / 70) = 7 units (floor(500 / 130) = 3), 350 (150) at
 * the signal mark at margin 50, under the equity 1000, so the turn may open;
 * its size is not checked. The exit's lot of 2 differs from that own size
 * and from the own size plus the held size, 9 (5). The second entry's stop
 * is at 60 (140); where the bar reaches it, all lots of the new side
 * together stay under the equity at margin 50.
 */

#include <cmath>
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
constexpr char kComment[] = "Held Exit Note";
constexpr char kNewExitId[] = "Turn Exit";
constexpr char kSecondTurnId[] = "Second Turn";
int failures = 0;

// TurnWithBothLots: the exit goes to the entry, which opens its own lot, and
// the leg opens a separate lot. TurnWithLegLot: the exit goes to the entry,
// which opens no lot, and the leg opens the new side's only lot.
// TurnWithEntryLot: the exit goes to the entry, which opens its own lot, and
// the leg opens none. TurnThenLegLot: the exit goes to the entry, which opens
// its own lot of any size, and the leg's lot of the held size is the next
// trade after the entry's lot.
enum class Credit { TurnWithBothLots, TurnWithLegLot, TurnWithEntryLot, TurnThenLegLot };

struct Shape {
    std::string name;
    bool held_long = true;
    double held_qty = 1.0;
    double turn_qty = 1.0;          // NaN: the default size (close-only rows)
    double turn_stop = kNaN;
    double leg_limit = kNaN;
    double leg_stop = kNaN;
    double leg_qty = kNaN;          // NaN: the whole trade
    bool loss_comment = true;       // false: the exit's comment only
    bool closers = false;           // the row that closes the lots after the turn
    double new_exit_limit = kNaN;   // that row's bracket on the entry's lot
    int tie_bar = 2;                // the bar that reaches both stops
    std::vector<Bar> bars;
    double exit_price = kNaN;
    double held_exit_units = 1.0;   // the held row the turn closes
    double spent_units = 0.0;       // what the exit's take-profit closed before the turn
    double spent_price = kNaN;
    double entry_lot = 1.0;         // the size of the entry's own lot
    double leg_lot = 1.0;           // the size of the exit's lot
    Credit expected = Credit::TurnWithBothLots;
    // The x25 rows: their own money, a second stop entry on the turn's side
    // and an exit with neither comment. The defaults keep the other rows.
    double margin = 100.0;          // margin_long and margin_short
    double default_percent = 150.0; // the default size, percent of equity
    int pyramiding = 0;             // 0: the config's own default
    double second_stop = kNaN;      // the second entry's stop (NaN: none)
    bool second_fills = false;      // the turn's bar also reaches that stop
    bool no_comment = false;        // the exit has neither comment: its id signs its lot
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
        config.default_qty_value = shape.default_percent;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.margin_long = shape.margin;
        config.margin_short = shape.margin;
        if (shape.pyramiding > 0) config.pyramiding = shape.pyramiding;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
    }

    std::vector<OpenLot> open_after_turn;
    double units_after_named_close = kNaN;
    double units_after_close_all = kNaN;

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry(kHeldId, shape_.held_long, kNaN, kNaN, shape_.held_qty);
        } else if (index == 1) {
            // The reversing stop entry first, then the held trade's exit (in
            // the x25 rows a second stop entry on the turn's side comes
            // between them).
            strategy_entry(kTurnId, !shape_.held_long, kNaN, shape_.turn_stop, shape_.turn_qty);
            if (std::isfinite(shape_.second_stop))
                strategy_entry(kSecondTurnId, !shape_.held_long, kNaN, shape_.second_stop);
            if (shape_.no_comment) {
                strategy_exit(kLegId, kHeldId, shape_.leg_limit, shape_.leg_stop, kNaN, kNaN,
                              kNaN, 100.0, {}, shape_.leg_qty);
            } else if (shape_.loss_comment) {
                strategy_exit_with_leg_comments(
                    kLegId, kHeldId, shape_.leg_limit, shape_.leg_stop, kNaN, kNaN, kNaN, 100.0,
                    {}, shape_.leg_qty, {}, kNaN, kNaN, std::nullopt,
                    std::string{kLossComment});
            } else {
                strategy_exit(kLegId, kHeldId, shape_.leg_limit, shape_.leg_stop, kNaN, kNaN,
                              kNaN, 100.0, kComment, shape_.leg_qty);
            }
        }
        // The new side's bracket on the entry's lot.
        if (index == 2 && shape_.closers)
            strategy_exit(kNewExitId, kTurnId, shape_.new_exit_limit, kNaN);
        if (index == shape_.tie_bar + 1) {
            const bool side_long = signed_position_size() > 0.0;
            for (int i = 0; i < 8; ++i) {
                const std::string id = open_trade_entry_id(i);
                if (id.empty()) break;
                open_after_turn.push_back({signal(id, open_trade_entry_comment(i)),
                                           open_trade_entry_bar_index(i),
                                           open_trade_entry_price(i),
                                           std::fabs(open_trade_size(i)), side_long});
            }
            if (shape_.closers) strategy_close(kTurnId);
        }
        if (index == 4 && shape_.closers) {
            units_after_named_close = signed_position_size();
            strategy_close_all();
        }
        if (index == 5) units_after_close_all = signed_position_size();
    }

private:
    Shape shape_;
};

// The index of a closed lot with this signal that opened at this bar and
// price, or -1.
int closed_lot(const CreditScript& script, const std::string& lot_signal, int bar, double price) {
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (signal(trade.entry_id, trade.entry_comment) == lot_signal
            && trade.entry_bar_index == bar && trade.entry_price == price) {
            return i;
        }
    }
    return -1;
}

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

// The place of a new side's lot with this signal, opened at this bar and
// price, among the open trades after the turn (trade order), or -1.
int open_lot_place(const CreditScript& script, const std::string& lot_signal, int bar,
                   double price, bool new_long) {
    const int count = static_cast<int>(script.open_after_turn.size());
    for (int i = 0; i < count; ++i) {
        const OpenLot& lot = script.open_after_turn[static_cast<std::size_t>(i)];
        if (lot.signal == lot_signal && lot.bar == bar && lot.price == price
            && lot.is_long == new_long) {
            return i;
        }
    }
    return -1;
}

// The open trades after the turn, in trade order, for the row's message.
std::string open_lots_text(const CreditScript& script) {
    std::string text;
    for (const auto& lot : script.open_after_turn) {
        text += " '" + lot.signal + "' " + std::to_string(lot.size) + " at "
            + std::to_string(lot.price) + " on bar " + std::to_string(lot.bar);
    }
    return text.empty() ? " none" : text;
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
        if (trade.entry_id == kHeldId && trade.exit_bar_index == shape.tie_bar) {
            ++held_rows;
            held_index = i;
        }
    }
    expect(held_rows == 1, "held rows at the turn: " + std::to_string(held_rows));
    if (held_index >= 0) {
        const Trade held = script.get_trade(held_index);
        const bool new_long = !shape.held_long;
        const int bar = shape.tie_bar;
        const double price = shape.exit_price;
        const std::string leg_signal = shape.no_comment ? kLegId
            : (shape.loss_comment ? kLossComment : kComment);
        expect(held.is_long == shape.held_long, "held side");
        expect(held.entry_price == 100.0, "held entry price");
        expect(std::fabs(held.qty) == shape.held_exit_units, "held size");
        expect(held.exit_price == price, "held exit price");
        const bool to_leg = held.exit_from_bracket && held.exit_id == kLegId;
        const bool to_turn = !held.exit_from_bracket && held.exit_id == kTurnId
            && signal(held.exit_id, held.exit_comment) == kTurnId;
        const bool turn_any = new_side_lot(script, kTurnId, bar, price, new_long, kNaN);
        const bool leg_any = new_side_lot(script, leg_signal, bar, price, new_long, kNaN);
        const bool turn_lot = new_side_lot(script, kTurnId, bar, price, new_long, shape.entry_lot);
        const bool leg_lot = new_side_lot(script, leg_signal, bar, price, new_long, shape.leg_lot);
        const std::string credit = std::string("exit id '") + held.exit_id + "', from bracket "
            + (held.exit_from_bracket ? "true" : "false") + ", entry lot "
            + (turn_any ? (turn_lot ? "yes" : "wrong size") : "no") + ", leg lot "
            + (leg_any ? (leg_lot ? "yes" : "wrong size") : "no");
        expect(to_leg || (to_turn && (turn_any || leg_any)), "third order: " + credit);
        switch (shape.expected) {
            case Credit::TurnWithBothLots:
                expect(to_turn && turn_lot && leg_lot,
                       "expected the reversal, its lot and the leg's lot: " + credit);
                break;
            case Credit::TurnWithLegLot:
                expect(to_turn && leg_lot && !turn_any,
                       "expected the reversal and the leg's lot only: " + credit);
                break;
            case Credit::TurnWithEntryLot:
                expect(to_turn && turn_lot && !leg_any,
                       "expected the reversal and its own lot only: " + credit);
                break;
            case Credit::TurnThenLegLot: {
                // TradingView books the exit's lot as the next trade after the
                // turn's lot, and a second entry reached later after both.
                const int turn_place = open_lot_place(script, kTurnId, bar, price, new_long);
                const int leg_place = open_lot_place(script, leg_signal, bar, price, new_long);
                const std::string order = "open lots in trade order:" + open_lots_text(script);
                std::printf("%s: held exit by '%s', from bracket %s; %s\n", shape.name.c_str(),
                            std::string(held.exit_id).c_str(),
                            held.exit_from_bracket ? "true" : "false", order.c_str());
                expect(to_turn && turn_any && leg_lot,
                       "expected the reversal, its lot and the leg's lot of the held size: "
                           + credit);
                expect(turn_place >= 0 && leg_place == turn_place + 1,
                       "expected the leg's lot right after the turn's lot; " + order);
                if (shape.second_fills) {
                    const int second_place = open_lot_place(script, kSecondTurnId, bar,
                                                            shape.second_stop, new_long);
                    expect(second_place > leg_place,
                           "expected the second entry's lot after the leg's lot; " + order);
                }
                break;
            }
        }
        if (shape.spent_units > 0.0) {
            // The exit's take-profit closed part of the held trade before the turn.
            bool spent = false;
            for (int i = 0; i < script.trade_count(); ++i) {
                const Trade trade = script.get_trade(i);
                spent = spent
                    || (trade.entry_id == kHeldId && trade.exit_bar_index == bar - 1
                        && trade.exit_from_bracket && trade.exit_id == kLegId
                        && std::fabs(trade.qty) == shape.spent_units
                        && trade.exit_price == shape.spent_price);
            }
            expect(spent, "no take-profit row of the exit before the turn");
        }
        if (shape.closers) {
            // The new side's bracket closes the entry's lot only.
            const int turn_index = closed_lot(script, kTurnId, bar, price);
            expect(turn_index >= 0, "entry's lot not closed");
            if (turn_index >= 0) {
                const Trade lot = script.get_trade(turn_index);
                expect(lot.exit_id == kNewExitId && lot.exit_from_bracket
                           && lot.exit_bar_index == 3,
                       "entry's lot closed by '" + lot.exit_id + "', expected its bracket on bar 3");
            }
            // strategy.close of the entry's id leaves the leg's lot open.
            expect(script.units_after_named_close == (new_long ? 1.0 : -1.0),
                   "units after the named close");
            // close_all closes the leg's lot.
            const int leg_index = closed_lot(script, leg_signal, bar, price);
            expect(leg_index >= 0, "leg's lot not closed");
            if (leg_index >= 0) {
                const Trade lot = script.get_trade(leg_index);
                expect(!lot.exit_from_bracket && lot.exit_bar_index == 5,
                       "leg's lot closed by '" + lot.exit_id + "', expected close_all on bar 5");
            }
            expect(script.units_after_close_all == 0.0, "units after close_all");
        }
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
    s.exit_price = s.turn_stop;
    s.bars = held_long
        ? std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                           mk_bar(3000, 100, 100, 70, 85), mk_bar(4000, 85, 86, 84, 85)}
        : std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100), mk_bar(2000, 100, 101, 99, 100),
                           mk_bar(3000, 100, 130, 99, 115), mk_bar(4000, 115, 116, 114, 115)};
    return s;
}

// A held trade of 3, an entry of 1.
Shape held_three(bool held_long) {
    Shape s = turn_shape(held_long);
    s.held_qty = 3.0;
    s.held_exit_units = 3.0;
    return s;
}

// The x25 rows: held 2, a turn of the default size that may open, a second
// stop entry on the turn's side and the exit for the whole trade with
// neither comment; margin 50, a default size of 50% of equity, pyramiding 3.
Shape x25_shape(bool held_long) {
    Shape s = turn_shape(held_long);
    s.held_qty = 2.0;
    s.held_exit_units = 2.0;
    s.turn_qty = kNaN;
    s.leg_lot = 2.0;
    s.margin = 50.0;
    s.default_percent = 50.0;
    s.pyramiding = 3;
    s.second_stop = held_long ? 60.0 : 140.0;
    s.no_comment = true;
    s.expected = Credit::TurnThenLegLot;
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
            // TradingView basis: TV req1485s RESULT-R1 (12-09), A s1 (mirrored for the held long).
            Shape s = turn_shape(held_long);
            s.expected = Credit::TurnWithBothLots;
            out.push_back(named(s, "k_admitted_turn_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R1 (12-09), B q0.
            Shape s = turn_shape(held_long);
            s.leg_qty = 1.0;
            s.expected = Credit::TurnWithBothLots;
            out.push_back(named(s, "f_admitted_turn_leg_own_qty_"));
        }
        if (held_long) {
            // TradingView basis: TV req1485s RESULT-R1 (12-09), B q1.
            Shape s = turn_shape(held_long);
            s.turn_qty = kNaN;
            s.expected = Credit::TurnWithLegLot;
            out.push_back(named(s, "k_close_only_leg_lot_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R1 (12-09), B q2.
            Shape s = turn_shape(held_long);
            s.turn_qty = kNaN;
            s.leg_qty = 1.0;
            s.expected = Credit::TurnWithLegLot;
            out.push_back(named(s, "f_close_only_leg_own_qty_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R1 (12-09), B q3.
            Shape s = turn_shape(held_long);
            s.loss_comment = false;
            s.expected = Credit::TurnWithBothLots;
            out.push_back(named(s, "k_comment_only_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R1 (12-09), A s1 and B "What closes them".
            Shape s = turn_shape(held_long);
            s.expected = Credit::TurnWithBothLots;
            s.closers = true;
            s.new_exit_limit = held_long ? 65.0 : 135.0;
            s.bars.pop_back();
            if (held_long) {
                s.bars.push_back(mk_bar(4000, 85, 86, 60, 62));    // the bracket fills at 65
                s.bars.push_back(mk_bar(5000, 62, 63, 61, 62));    // close_all is called
                s.bars.push_back(mk_bar(6000, 62, 63, 61, 62));    // close_all fills at 62
            } else {
                s.bars.push_back(mk_bar(4000, 115, 140, 114, 138)); // the bracket fills at 135
                s.bars.push_back(mk_bar(5000, 138, 139, 137, 138)); // close_all is called
                s.bars.push_back(mk_bar(6000, 138, 139, 137, 138)); // close_all fills at 138
            }
            out.push_back(named(s, "k_closers_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R2 (12-09), C h0.
            Shape s = held_three(held_long);
            s.leg_lot = 3.0;
            s.expected = Credit::TurnWithBothLots;
            out.push_back(named(s, "k_held3_whole_leg_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R2 (12-09), C h1.
            Shape s = held_three(held_long);
            s.leg_qty = 3.0;
            s.leg_lot = 3.0;
            s.expected = Credit::TurnWithBothLots;
            out.push_back(named(s, "k_held3_leg_qty3_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R2 (12-09), C h2.
            Shape s = held_three(held_long);
            s.leg_qty = 1.0;
            s.leg_lot = 1.0;
            s.expected = Credit::TurnWithBothLots;
            out.push_back(named(s, "f_held3_leg_qty1_"));
        }
        if (held_long) {
            // TradingView basis: TV req1485s RESULT-R2 (12-09), C h3.
            Shape s = held_three(held_long);
            s.turn_qty = kNaN;
            s.leg_lot = 3.0;
            s.expected = Credit::TurnWithLegLot;
            out.push_back(named(s, "k_held3_close_only_"));
        }
        {
            // TradingView basis: TV req1485s RESULT-R2 (12-09), C the spent leg.
            Shape s = held_three(held_long);
            s.leg_qty = 1.0;
            s.leg_limit = held_long ? 110.0 : 90.0;
            s.spent_units = 1.0;
            s.spent_price = s.leg_limit;
            s.held_exit_units = 2.0;
            s.tie_bar = 3;
            s.expected = Credit::TurnWithEntryLot;
            s.bars = held_long
                ? std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100),
                                   mk_bar(2000, 100, 101, 99, 100),
                                   mk_bar(3000, 100, 112, 98, 105),   // the take-profit at 110
                                   mk_bar(4000, 100, 100, 70, 85),    // the turn at 70
                                   mk_bar(5000, 85, 86, 84, 85)}
                : std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100),
                                   mk_bar(2000, 100, 101, 99, 100),
                                   mk_bar(3000, 100, 102, 88, 95),    // the take-profit at 90
                                   mk_bar(4000, 100, 130, 99, 115),   // the turn at 130
                                   mk_bar(5000, 115, 116, 114, 115)};
            out.push_back(named(s, "k_held3_spent_leg_"));
        }
        {
            // TradingView basis: TV's x25 shape read (12-10), lines 2-13 (in
            // every record the exit's lot is the held size, under the exit's
            // id, right after the turn's lot), with the second entry not
            // reached: lines 31-34 (a new long) and 47-50 (a new short).
            Shape s = x25_shape(held_long);
            out.push_back(named(s, "x25_exit_lot_after_turn_second_unreached_"));
        }
        {
            // TradingView basis: TV's x25 shape read (12-10), lines 2-13, with
            // the second entry filled after the exit's lot: lines 35-38 (a new
            // long) and 15-18 (a new short).
            Shape s = x25_shape(held_long);
            s.second_fills = true;
            s.bars = held_long
                ? std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100),
                                   mk_bar(2000, 100, 101, 99, 100),
                                   mk_bar(3000, 100, 100, 60, 65),    // 70, then the second at 60
                                   mk_bar(4000, 65, 66, 64, 65)}
                : std::vector<Bar>{mk_bar(1000, 100, 100, 100, 100),
                                   mk_bar(2000, 100, 101, 99, 100),
                                   mk_bar(3000, 100, 140, 99, 135),   // 130, then the second at 140
                                   mk_bar(4000, 135, 136, 134, 135)};
            out.push_back(named(s, "x25_exit_lot_before_second_turn_"));
        }
    }
    return out;
}

}  // namespace

int main() {
    std::printf("=== test_issue_1485_stop_reversal_exit_credit ===\n");
    for (const Shape& shape : rows()) run_row(shape);
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
