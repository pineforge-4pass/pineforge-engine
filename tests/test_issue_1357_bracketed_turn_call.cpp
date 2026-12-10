// #1357, reported row "case 6": a default-sized market turn from a short into
// a long, each entry placed together with its own stop-and-limit exit, at a
// bar whose opening print leaves the short short of margin.
//
// TradingView's list for this shape: the short was itself opened by a turn
// from a long two bars before. The turn back into a long fills at the opening
// print first: it closes the whole short as one trade by the turn's id. The
// new long is then short of margin by less than one contract: one contract
// of it is closed by a margin call on its entry bar at that print (the bar
// opens at its high), and the rest is held. No exit leg fills.
//
// The reported run listed the old short in two rows at that print (a
// one-contract slice, then the rest closed by the turn) and kept the whole
// new long with no call.
//
// Excellent gate that fails on the reported run: qty_ok in
// scripts/verify_corpus.py (the same-bar quantity check fed by
// _find_qty_mismatches; count, entry, exit, P&L and coverage all pass there).
// Why: at this row both lists consolidate to the same quantities, but a
// later turn of this same shape leaves the engine holding, to the long's exit,
// the contract TradingView calls at the fill. From that turn on the engine's
// realized P&L stays above TradingView's (equal before it), and a later
// same-bar group is sized one contract larger on the engine's side, which the
// quantity check counts as a mismatch.
//
// Base reading (src/source/pine_adapter.cpp, on_bar_open): when the opening
// print leaves a held short under margin, the one market entry that turns it
// long fills before the open's own check, with its own bracket beside it, if
// every other live order is an exit leg that does not trail and whose limit
// the print does not reach, and the turn is admitted on the untouched book
// (plain_reversal_admitted_at_open). This book meets that, so the test is
// expected to pass on the base: a pin. What sent the reported run down the
// other branch is open (see the lane report).
//
// Target, apart from the closest rows in the tree: the bracketed turn of
// test_margin_call_bracketed_turn_at_open (row B1) turns a short opened from
// flat, at pyramiding 1. Here, at pyramiding 0, the short was itself opened
// by a turn from a bracketed long two bars before, as in the reported list.
//
// Synthetic numbers, not the reported run's. Cash in money units: capital
// 145000 sizes 12 contracts at 600 (12000 each) for each entry. At the 604
// open the short of 12 holds 144040 against 144960 (short by 920). The turn's
// 12 cost 144960, within the 145000 they were sized on (admitted), and leave
// the long 920 short, less than one contract: one contract is called.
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
constexpr double kPoint = 20.0;
constexpr double kCapital = 145000.0;
constexpr double kFlat = 600.0, kTurnOpen = 604.0;
constexpr double kUnits = 12.0;
constexpr double kHighLevel = 640.0, kLowLevel = 560.0;
constexpr int kShortBar = 3, kSignalBar = 4, kTurnBar = 5;
int failures = 0;

void expect(const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "FAIL %s: %.17g expected %.17g\n", field, actual, expected);
    ++failures;
}

class BracketedTurnBook final : public source::PineStrategyHost {
public:
    BracketedTurnBook() {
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
        if (bar == 0 || bar == kSignalBar) {
            if (bar == kSignalBar) signal_position = signed_position_size();
            strategy_entry("Long", true);
            strategy_exit("Exit Long", "Long", kHighLevel, kLowLevel);
        }
        if (bar == 2) {
            strategy_entry("Short", false);
            strategy_exit("Exit Short", "Short", kLowLevel, kHighLevel);
        }
    }

    double position() const { return signed_position_size(); }

    double signal_position = kNaN;
};

}  // namespace

int main() {
    BracketedTurnBook book;
    const Bar bars[] = {
        {kFlat, kFlat, kFlat, kFlat, 1.0, at(0)},
        {kFlat, kFlat, kFlat, kFlat, 1.0, at(1)},
        {kFlat, kFlat, kFlat, kFlat, 1.0, at(2)},
        // The long turns into the short at this open.
        {kFlat, kFlat, kFlat, kFlat, 1.0, at(kShortBar)},
        {kFlat, kFlat, kFlat, kFlat, 1.0, at(kSignalBar)},
        // The turn back into a long fills at this open, the bar's high.
        {kTurnOpen, kTurnOpen, kFlat + 1.0, kFlat + 2.0, 1.0, at(kTurnBar)},
        {kFlat + 2.0, kFlat + 2.0, kFlat + 2.0, kFlat + 2.0, 1.0, at(kTurnBar + 1)},
    };
    book.run(bars, 7, "15", "15");
    if (!book.last_error().empty() || book.signal_position != -kUnits) {
        std::fprintf(stderr,
                     "NOT COMPARED: error '%s' expected '', "
                     "position at the signal %.17g expected %.17g\n",
                     book.last_error().c_str(), book.signal_position, -kUnits);
        return 1;
    }

    const char* const gate = " (on the reported run its absence fails qty_ok on a later group)";
    int short_rows = 0, short_calls = 0, long_calls = 0, leg_fills = 0;
    double long_called_units = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.exit_id == "Exit Long" || trade.exit_id == "Exit Short") ++leg_fills;
        if (trade.entry_id == "Short") {
            ++short_rows;
            if (trade.exit_comment == "Margin call") ++short_calls;
            expect("old short closed whole, in one row", trade.qty, kUnits);
            expect("old short entry", trade.entry_time == at(kShortBar), true);
            expect("old short closed by the turn", trade.exit_id == "Long", true);
            expect("old short closed at the turn's open", trade.exit_time == at(kTurnBar), true);
            expect("old short exit price", trade.exit_price, kTurnOpen);
        }
        if (trade.entry_id == "Long" && trade.entry_time == at(kTurnBar)
            && trade.exit_comment == "Margin call") {
            ++long_calls;
            long_called_units += trade.qty;
            expect("new long entry price", trade.entry_price, kTurnOpen);
            expect("new long called on its entry bar", trade.exit_time == at(kTurnBar), true);
            expect("new long call price (the open, the bar's high)", trade.exit_price, kTurnOpen);
        }
    }
    char field[160];
    std::snprintf(field, sizeof field, "margin-call slices of the new long%s", gate);
    expect(field, long_calls, 1);
    std::snprintf(field, sizeof field, "contracts called from the new long%s", gate);
    expect(field, long_called_units, 1.0);
    expect("rows of the old short", short_rows, 1);
    expect("margin calls on the old short", short_calls, 0);
    expect("exit-leg fills", leg_fills, 0);
    expect("closed trades (first long, short, called long contract)", book.trade_count(), 3);
    expect("long held after the call", book.position(), kUnits - 1.0);

    std::fprintf(stderr, "case 6 bracketed turn: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
