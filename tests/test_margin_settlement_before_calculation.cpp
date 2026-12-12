#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

class Book final : public source::PineStrategyHost {
public:
    Book() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 502;
        config.default_qty_value = 10;
        config.margin_long = 50;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 30;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.opened_units != 0) opened = fill.opened_units;
        if (fill.interval_index() == 1 && fill.closed_units > 0)
            calls.push_back(fill.cursor.point.path_phase);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("long", true);
        if (pine_bar_index() == 1) {
            seen_units = live_position_size();
            seen_trades = trade_count();
            strategy_close_all();
        }
    }

    double opened = 0;
    double seen_units = 0;
    int seen_trades = -1;
    std::vector<NativePathPhase> calls;
};
} // namespace

int main() {
    // Derived, not measured: no TradingView reading has two calls at one price.
    // The call found at the open trades as the path leaves it for the low, and
    // the one found at the low as the path leaves it for the high.
    // The entry pays 30, leaving 472 against 500. The first sale leaves
    // 442 against 450. The next point has the same price but the second
    // sale leaves 412 against 400, so the script should see eight units.
    const pineforge::Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, 100, 100, 100, 1, 180'000},
    };
    Book book;
    book.run(bars, 3, "1", "1");
    if (!book.last_error().empty() || book.opened != 10 || book.script_bars_processed() != 3) {
        std::fprintf(stderr, "NOT COMPARED: expected no error, ten opened and three bars; "
                     "got '%s', %g and %lld\n", book.last_error().c_str(), book.opened,
                     static_cast<long long>(book.script_bars_processed()));
        return 1;
    }
    if (book.seen_trades != 2 || book.seen_units != 8 || book.trade_count() != 3) {
        std::fprintf(stderr, "FAIL: script saw %d trades and %g units, expected 2 and 8; "
                     "final trades %d expected 3; details NOT COMPARED\n",
                     book.seen_trades, book.seen_units, book.trade_count());
        return 1;
    }
    const auto first = book.get_trade(0), second = book.get_trade(1), rest = book.get_trade(2);
    if (book.calls.size() != 2 || book.calls[0] != pineforge::NativePathPhase::Low
        || book.calls[1] != pineforge::NativePathPhase::High
        || first.exit_comment != "Margin call" || second.exit_comment != "Margin call"
        || first.qty != 1 || second.qty != 1 || rest.qty != 8 || rest.exit_bar_index != 2
        || book.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL: expected one unit toward the low and one toward the high, "
                     "then eight on bar 2; got '%s' %g, '%s' %g, %g on bar %d; position %g\n",
                     first.exit_comment.c_str(), first.qty, second.exit_comment.c_str(),
                     second.qty, rest.qty, rest.exit_bar_index, book.live_position_size());
        return 1;
    }
    return 0;
}
