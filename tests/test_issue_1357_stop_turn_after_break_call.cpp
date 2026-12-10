// A buy stop rests above every price before a session break. The next bar
// opens above the stop, at its low. TradingView closes the short whole by
// the turning entry's id, then calls one contract of the new long at that open.
//
// The short of 8 loses (404 - 400) * 8 * 50 at the open. Its equity is
// 160400 against required margin of 161600: the deficit of 1200 is less
// than one contract's 20200. The turn's 8 contracts still fit the 162000
// available when the stop was placed.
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
constexpr double kStop = kHeld + 2.0;
constexpr double kUnits = 8.0;
constexpr int kAfterBreak = 20;  // bars 3 to 19 have no prints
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
            strategy_entry("Long", true, kNaN, kStop);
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
        {kHeld, kHeld, kHeld, kHeld, 1.0, at(2)},
        {kOpen, kOpen + 2.0, kOpen, kOpen + 1.0, 1.0, at(kAfterBreak)},
        {kOpen + 1.0, kOpen + 1.0, kOpen + 1.0, kOpen + 1.0, 1.0, at(kAfterBreak + 1)},
    };
    book.run(bars, 5, "15", "15");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.signal_position != -kUnits) {
        std::fprintf(stderr,
                     "NOT COMPARED: status %d expected 0, error '%s' expected '', "
                     "position at the signal %.17g expected %.17g\n",
                     book.last_run_status(), book.last_error().c_str(),
                     book.signal_position, -kUnits);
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
            expect("new long call follows the old short", i, 1);
            expect("new long side", trade.is_long, true);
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

    return failures == 0 ? 0 : 1;
}
