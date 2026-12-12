/*
 * test_close_after_margin_follow_up_at_close.cpp
 *
 * A short entered from flat carries three strategy.exit legs, each a stop, a
 * limit and a qty_percent (two equal parts and a smaller remainder summing to
 * 100), sent again on every bar while the short is open; no leg level is ever
 * reached, so the legs rest beside the short. Orders are processed on the
 * bar's close, pyramiding is 0, margin is 100 on both sides, slippage is two
 * ticks and the quantity step is one unit.
 *
 * On the closing bar the path calls the short: one unit at the bar's high,
 * which owes a follow-up of one unit to the bar's close. The script then
 * calls strategy.close of the short's id with a comment and no quantity.
 * The follow-up owed to the close is booked after the script, ahead of the
 * close's fill, as for a short with nothing resting beside it
 * (tests/test_issue_1409_margin_call_close_reverses.cpp). The close keeps the
 * units the script saw: it closes what the follow-up left and opens the
 * follow-up's units as a long lot under its own comment.
 *
 * Rows:
 *   - two margin-call rows of the short on the closing bar, one unit each;
 *   - the short's row under the close's comment closes what the calls left;
 *   - after that bar the position is long, of the follow-up's units;
 *   - the open lot's entry signal is the close's comment;
 *   - a later strategy.close of the long entry's id leaves the lot open.
 *
 * Derived, not measured: the bars and the money are invented. Recorded on
 * TradingView 2026-12-13, with orders on the close: a call found at the close
 * trades first, then the script's close takes every unit held before the call,
 * and the called units end open on the other side. Here the second call is found
 * at the high, at the first call's fill, and waits for the close; three untouched
 * brackets rest beside the short.
 *
 * Equity 1500, point value 1, tick 1, quantity step 1, no commission. The
 * short of 13 is sent at bar 0's close of 100 and fills two ticks lower, at 98.
 * Bar 3 opens at 101 nearer its low of 100, so its path is open, low, high 110,
 * close 104. At the high the 13 units need 1430 against an equity of 1344. The
 * shortfall of 86 is less than one unit's margin: one unit is called, filled at
 * 112. The check at that fill leaves out the called unit's own loss: the 12
 * units left need 1344 against 1332. The shortfall of 12 calls one more unit at
 * the next point, the close, filled at 106. The close itself is covered, so no
 * third call follows. The legs' stops at 130 and limits at 70 are never
 * reached. (Expectation corrected: the equity was 1512, where that second check
 * is exactly covered and no second call is due.)
 */

#include <cmath>
#include <cstdint>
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
constexpr char kShortId[] = "Low Tide";
constexpr char kShortNote[] = "Low Tide Note";
constexpr char kLongId[] = "High Tide";
constexpr char kLongNote[] = "High Tide Calm";
constexpr char kCloseNote[] = "Calm Harbor";
constexpr char kLegA[] = "Low Tide Part A";
constexpr char kLegB[] = "Low Tide Part B";
constexpr char kLegC[] = "Low Tide Rest";
constexpr double kShortUnits = 13.0;
constexpr double kLegStop = 130.0;
constexpr double kLegLimit = 70.0;
constexpr int kCloseBar = 3;
constexpr int kLongCloseBar = 4;
constexpr int kLastBar = 5;
constexpr std::uint64_t kCloseSite = 4'201;
constexpr std::uint64_t kLongCloseSite = 4'202;
int failures = 0;

Bar bar(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, (index + 1) * std::int64_t{86'400'000}};
}

// The signal TradingView's list shows: the order's comment, else its id.
std::string signal(const std::string& id, const std::string& comment) {
    return comment.empty() ? id : comment;
}

struct OpenLot {
    std::string signal;
    int bar = -1;
    double size = kNaN;  // unsigned
};

class CloseScript final : public source::PineStrategyHost {
public:
    CloseScript() {
        attach_pine_execution_adapter();
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        source::PineStrategyConfig config;
        config.initial_capital = 1500.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 2;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
    }

