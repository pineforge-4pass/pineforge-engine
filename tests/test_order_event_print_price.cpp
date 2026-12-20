#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <limits>
#include <variant>

namespace {
using namespace pineforge;

struct Bid final : source::PineStrategyHost {
    Bid() {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        strategy_entry("held", false, none, none, 1);
        strategy_exit("trail", "held", none, none, none, 2, 46);
        strategy_order("bid", true, 1, 46);
    }
};
}

int main() {
    Bid host;
    const Bar warm{51, 53, 50, 52, 4, 86400000};
    assert(host.stream_begin(&warm, 1, "1", "1"));
    assert(host.stream_push_tick({86460001, 1, 51, 1}));
    // The trail's first halt is on tick 46. The print that reached it is not.
    assert(host.stream_push_tick({86460002, 2, 46.25, 1}));
    int fills = 0;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*row.command)) {
            if (fill->request().label != "bid") continue;
            ++fills;
            assert(fill->cursor.point.provenance == NativePriceProvenance::ObservedPrint);
            assert(fill->raw_price == 46.25 && fill->resolved_price == 46);
        }
    }
    assert(fills == 1 && host.closed_trade_count() == 1 && host.closed_trade(0).exit_price == 46);
    assert(host.stream_end(false));
}
