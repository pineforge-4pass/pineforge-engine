#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct Fill {
    std::string label;
    int bar;
    double price, closed, opened;
};

struct StopPair final : source::PineStrategyHost {
    explicit StopPair(double distance) : d(distance) {
        source::PineStrategyConfig config;
        config.initial_capital = 2000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 30;
        config.pyramiding = 2;
        config.slippage = 1;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.25);
    }

    void on_source_bar(const Bar& bar) override {
        last = pine_bar_index();
        if (last == 0) strategy_entry("held", d < 0, omitted, omitted, 2.5);
        if (last == 1) {
            strategy_entry("near", d > 0, omitted, bar.close + d);
            strategy_entry("far", d > 0, omitted, bar.close + 2 * d);
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back({event.request().label, event.interval_index(), event.resolved_price,
                         event.closed_units, event.opened_units});
    }

    double d;
    int last = -1;
    std::vector<Fill> fills;
};

bool check(double distance, Bar crossing, const std::array<Fill, 3>& expected, double position) {
    // Minute 32 starts a new two-minute bar. A jump to the extreme and a
    // move through both stops give the same 15-minute OHLC on each side.
    std::array<Bar, 45> minutes{};
    for (int i = 0; i < 45; ++i) {
        const double price = i < 32 ? 100 : crossing.close;
        minutes[i] = {price, price, price, price, 1, 1'704'067'200'000LL + i * 60'000};
    }
    crossing.timestamp = minutes[32].timestamp;
    minutes[32] = crossing;
    StopPair host(distance);
    host.run(minutes.data(), static_cast<int>(minutes.size()), "1", "15", true);
    const auto& fills = host.fills;
    // Derived from recorded rules 4, 6, 13, 15, 16 (order model v5); reading pending
    if (!host.last_error().empty() || host.last != 2 || fills.size() != expected.size()
        || host.trade_count() != 1) {
        std::cerr << "NOT COMPARED d=" << distance << " open=" << crossing.open
                  << ": error '" << host.last_error() << "'/'' last bar " << host.last
                  << "/2 fills " << fills.size() << '/' << expected.size()
                  << " closed trades " << host.trade_count() << "/1\n";
        return false;
    }
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& a = fills[i];
        const auto& e = expected[i];
        if (a.label != e.label || a.bar != e.bar || a.price != e.price
            || a.closed != e.closed || a.opened != e.opened) {
            std::cerr << "FAIL fill " << i << " (label bar price closed opened): "
                      << a.label << ' ' << a.bar << ' ' << a.price << ' ' << a.closed << ' ' << a.opened
                      << " expected " << e.label << ' ' << e.bar << ' ' << e.price << ' '
                      << e.closed << ' ' << e.opened << '\n';
            return false;
        }
    }
    const auto trade = host.get_trade(0);
    if (trade.entry_id != expected[0].label || trade.exit_id != expected[1].label
        || trade.qty != expected[1].closed || host.live_position_size() != position) {
        std::cerr << "FAIL " << trade.entry_id << " -> " << trade.exit_id << " qty " << trade.qty
                  << " position " << host.live_position_size() << " expected held -> "
                  << expected[1].label << " qty " << expected[1].closed << " position " << position << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    // Derived from recorded rules 1, 4, 6, 13, 15, 16, 17, 18 (order model v5); reading pending
    // The slipped seed loses 2.50 by placement. Each stop spends 30% of
    // 1997.50 = 599.25. At 105 and 109 that buys 5.50 and 5.25 in quarters.
    // Both carry 2.50; only the first to trade needs it to cover the seed.
    bool ok = check(4, {100, 112, 100, 112, 1, 0},
                    {{{"held", 1, 99, 0, -2.5}, {"near", 2, 105, 2.5, 5.5},
                      {"far", 2, 109, 0, 7.75}}}, 13.25);
    // Derived from recorded rules 1, 4, 6, 13, 18 (order model v5); reading pending
    // Jump through both: the harder stop wins but neither resizes at 113.
    ok &= check(4, {112, 112, 112, 112, 1, 0},
                {{{"held", 1, 99, 0, -2.5}, {"far", 2, 113, 2.5, 5.25},
                  {"near", 2, 113, 0, 8}}}, 13.25);
    // Derived from recorded rules 1, 4, 6, 13, 15, 16, 17, 18 (order model v5); reading pending
    // On the sell side 599.25 at 95 and 91 gives 6.25 and 6.50.
    ok &= check(-4, {100, 100, 88, 88, 1, 0},
                {{{"held", 1, 101, 0, 2.5}, {"near", 2, 95, 2.5, -6.25},
                  {"far", 2, 91, 0, -9}}}, -15.25);
    // Derived from recorded rules 1, 4, 6, 13, 18 (order model v5); reading pending
    ok &= check(-4, {88, 88, 88, 88, 1, 0},
                {{{"held", 1, 101, 0, 2.5}, {"far", 2, 87, 2.5, -6.5},
                  {"near", 2, 87, 0, -8.75}}}, -15.25);
    return ok ? 0 : 1;
}