    // The signed position the script sees on the closing bar, on the bar
    // after it (before the later long-side close) and on the bar after that.
    double units_at_close = kNaN;
    double units_after_close = kNaN;
    double units_after_long_close = kNaN;
    std::vector<OpenLot> open_after_close;
    std::vector<OpenLot> open_after_long_close;

    std::string exit_comment(int i) const { return closed_trade_exit_comment(i); }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) {
            strategy_entry(kShortId, false, kNaN, kNaN, kShortUnits, kShortNote);
            return;
        }
        if (index == kCloseBar) {
            units_at_close = signed_position_size();
        } else if (index == kLongCloseBar) {
            units_after_close = signed_position_size();
            read_open_lots(open_after_close);
        } else if (index == kLastBar) {
            units_after_long_close = signed_position_size();
            read_open_lots(open_after_long_close);
        }
        if (signed_position_size() < 0.0) {
            // The short's three legs, sent again on every bar it is open.
            strategy_exit(kLegA, kShortId, kLegLimit, kLegStop, kNaN, kNaN, kNaN, 40.0, kLegA, kNaN);
            strategy_exit(kLegB, kShortId, kLegLimit, kLegStop, kNaN, kNaN, kNaN, 40.0, kLegB, kNaN);
            strategy_exit(kLegC, kShortId, kLegLimit, kLegStop, kNaN, kNaN, kNaN, 20.0, kLegC, kNaN);
        }
        if (index == kCloseBar) {
            // After the legs in script order: the short's whole close.
            strategy_close(kShortId, kCloseNote, kNaN, kNaN, false, kCloseSite);
        } else if (index == kLongCloseBar) {
            // The long side's close targets the long entry's id.
            strategy_close(kLongId, kLongNote, kNaN, kNaN, false, kLongCloseSite);
        }
    }

private:
    void read_open_lots(std::vector<OpenLot>& out) const {
        for (int i = 0; i < 8; ++i) {
            const std::string id = open_trade_entry_id(i);
            if (id.empty()) break;
            out.push_back({signal(id, open_trade_entry_comment(i)), open_trade_entry_bar_index(i),
                           std::fabs(open_trade_size(i))});
        }
    }
};

// The short's margin-call rows on the closing bar, in booking order.
std::vector<Trade> margin_calls(const CloseScript& script) {
    std::vector<Trade> calls;
    for (int i = 0; i < script.trade_count(); ++i) {
        const Trade trade = script.get_trade(i);
        if (!trade.is_long && trade.exit_bar_index == kCloseBar
            && trade.exit_comment == "Margin call") {
            calls.push_back(trade);
        }
    }
    return calls;
}

// The one lot open under the close's comment, or nullptr.
const OpenLot* close_lot(const std::vector<OpenLot>& lots) {
    const OpenLot* found = nullptr;
    int count = 0;
    for (const auto& lot : lots) {
        if (lot.signal == kCloseNote) {
            found = &lot;
            ++count;
        }
    }
    return count == 1 ? found : nullptr;
}

void report(const std::string& name, const std::string& why) {
    if (why.empty()) {
        std::printf("PASS %s\n", name.c_str());
    } else {
        std::printf("FAIL %s: %s\n", name.c_str(), why.c_str());
        ++failures;
    }
}

