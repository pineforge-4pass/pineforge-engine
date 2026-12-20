// The reversal fills before the margin call at the open. Each strategy_entry
// has a strategy_exit bracket at 560 and 640. Neither level trades.
// With pyramiding off, the first long turns short at 600 on bar 3 and
// the next long closes all 12 short contracts in one trade at 604 on bar 5.
//
// At 20 per point, 145000 buys 12 contracts at 600. The short loses
// 12 * 4 * 20 = 960, leaving 144040 against 12 * 604 * 20 = 144960
// required for the new long. The 920 shortfall calls one long contract
// at the same open, leaving 11 long and three closed trades in all.
// These values are derived from the order rules, not measured for this exact shape.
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

    const char* const gate = " (604 open, margin shortfall 920)";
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
