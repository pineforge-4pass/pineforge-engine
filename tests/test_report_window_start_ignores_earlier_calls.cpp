#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Script final : source::PineStrategyHost {
    Script() {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    double first_position = none;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 1) {
            strategy_entry("earlier buy", true, none, none, 2);
            strategy_entry("earlier sell", false, none, none, 3);
        }
        if (pine_bar_index() == 2) {
            first_position = signed_position_size();
            strategy_entry("inside", true, none, none, 4);
        }
        if (pine_bar_index() == 3) strategy_close("inside");
    }
};
} // namespace

int main() {
    using namespace pineforge;
    // docs/order-machine.md, rule 25 (recorded on TradingView): the two earlier calls must precede 00:00 UTC.
    constexpr std::array<Bar, 5> bars{{
        {19, 20, 18, 19, 1, 1704067080000LL},
        {23, 24, 22, 23, 1, 1704067140000LL},
        {29, 30, 28, 29, 1, 1704067200000LL},
        {32, 33, 31, 32, 1, 1704067260000LL},
        {37, 38, 36, 37, 1, 1704067320000LL},
    }};
    Script script;
    auto* handle = static_cast<BacktestEngine*>(&script);
    const pf_selected_window_config_v1 window{
        sizeof window, 1, bars[2].timestamp, bars.back().timestamp + 60'000};
    const int setup = strategy_set_selected_window_v1(handle, &window);
    if (setup != 0) {
        std::cerr << "NOT COMPARED: set window status " << setup << "/0\n";
        return 2;
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    const int status = strategy_selected_window_counts_v1(handle, &counts);
    if (status != 0 || !script.last_error().empty() ||
        counts.preroll_script_bars != 2 || counts.window_script_bars != 3) {
        std::cerr << "NOT COMPARED: counts status " << status << "/0, error ["
                  << script.last_error() << "]/[], earlier bars " << counts.preroll_script_bars
                  << "/2, window bars " << counts.window_script_bars << "/3\n";
        return 2;
    }
    if (script.first_position != 0 || script.report_trade_count() != 1) {
        std::cerr << "FAIL: first position " << script.first_position << "/0, report trades "
                  << script.report_trade_count() << "/1; trade details NOT COMPARED\n";
        return 1;
    }
    const Trade trade = script.get_report_trade(0);
    if (!trade.is_long || trade.entry_id != "inside" || trade.qty != 4 ||
        trade.entry_bar_index != 3 || trade.entry_time != bars[3].timestamp ||
        trade.entry_price != bars[3].open || trade.exit_bar_index != 4 ||
        trade.exit_time != bars[4].timestamp || trade.exit_price != bars[4].open ||
        script.closed_trade_close_cause(0) != static_cast<int>(execution::CloseCause::Script) ||
        trade.open_at_end || script.live_position_size() != 0) {
        std::cerr << "FAIL: expected the inside buy of four at 32 and its close at 37; got "
                  << trade.entry_id << " qty " << trade.qty << " at " << trade.entry_price
                  << " to " << trade.exit_price << ", position " << script.live_position_size() << '\n';
        return 1;
    }
    std::cout << "PASS: flat at the first open, four bought at 32 and closed at 37\n";
}
