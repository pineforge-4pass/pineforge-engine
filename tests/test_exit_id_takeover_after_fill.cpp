// One exit id called with from_entry and without it, both after the fill: the
// later call takes over the lot's one exit of that id.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Host final : source::PineStrategyHost {
    const char* first;
    const char* later;
    int waiting = -1;

    Host(const char* first_from, const char* later_from) : first(first_from), later(later_from) {
        source::PineStrategyConfig config;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("A", true, none, none, 4);
        // The entry has filled. A stop at 98, then the same id with a stop at 95.
        if (index == 1) strategy_exit("X", first, none, 98);
        if (index == 2) {
            strategy_exit("X", later, none, 95);
            waiting = pending_order_count();
        }
    }
};

bool row(const char* name, const char* first_from, const char* later_from) {
    Host host(first_from, later_from);
    // Bar 3 falls to 97: it reaches 98, not 95. Bar 4 falls to 94.
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000},
                        {100, 100, 100, 100, 1, 120000},
                        {100, 100, 100, 100, 1, 180000},
                        {100, 100, 97, 100, 1, 240000},
                        {100, 100, 94, 94, 1, 300000}};
    host.run(bars, 5, "1", "1");

    bool ok = host.last_error().empty() && host.waiting == 1 && host.trade_count() == 1
        && host.live_position_size() == 0;
    if (ok) {
        const Trade sale = host.get_trade(0);
        ok = sale.exit_id == "X" && sale.exit_price == 95 && sale.exit_bar_index == 4
            && sale.qty == 4;
    }
    if (!ok) {
        std::printf("%s: expected 1 stop waiting and one sale of 4 at 95 on bar 4; got %d "
                    "waiting, %d sales, %g held (%s)\n",
                    name, host.waiting, host.trade_count(), host.live_position_size(),
                    host.last_error().c_str());
        for (int i = 0; i < host.trade_count(); ++i) {
            const Trade sale = host.get_trade(i);
            std::printf("  sale %g at %g on bar %d\n", sale.qty, sale.exit_price,
                        sale.exit_bar_index);
        }
    }
    return ok;
}
} // namespace

int main() {
    const bool named_first = row("named, then whole", "A", "");
    const bool whole_first = row("whole, then named", "", "A");
    return named_first && whole_first ? 0 : 1;
}