void run_rows() {
    CloseScript script;
    const std::vector<Bar> bars = {
        bar(0, 100.0, 100.0, 100.0, 100.0),
        bar(1, 100.0, 101.0, 99.0, 100.0),
        bar(2, 100.0, 102.0, 99.0, 101.0),
        bar(3, 101.0, 110.0, 100.0, 104.0),
        bar(4, 104.0, 105.0, 103.0, 104.0),
        bar(5, 104.0, 105.0, 103.0, 104.0),
    };
    script.run(bars.data(), static_cast<int>(bars.size()));
    const std::string error = script.last_error();
    const std::vector<Trade> calls = margin_calls(script);
    // The follow-up's units: the last call of the closing bar.
    const double follow_up = calls.empty() ? kNaN : std::fabs(calls.back().qty);

    // Row 1: the path's call at the high and its follow-up at the close, one
    // unit each, both on the closing bar.
    {
        std::string why;
        if (!error.empty()) why = "run error: " + error;
        if (why.empty() && calls.size() != 2)
            why = "margin-call rows on the closing bar: " + std::to_string(calls.size());
        for (std::size_t i = 0; why.empty() && i < calls.size(); ++i) {
            if (calls[i].entry_id != kShortId)
                why = "call " + std::to_string(i) + " of entry '" + calls[i].entry_id + "'";
            else if (std::fabs(calls[i].qty) != 1.0)
                why = "call " + std::to_string(i) + " of " + std::to_string(std::fabs(calls[i].qty));
        }
        report("margin_calls_on_the_closing_bar", why);
    }

    // Row 2: the short's row under the close's comment closes what the calls
    // left, on the closing bar.
    {
        std::string why;
        int rows = 0;
        int index = -1;
        for (int i = 0; i < script.trade_count(); ++i) {
            const Trade trade = script.get_trade(i);
            if (trade.entry_id == kShortId && trade.exit_comment == kCloseNote) {
                ++rows;
                index = i;
            }
        }
        if (rows != 1) why = "short rows under the close's comment: " + std::to_string(rows);
        if (why.empty()) {
            double called = 0.0;
            for (const auto& call : calls) called += std::fabs(call.qty);
            const Trade trade = script.get_trade(index);
            if (trade.is_long) why = "the close's row is long";
            else if (trade.exit_bar_index != kCloseBar)
                why = "short closed on bar " + std::to_string(trade.exit_bar_index);
            else if (std::fabs(trade.qty) + called != kShortUnits)
                why = "short closed " + std::to_string(std::fabs(trade.qty)) + " after calls of "
                    + std::to_string(called);
            else if (signal(trade.entry_id, trade.entry_comment) != kShortNote)
                why = "short entry signal '" + trade.entry_comment + "'";
        }
        report("short_closes_what_the_calls_left", why);
    }

    // Row 3: after the closing bar the position is long, of the follow-up's
    // units.
    {
        std::string why;
        if (!(follow_up > 0.0) || script.units_after_close != follow_up)
            why = "position after the close: " + std::to_string(script.units_after_close)
                + ", follow-up " + std::to_string(follow_up);
        report("position_is_long_the_follow_up_units", why);
    }

    // Row 4: the open lot's entry signal is the close's comment.
    {
        std::string why;
        const OpenLot* lot = close_lot(script.open_after_close);
        if (!lot) {
            why = "no single open lot under the close's comment (open lots: "
                + std::to_string(script.open_after_close.size()) + ")";
        } else if (script.open_after_close.size() != 1) {
            why = "open lots: " + std::to_string(script.open_after_close.size());
        } else if (lot->bar != kCloseBar) {
            why = "lot opened on bar " + std::to_string(lot->bar);
        } else if (lot->size != follow_up) {
            why = "lot size " + std::to_string(lot->size);
        }
        report("lot_signal_is_the_close_comment", why);
    }

    // Row 5: a later close of the long entry's id leaves the lot open.
    {
        std::string why;
        const OpenLot* lot = close_lot(script.open_after_long_close);
        if (!lot) {
            why = "no lot under the close's comment after the long-side close";
        } else if (!(script.units_after_long_close > 0.0)
                   || script.units_after_long_close != script.units_after_close) {
            why = "position after the long-side close: "
                + std::to_string(script.units_after_long_close);
        } else {
            for (int i = 0; i < script.trade_count(); ++i) {
                if (script.exit_comment(i) == kLongNote) why = "the long-side close filled";
            }
        }
        report("long_entry_close_leaves_the_lot_open", why);
    }
}

}  // namespace

int main() {
    std::printf("=== test_close_after_margin_follow_up_at_close ===\n");
    run_rows();
    std::printf("\n%d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
