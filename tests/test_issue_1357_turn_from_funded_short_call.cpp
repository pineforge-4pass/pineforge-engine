// #1357, reported row "case 5, the entry-bar call": a default-sized market
// turn from a short that still meets margin at the open into a long that
// does not at its own fill.
//
// TradingView's list for this shape: the short (already one contract smaller
// after an earlier margin call) meets margin at the opening print, so the
// open's own check takes nothing. The market turn fills there: it closes the
// whole short by the turn's id, and the new long, sized on the whole equity,
// is short of margin at its fill by less than one contract. One contract of
// it is closed by a margin call on its entry bar at that fill (the bar opens
// at its high), and the rest is held.
//
// The reported run sized the new long one contract smaller, because its
// equity had fallen below TradingView's at an earlier row of the same run.
// That long was funded at its fill, so the run made no call. The miss is that
// sizing difference, not the call's placement.
//
// Base reading (src/source/pine_adapter.cpp, on_applied): a non-unit
// full-margin long that turns a short at the chart's opening print is checked
// at its fill (open_turn_shortfall) and the shortfall takes one contract.
// Expected to pass on the base: a pin.
//
// Synthetic numbers, not the reported run's. Cash in money units: capital
// 217200 opens 12 contracts short at 600 (18000 each). At 602 the short of
// 12 is 240 short of margin and one contract is called (precondition). At
// the 601 signal close the equity is 216810 and the turn is sized 12. At the
// 602 open the short of 11 holds 216480 against 198660 (funded); the turn's
// 12 cost 216720, within the 216810 they were sized on (admitted), and leave
// the long 240 short, less than one contract: one contract is called.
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
constexpr double kPoint = 30.0;
constexpr double kCapital = 217200.0;
constexpr double kEntry = 600.0, kSignal = 601.0, kTurnOpen = 602.0;
constexpr double kUnits = 12.0;
constexpr int kEarlierCallBar = 2, kSignalBar = 3, kTurnBar = 4;
int failures = 0;

void expect(const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "FAIL %s: %.17g expected %.17g\n", field, actual, expected);
    ++failures;
}

class FundedTurnBook final : public source::PineStrategyHost {
public:
    FundedTurnBook() {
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
        if (bar == kSignalBar) {
            signal_position = signed_position_size();
            strategy_entry("Long", true);
        }
    }

    double position() const { return signed_position_size(); }

    double signal_position = kNaN;
};

}  // namespace

int main() {
    FundedTurnBook book;
    const Bar bars[] = {
        {kEntry, kEntry, kEntry, kEntry, 1.0, at(0)},
        {kEntry, kEntry + 1.0, kEntry - 1.0, kEntry, 1.0, at(1)},
        // The earlier call: the short of 12 is short of margin at the 602 high.
        {kEntry, kTurnOpen, kEntry, kSignal, 1.0, at(kEarlierCallBar)},
        {kSignal, kSignal, kSignal, kSignal, 1.0, at(kSignalBar)},
        // The turn's fill bar opens at its high.
        {kTurnOpen, kTurnOpen, kEntry, kSignal, 1.0, at(kTurnBar)},
        {kSignal, kSignal, kSignal, kSignal, 1.0, at(5)},
    };
    book.run(bars, 6, "15", "15");
    if (!book.last_error().empty() || book.signal_position != -(kUnits - 1.0)) {
        std::fprintf(stderr,
                     "NOT COMPARED: error '%s' expected '', "
                     "position at the signal %.17g expected %.17g "
                     "(one contract called before the turn)\n",
                     book.last_error().c_str(), book.signal_position, -(kUnits - 1.0));
        return 1;
    }

    int short_turn_rows = 0, short_calls_at_turn = 0, long_calls = 0;
    double long_called_units = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id == "Short" && trade.exit_time == at(kTurnBar)) {
            if (trade.exit_comment == "Margin call") {
                ++short_calls_at_turn;
                continue;
            }
            ++short_turn_rows;
            expect("short closed whole by the turn", trade.qty, kUnits - 1.0);
            expect("short closed by the turn's id", trade.exit_id == "Long", true);
            expect("short exit price", trade.exit_price, kTurnOpen);
        }
        if (trade.entry_id == "Long" && trade.exit_comment == "Margin call") {
            ++long_calls;
            long_called_units += trade.qty;
            expect("called position is the new long", trade.is_long, true);
            expect("new long entry on the turn bar", trade.entry_time == at(kTurnBar), true);
            expect("new long entry price", trade.entry_price, kTurnOpen);
            expect("new long called on its entry bar", trade.exit_time == at(kTurnBar), true);
            expect("new long call price (its fill, the bar's high)", trade.exit_price, kTurnOpen);
        }
    }
    expect("rows of the short closed at the turn", short_turn_rows, 1);
    expect("margin calls on the short at the turn", short_calls_at_turn, 0);
    expect("margin-call slices of the new long", long_calls, 1);
    expect("contracts called from the new long", long_called_units, 1.0);
    expect("closed trades (earlier call, short, called long contract)", book.trade_count(), 3);
    expect("long held after the call", book.position(), kUnits - 1.0);

    std::fprintf(stderr, "case 5 entry-bar call after a turn: %s\n",
                 failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
