/*
 * test_slipped_fill_margin_entry_size.cpp -- a long opened from flat by a
 * market entry at the next bar's opening print, at full margin with a
 * non-unit point value, a percent commission and slippage, sized at 100 % of
 * equity. When the open gaps one tick against the long, the gross cost of
 * the fill still fits the equity, but the paid entry commission leaves the
 * long short of margin at its fill. The entry-bar check of a long opened
 * from flat must also run with slippage.
 *
 * No TradingView side: the feed and account values are invented. Only
 * S1 crosses the margin boundary after the entry fee.
 * Point value 50, tick 1, slippage 1 tick, commission 0.1 %, margin 100 %,
 * capital 251100, signal close 500. The signal sizes the long at 501:
 * floor(251100 / (501 * 50 * 1.001)) = 10.
 * S1 (red before the fix): the open at 501 slips to 502. The cost is
 *     10 * 502 * 50 = 251000; the 251 fee leaves equity of 250849,
 *     a shortfall of 151. The fill check calls one contract and leaves nine.
 * G1 (guard): the open at 500 slips to 501. The total cost with its fee
 *     is 250750.50. Equity covers it, so ten remain.
 * G2 (guard): the open at 499 slips to 500. The total cost with its fee
 *     is 250250. Equity covers it, so ten remain.
 */

#include "l8d_twin_support.hpp"

#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kCapital = 251'100.0;
constexpr double kSignal = 500.0;  // Every close before the fill bar.
// expectation corrected: 20 -> 10, because the invented account sizes at 501.
constexpr double kSized = 10.0;

class SlippedEntry final : public source::PineStrategyHost {
public:
    SlippedEntry() {
        auto config = l8d_test::fixed_config(kCapital, 1.0, 1);
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        config.slippage = 1;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(live_position_size());
        if (pine_bar_index() == 2) strategy_entry("Entry", true);
    }

    std::vector<double> positions;
};

int failures = 0;

SymInfo futures_symbol() {
    SymInfo symbol{};
    symbol.type = "futures";
    symbol.pointvalue = 50.0;
    symbol.mintick = 1.0;
    symbol.qty_step = 1.0;
    return symbol;
}

void expect(const char* row, const char* field, double actual, double expected) {
    if (actual == expected) return;
    std::fprintf(stderr, "%s: FAIL %s: %.17g expected %.17g\n", row, field, actual, expected);
    ++failures;
}

// Bars 0 to 2 at the signal price, bars 3 and 4 at next_open. called: the
// contracts a margin call takes on the fill bar.
void check(const char* row, double next_open, double called) {
    const int before = failures;
    SlippedEntry strategy;
    const Bar bars[] = {
        l8d_test::point(kSignal, 60'000),
        l8d_test::point(kSignal, 120'000),
        l8d_test::point(kSignal, 180'000),
        l8d_test::point(next_open, 240'000),
        l8d_test::point(next_open, 300'000),
    };
    strategy.run(bars, 5, "1", "1", {}, futures_symbol());
    if (!strategy.last_error().empty() || strategy.positions.size() != 5) {
        std::fprintf(stderr, "%s: NOT COMPARED: bars %zu expected 5, error '%s' expected ''\n",
                     row, strategy.positions.size(), strategy.last_error().c_str());
        ++failures;
        return;
    }
    expect(row, "order bar", strategy.positions[2], 0.0);
    expect(row, "fill bar", strategy.positions[3], kSized - called);
    expect(row, "last bar", strategy.positions[4], kSized - called);
    const int trades = called > 0.0 ? 1 : 0;
    if (strategy.trade_count() != trades) {
        std::fprintf(stderr, "%s: FAIL trades %d expected %d; trade details NOT COMPARED\n",
                     row, strategy.trade_count(), trades);
        ++failures;
        return;
    }
    if (trades == 1) {
        const auto& call = strategy.get_trade(0);
        expect(row, "called entry id", call.entry_id == "Entry", true);
        expect(row, "call reason", call.exit_comment == "Margin call", true);
        expect(row, "called side", call.is_long, true);
        expect(row, "call size", call.qty, called);
        expect(row, "entry bar", call.entry_bar_index, 3);
        expect(row, "call bar", call.exit_bar_index, 3);
        expect(row, "entry price", call.entry_price, next_open + 1.0);
    }
    std::fprintf(stderr, "%s: %s\n", row, failures == before ? "PASS" : "FAIL");
}

}  // namespace

int main() {
    // No TradingView side: only the fee puts this invented fill over margin.
    check("S1 slipped long over margin at its fill is called on the fill bar", kSignal + 1.0, 1.0);
    // No TradingView side: controls where the slipped fill and fee fit.
    check("G1 open at the close: the fill is the sizing price, no call", kSignal, 0.0);
    check("G2 open below the close: no call", kSignal - 1.0, 0.0);
    return failures == 0 ? 0 : 1;
}
