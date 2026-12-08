/*
 * test_issue_1302_gapped_sell_limit_rounded_size.cpp -- #1302: a resting
 * strategy.entry limit off the tick is rounded to the tick (a buy limit down,
 * a sell limit up) before it is sized and filled. The issue states:
 * qty = floor(percent x strategy.equity at placement / rounded limit) to the
 * quantity step, a limit filled without a gap fills at the rounded limit, and
 * a gapped fill is still sized on the rounded limit, not on the open.
 *
 * Rows H1 (buy, filled on a touch), H1s (sell, filled on a touch) and H2 (buy,
 * filled at a gapped open) of test_percent_limit_placement_fit assert those
 * cases. The issue states the gapped-fill rule without naming a side; this row
 * applies it to a sell limit, the one side no row covers: an unmeasured
 * extension of the issue's rule.
 *
 * Engine-only: no TradingView side.
 * Every bar and price here is invented.
 */

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

Bar bar(int index, double open, double high, double low, double close) {
    constexpr std::int64_t start = 1'262'304'000'000LL;  // an invented UTC midnight
    return {open, high, low, close, 1000.0, start + 60'000LL * index};
}

Bar flat(int index, double price) { return bar(index, price, price, price, price); }

// A sell limit called once at bar 0; everything is closed at the close of
// bar 2, which fills at the open of bar 3.
class SellLimit final : public source::PineStrategyHost {
public:
    SellLimit(double capital, double tick, double percent, double limit) : limit_(limit) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = percent;
        config.margin_long = config.margin_short = 100.0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 2) {
            strategy_close_all();
            return;
        }
        if (index == 0) strategy_entry("S", false, limit_);
    }

private:
    double limit_;
};

}  // namespace

int main() {
    // Capital 30000 at 40 % gives 12000 to spend; the tick is 0.05. The sell
    // limit 24.325 is half a tick between 24.30 and 24.35 and rests above the
    // bar-0 close 24.00. A sell limit rounds up, to 24.35. Bar 1 gaps up and
    // opens at 24.60, above the rounded limit, so the sell fills at that open.
    // Sized on the rounded limit: floor(12000 / 24.35) = 492. The raw limit
    // would give floor(12000 / 24.325) = 493, the lower tick 24.30
    // floor(12000 / 24.30) = 493, and the open floor(12000 / 24.60) = 487.
    const std::vector<Bar> bars{flat(0, 24.00), bar(1, 24.60, 24.70, 24.50, 24.55),
                                flat(2, 24.55), flat(3, 24.55)};
    SellLimit strategy(30'000.0, 0.05, 40.0, 24.325);
    strategy.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()) {
        std::printf("FAIL #1302 gapped sell limit: the run did not complete: status %d error '%s'\n",
                    strategy.last_run_status(), strategy.last_error().c_str());
        return 1;
    }
    const std::size_t count = strategy.closed_trade_count();
    for (std::size_t i = 0; i < count; ++i) {
        const Trade trade = strategy.get_trade(static_cast<int>(i));
        std::printf("#1302 trade %zu: long %d entry bar %d entry price %.17g qty %.17g\n", i,
                    trade.is_long ? 1 : 0, trade.entry_bar_index, trade.entry_price, trade.qty);
    }
    bool ok = count == 1 && strategy.live_position_size() == 0.0;
    if (count == 1) {
        const Trade trade = strategy.get_trade(0);
        ok = ok && !trade.is_long && trade.entry_bar_index == 1
            && std::abs(trade.entry_price - 24.60) < 1e-9 && trade.qty == 492.0;
    }
    std::printf("%s #1302 gapped sell limit: one short entered at the bar-1 open 24.60, "
                "sized on the rounded limit 24.35 to 492 units (not 487 on the open, "
                "not 493 on the raw limit)\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
