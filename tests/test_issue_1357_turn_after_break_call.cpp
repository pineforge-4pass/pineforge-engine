// #1357, reported row "case 3 = 4": a default-sized market turn from a short
// into a long, filled at the first bar after a trading break.
//
// TradingView's list for this shape: the held short is short of margin at
// the opening print of the bar after the break, and the market turn placed on
// the last bar before the break fills there first. It closes the whole short
// as one trade, at that print, by the turn's id. The new long is then short
// of margin by less than one contract: one contract of it is closed by a
// margin call on its entry bar at that print (the bar opens at its low), and
// the rest is held.
//
// The reported run listed the old short in two rows at that print (a
// one-contract slice, then the rest closed by the turn) and kept the whole
// new long with no call.
//
// Base reading (src/source/pine_adapter.cpp, on_bar_open): the turn fills
// ahead of the open's own margin check when it is a plain market reversal at
// the open (plain_reversal_at_open), nothing else rests beside it
// (reversal_precedes_other_orders) and the turn is admitted on the untouched
// book (plain_reversal_admitted_at_open). This book meets all three, so the
// test is expected to pass on the base: a pin of that order. What sent the
// reported run down the other branch is open (see the lane report).
//
// Target, apart from the closest rows in the tree: the plain turn of
// test_margin_call_bracketed_turn_at_open (row B2) leaves its short under
// margin at the open of the bar right after its signal bar, at pyramiding 1;
// the plain turn of test_issue_1357_margin_call_slices (row C3) fills after
// a break, but its explicit short stays funded at that open. Here, at
// pyramiding 0, the default-sized short is under margin at the open of the
// first bar after a break of seventeen bars, as in the reported list.
//
// Synthetic numbers, not the reported run's. Cash in money units:
// capital 162000 buys 8 contracts at 400 (20000 each). At the 404 open the
// short of 8 holds 160400 against a requirement of 161600 (short by 1200).
// The turn's 8 contracts cost 161600 at 404, within the 162000 they were
// sized on (admitted). After the short closes, the long of 8 is short by 1200,
// less than one contract (20200): one contract is called.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

using namespace pineforge;

namespace {

constexpr std::int64_t at(int bar) { return 946684800000LL + bar * 900000LL; }
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPoint = 50.0;
constexpr double kCapital = 162000.0;
constexpr double kHeld = 400.0, kOpen = 404.0;
constexpr double kUnits = 8.0;
constexpr int kAfterBreak = 20;  // the bar after the break; bars 3 to 19 have no prints
int failures = 0;

void expect(const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "FAIL %s: %.17g expected %.17g\n", field, actual, expected);
    ++failures;
}

class BreakBook final : public source::PineStrategyHost {
public:
    BreakBook() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPoint);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("Short", false);
        if (bar == 2) {
            signal_position = signed_position_size();
            strategy_entry("Long", true);
        }
    }

    double position() const { return signed_position_size(); }

    double signal_position = kNaN;
};

}  // namespace

int main() {
    BreakBook book;
    const Bar bars[] = {
        {kHeld, kHeld, kHeld, kHeld, 1.0, at(0)},
        {kHeld, kHeld, kHeld, kHeld, 1.0, at(1)},
        // The last bar before the break: the turn is placed at its close.
        {kHeld, kHeld, kHeld, kHeld, 1.0, at(2)},
        // The first bar after the break opens at its low.
        {kOpen, kOpen + 2.0, kOpen, kOpen + 1.0, 1.0, at(kAfterBreak)},
        {kOpen + 1.0, kOpen + 1.0, kOpen + 1.0, kOpen + 1.0, 1.0, at(kAfterBreak + 1)},
    };
    book.run(bars, 5, "15", "15");
    if (!book.last_error().empty() || book.signal_position != -kUnits) {
        std::fprintf(stderr,
                     "NOT COMPARED: error '%s' expected '', "
                     "position at the signal %.17g expected %.17g\n",
                     book.last_error().c_str(), book.signal_position, -kUnits);
        return 1;
    }

    int short_rows = 0, short_calls = 0, long_calls = 0;
    double long_called_units = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id == "Short") {
            ++short_rows;
            if (trade.exit_comment == "Margin call") ++short_calls;
            expect("old short side", trade.is_long, false);
            expect("old short closed whole, in one row", trade.qty, kUnits);
            expect("old short entry", trade.entry_time == at(1), true);
            expect("old short closed by the turn", trade.exit_id == "Long", true);
            expect("old short closed at the bar after the break",
                   trade.exit_time == at(kAfterBreak), true);
            expect("old short exit price", trade.exit_price, kOpen);
        }
        if (trade.entry_id == "Long" && trade.exit_comment == "Margin call") {
            ++long_calls;
            long_called_units += trade.qty;
            expect("new long entry on the bar after the break",
                   trade.entry_time == at(kAfterBreak), true);
            expect("new long entry price", trade.entry_price, kOpen);
            expect("new long called on its entry bar", trade.exit_time == at(kAfterBreak), true);
            expect("new long call price (the open, the bar's low)", trade.exit_price, kOpen);
        }
    }
    expect("rows of the old short", short_rows, 1);
    expect("margin calls on the old short", short_calls, 0);
    expect("margin-call slices of the new long", long_calls, 1);
    expect("contracts called from the new long", long_called_units, 1.0);
    expect("closed trades", book.trade_count(), 2);
    expect("long held after the call", book.position(), kUnits - 1.0);

    std::fprintf(stderr, "case 3 = 4 turn after a break: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
