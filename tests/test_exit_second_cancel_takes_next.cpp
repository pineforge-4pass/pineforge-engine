// Several exits with one id lie on one lot: one strategy.cancel(id) takes
// only the first of them, a second cancel takes the next. An empty id takes none.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Host final : source::PineStrategyHost {
    int before = -1, after_empty = -1, after_one = -1, after_two = -1;

    Host() {
        source::PineStrategyConfig config;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            // Two stops called "guard" wait for the same four units: half of
            // them at 98 for the entry "A", half at 95 for the whole position.
            strategy_entry("A", true, none, none, 4);
            strategy_exit("guard", "A", none, 98, none, none, none, 50);
            strategy_exit("guard", "", none, 95, none, none, none, 50);
        }
        if (pine_bar_index() != 1) return;
        before = pending_order_count();
        // Recorded on TradingView: a cancel with an empty id finds nothing, and the script goes on.
        strategy_cancel("");
        after_empty = pending_order_count();
        strategy_cancel("guard");
        after_one = pending_order_count();
        strategy_cancel("guard");
        after_two = pending_order_count();
    }
};
} // namespace

int main() {
    Host host;
    // The last bar falls to 90, through both stops.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000},
                        {100, 100, 100, 100, 1, 120000},
                        {100, 100, 90, 90, 1, 180000}};
    host.run(bars, 3, "1", "1");

    const bool ok = host.last_error().empty() && host.before == 2 && host.after_empty == 2
        && host.after_one == 1 && host.after_two == 0 && host.closed_trade_count() == 0
        && host.live_position_size() == 4;
    if (!ok)
        std::printf("expected 2, 2, 1, 0 stops, no sale and 4 held; got %d, %d, %d, %d stops, "
                    "%zu sales, %g held (%s)\n",
                    host.before, host.after_empty, host.after_one, host.after_two,
                    host.closed_trade_count(), host.live_position_size(), host.last_error().c_str());
    return ok ? 0 : 1;
}
