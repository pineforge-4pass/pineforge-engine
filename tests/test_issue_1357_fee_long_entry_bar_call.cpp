// #1357, reported row "case 7": a default-sized market long opened from flat
// with a percent commission, its own stop-and-limit exit placed after it on
// the signal bar, filled at an opening print above the close it was sized on.
//
// TradingView's list for this shape: the opening print is the bar's high.
// After its own fee the long is short of margin by less than one contract.
// One contract of it is closed by a margin call on its entry bar, at the
// bar's low: the first point of the bar's path after the fill that moves
// away from the fill price. The rest is held and closed later by the script.
//
// The reported run kept the whole long with no call.
//
// Excellent gate that fails on the reported run: qty_ok in
// scripts/verify_corpus.py (the same-bar quantity check fed by
// _find_qty_mismatches). Why: this row itself consolidates to the same
// quantity on both lists, so it is not the row the check flags. The realized
// P&L of the two lists is equal up to this row and differs by exactly this
// row's difference afterwards, and that difference sizes a later same-bar
// group one contract apart, outside the check's two-percent band.
//
// Base reading (src/source/pine_adapter.cpp, on_applied, the opening check
// of a fill that opens a position): a long at full margin with a point value
// other than one, opened from flat, is checked there only as a single
// contract entry (single_contract_entry), which needs the entry to be the
// last command the script placed. The exit placed after it fails that, so no
// opening check is due; the path schedule of the long at full margin
// (schedule_tv_money_long_margin_before_trail) is out of scope for a point
// value other than one or any commission. The long is never called: the test
// is expected to fail on the base.
//
// Synthetic numbers, not the reported run's. Cash in money units: capital
// 140200 sizes floor(140200 / 1.001 / 20000) = 7 contracts at the 800 close.
// They fill at the 801 open: 140175 against the 140200 they were sized on
// (admitted; the fee does not count there). The fee of 140.175 then leaves
// the long short of its 140175 requirement by less than one contract
// (20025): one contract is called at 798, the low, and 6 go on.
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
constexpr double kPoint = 25.0;
constexpr double kCapital = 140200.0;
constexpr double kSized = 800.0, kOpen = 801.0, kLow = 798.0, kClose = 799.0;
constexpr double kUnits = 7.0;
constexpr int kSignalBar = 1, kEntryBar = 2, kCloseBar = 3;
int failures = 0;

void expect(const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "FAIL %s: %.17g expected %.17g\n", field, actual, expected);
    ++failures;
}

class FeeLongBook final : public source::PineStrategyHost {
public:
    FeeLongBook() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        config.slippage = 0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(kPoint);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == kSignalBar) {
            signal_position = signed_position_size();
            strategy_entry("Buy", true);
            strategy_exit("Risk", "Buy", kSized + 40.0, kSized - 40.0);
        }
        if (bar == kEntryBar) {
            after_entry_bar = signed_position_size();
            strategy_close("Buy", "sell");
        }
    }

    double position() const { return signed_position_size(); }

    double signal_position = kNaN;
    double after_entry_bar = kNaN;
};

}  // namespace

int main() {
    FeeLongBook book;
    const Bar bars[] = {
        {kSized, kSized, kSized, kSized, 1.0, at(0)},
        {kSized, kSized, kSized, kSized, 1.0, at(kSignalBar)},
        // The long fills at this open, the bar's high.
        {kOpen, kOpen, kLow, kClose, 1.0, at(kEntryBar)},
        {kClose, kClose, kClose, kClose, 1.0, at(kCloseBar)},
        {kClose, kClose, kClose, kClose, 1.0, at(kCloseBar + 1)},
    };
    book.run(bars, 5, "15", "15");
    double opened = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.entry_id == "Buy") opened += trade.qty;
    }
    if (!book.last_error().empty() || book.signal_position != 0.0 || opened != kUnits) {
        std::fprintf(stderr,
                     "NOT COMPARED: error '%s' expected '', "
                     "position at the signal %.17g expected 0, "
                     "contracts opened %.17g expected %.17g\n",
                     book.last_error().c_str(), book.signal_position, opened, kUnits);
        return 1;
    }

    const char* const gate = " (on the reported run its absence fails qty_ok on a later group)";
    int calls = 0, script_closes = 0, leg_fills = 0;
    double called_units = 0.0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const Trade trade = book.get_trade(i);
        if (trade.exit_id == "Risk") ++leg_fills;
        if (trade.entry_id != "Buy") continue;
        expect("long entry time", trade.entry_time == at(kEntryBar), true);
        expect("long entry price (the open, the bar's high)", trade.entry_price, kOpen);
        if (trade.exit_comment == "Margin call") {
            ++calls;
            called_units += trade.qty;
            expect("call on the entry bar", trade.exit_time == at(kEntryBar), true);
            expect("call price (the bar's low, the first path point away from the fill)",
                   trade.exit_price, kLow);
        } else {
            ++script_closes;
            expect("script close reason", trade.exit_comment == "sell", true);
            expect("script close on the next bar", trade.exit_time == at(kCloseBar), true);
            expect("script close price", trade.exit_price, kClose);
            expect("contracts the script closes", trade.qty, kUnits - 1.0);
        }
    }
    char field[160];
    std::snprintf(field, sizeof field, "margin-call slices of the long on its entry bar%s", gate);
    expect(field, calls, 1);
    std::snprintf(field, sizeof field, "contracts called from the long%s", gate);
    expect(field, called_units, 1.0);
    expect("long held at the entry bar's close", book.after_entry_bar, kUnits - 1.0);
    expect("script closes", script_closes, 1);
    expect("exit-leg fills", leg_fills, 0);
    expect("closed trades (called contract, script close)", book.trade_count(), 2);
    expect("position at the end", book.position(), 0.0);

    std::fprintf(stderr, "case 7 fee long: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
