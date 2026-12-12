#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>

namespace {
using namespace pineforge;

class ShortBook final : public source::PineStrategyHost {
public:
    explicit ShortBook(double step) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 512;
        config.default_qty_value = 8;
        config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("short", false);
    }
};

bool check(double step, double expected) {
    const Bar bars[] = {
        {64, 64, 64, 64, 1, 60'000},
        {64, 64, 64, 64, 1, 120'000},
        {65, 65, 65, 65, 1, 180'000},
    };
    ShortBook book(step);
    book.run(bars, 3, "1", "1");
    if (!book.last_error().empty() || book.trade_count() != 1) {
        std::fprintf(stderr, "step %g NOT COMPARED: expected one trade and no error, got %d and '%s'\n",
                     step, book.trade_count(), book.last_error().c_str());
        return false;
    }
    const auto call = book.get_trade(0);
    if (call.exit_comment != "Margin call" || call.exit_bar_index != 2 || call.exit_price != 65
        || std::abs(call.qty - expected) > 1e-12
        || std::abs(book.live_position_size() - (expected - 8)) > 1e-12) {
        std::fprintf(stderr, "step %g FAIL: expected call %.17g at 65 on bar 2, position %.17g; "
                     "got '%s' %.17g at %.17g on bar %d, position %.17g\n",
                     step, expected, expected - 8, call.exit_comment.c_str(), call.qty,
                     call.exit_price, call.exit_bar_index, book.live_position_size());
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Derived, not measured: no TradingView reading has these quantity steps.
    // Eight short at 64 need 520 at the gap against 504 equity. The restore
    // of 16/65 covers three sixteenths but no quarter. Multiply only after
    // truncation, and take one unit only when no whole step fits.
    bool ok = check(1.0 / 16, 0.75);
    ok &= check(0.25, 1);
    ok &= check(0, 64.0 / 65);
    return ok ? 0 : 1;
}
