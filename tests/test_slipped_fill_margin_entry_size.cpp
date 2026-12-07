/*
 * test_slipped_fill_margin_entry_size.cpp -- a long opened from flat by a
 * market entry at the next bar's opening print, at full margin with a
 * non-unit point value, a percent commission and slippage, sized at 100 % of
 * equity. When the open gaps one tick against the long, the gross cost of
 * the fill still fits the equity, but the paid entry commission leaves the
 * long short of margin at its fill. TradingView fills the long and calls the
 * shortfall at that fill, on that bar (a measured run of this shape: a long
 * of 16 from flat, one contract called on its entry bar, 15 go on). The
 * entry-bar check of a long opened from flat must not depend on slippage.
 *
 * Point value 50, tick 1, slippage 1 tick, commission 0.1 %, margin 100 %,
 * capital 1002100, signal close 1000:
 *   - the long is sized at the close plus one tick, 1001:
 *     floor(1002100 / (1001 * 50 * 1.001)) = floor(20.002) = 20;
 * S1 (red before the fix): the next bar opens at 1001, one tick above the
 *     close, so the long fills at 1002. Gross cost 20 * 1002 * 50 = 1002000
 *     fits 1002100; the commission 1002 leaves 1001098, 902 short of the
 *     margin 1002000, under one contract's margin of 1002 * 50 = 50100: one
 *     contract is called on the fill bar and 19 go on.
 * G1 (guard): the next bar opens at the close, 1000, so the long fills at
 *     1001, its sizing price: cost 1001000 plus commission 1001 is under
 *     1002100. No call; 20 go on.
 * G2 (guard): the next bar opens one tick below the close, 999, so the long
 *     fills at 1000: cost 1000000 plus commission 1000 is under 1002100. No
 *     call; 20 go on.
 */

#include "l8d_twin_support.hpp"

#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

constexpr double kCapital = 1'002'100.0;
constexpr double kSignal = 1000.0;  // Every close before the fill bar.
constexpr double kSized = 20.0;     // floor(1002100 / (1001 * 50 * 1.001)).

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
    // The rule measured on TradingView on a run of this shape; the numbers are owned.
    check("S1 slipped long over margin at its fill is called on the fill bar", kSignal + 1.0, 1.0);
    // Guards: the same sizing where the fill money is covered.
    check("G1 open at the close: the fill is the sizing price, no call", kSignal, 0.0);
    check("G2 open below the close: no call", kSignal - 1.0, 0.0);
    return failures == 0 ? 0 : 1;
}
