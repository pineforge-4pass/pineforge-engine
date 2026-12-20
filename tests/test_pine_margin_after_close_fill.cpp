#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <initializer_list>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

struct Book final : source::PineStrategyHost {
    explicit Book(bool after_fills) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 56;
        config.margin_long = config.margin_short = 50;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = after_fills;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        constexpr double market = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0 && !sent) {
            sent = true;
            strategy_entry("buy", true, market, market, 10);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.definition->origin == native_order::RequestOrigin::KernelLiquidation) {
            ++calls;
            at_low = event.cursor.point.path_phase == NativePathPhase::Low;
        } else {
            ++entries;
            at_close = event.interval_index() == 0 && event.opened_units == 10
                && event.cursor.point.path_phase == NativePathPhase::Close && event.resolved_price == 10;
        }
    }

    bool sent = false, at_close = false, at_low = false;
    int entries = 0, calls = 0;
};

bool check(bool after_fills, double low, double sold) {
    Book book(after_fills);
    const Bar bars[] = {{10, 10, 10, 10, 1, 60'000},
                        {10, 10, low, low, 1, 120'000},
                        {10, 10, 10, 10, 1, 180'000}};
    book.run(bars, 3, "1", "1");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != 3
        || book.entries != 1 || !book.at_close || book.calls != 1 || book.closed_trade_count() != 1) {
        std::cerr << "low " << low << " after fills " << after_fills << " FAIL: status "
                  << book.last_run_status() << "/0 error '" << book.last_error() << "'/'' bars "
                  << book.script_bars_processed() << "/3 entries " << book.entries << "/1 at close "
                  << book.at_close << "/1 calls " << book.calls << "/1 trades "
                  << book.closed_trade_count() << "/1; row NOT COMPARED\n";
        return false;
    }
    const auto row = book.get_report_trade(0);
    if (book.at_low && row.is_long && row.entry_id == "buy" && row.entry_bar_index == 0
        && row.entry_price == 10 && row.exit_bar_index == 1 && row.exit_price == low
        && row.exit_id == "Close position order" && row.exit_comment == "Margin call"
        && row.qty == sold && book.live_position_size() == 10 - sold) return true;
    std::cerr << "low " << low << " after fills " << after_fills << " FAIL: " << row.entry_id
              << " -> " << row.exit_id << " (" << row.exit_comment << ") at low " << book.at_low
              << "/1 bar " << row.exit_bar_index << "/1 price " << row.exit_price << '/' << low
              << " sold " << row.qty << '/' << sold << " left " << book.live_position_size()
              << '/' << 10 - sold << '\n';
    return false;
}
} // namespace

int main() {
    // At the close and the next open, 10 * 10 / 2 = 50 < 56. No order waits.
    // Both restoration amounts are whole units even without a declared step.
    bool ok = true;
    for (bool after_fills : {false, true}) {
        // At 2: equity 56 - 10*8 = -24, need 10. Sell min(10, 4*(10+24)/1) = 10.
        ok &= check(after_fills, 2, 10);
        // At 8: equity 56 - 10*2 = 36, need 40. Sell 4*(40-36)/4 = 4.
        // The six left need 6*8/2 = 24 < 36 at the repeated close.
        ok &= check(after_fills, 8, 4);
    }
    return ok ? 0 : 1;
}
