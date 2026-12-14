// #632: Reusing E for a reversal must not carry the long's exit to the short.
// Recorded on TradingView (capture xtn1 / xtn0, round 8) on a 15-minute chart.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

// The tape starts at bar 1. Bar 0 is a flat setup bar for submitting E.
// Only OHLC and time were recorded; volume is unused.
constexpr Bar bars[] = {
    {2834.82, 2834.82, 2834.82, 2834.82, 1, 1'764'549'900'000},
    {2834.82, 2859.50, 2832.04, 2847.31, 1, 1'764'550'800'000},
    {2847.32, 2857.55, 2840.71, 2845.62, 1, 1'764'551'700'000},
    {2845.62, 2857.14, 2841.01, 2849.81, 1, 1'764'552'600'000},
    {2849.80, 2855.00, 2845.60, 2849.42, 1, 1'764'553'500'000},
    {2849.42, 2872.99, 2846.11, 2865.71, 1, 1'764'554'400'000},
    {2865.71, 2867.73, 2852.31, 2852.31, 1, 1'764'555'300'000},
    {2852.30, 2861.76, 2824.60, 2850.67, 1, 1'764'556'200'000},
};

struct Fill {
    int bar;
    std::string id;
    double size, price;
};

struct Reversal final : source::PineStrategyHost {
    explicit Reversal(bool turn) : reverse(turn) {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.0001);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        const double position = signed_position_size();
        if (bar == 0) strategy_entry("E", true, omitted, omitted, 2, "long");
        if (bar == 1 && position == 2) {
            strategy_exit("X", "E", omitted, omitted, omitted, omitted, omitted,
                          100, {}, omitted, {}, 2500, 4000);
        }
        if (bar == 3 && reverse) strategy_entry("E", false, omitted, omitted, 1, "turn");
        if (bar > 0) positions.push_back(position);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        const auto& request = event.request();
        const auto* trade = std::get_if<native_order::Transact>(&request.intent);
        const double size = trade ? std::copysign(event.filled_working, trade->signed_units) : omitted;
        fills.push_back({event.interval_index(), request.label, size, event.resolved_price});
    }

    bool reverse;
    std::vector<double> positions;
    std::vector<Fill> fills;
};

bool check(const char* capture, bool reverse, const Fill& second, const std::array<double, 7>& positions) {
    const std::array<Fill, 2> expected{{{1, "E", 2, 2834.82}, second}};
    Reversal host(reverse);
    host.run(bars, 8, "15", "15");
    if (!host.last_error().empty() || host.fills.size() != expected.size()
        || host.positions.size() != positions.size() || host.trade_count() != 1) {
        std::cerr << capture << " NOT COMPARED: error '" << host.last_error() << "'/'' fills "
                  << host.fills.size() << '/' << expected.size() << " closes "
                  << host.positions.size() << '/' << positions.size() << " closed trades "
                  << host.trade_count() << "/1\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = host.fills[i];
        const auto& e = expected[i];
        if (a.bar != e.bar || a.id != e.id || a.size != e.size || !(std::abs(a.price - e.price) <= 1e-9)) {
            std::cerr << capture << " FAIL fill " << i << " (bar id size price): "
                      << a.bar << ' ' << a.id << ' ' << a.size << ' ' << a.price << " expected "
                      << e.bar << ' ' << e.id << ' ' << e.size << ' ' << e.price << '\n';
            return false;
        }
    }
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (host.positions[i] != positions[i]) {
            std::cerr << capture << " FAIL bar " << i + 1 << " position " << host.positions[i]
                      << " expected " << positions[i] << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    // Recorded on TradingView (capture xtn1 / xtn0, round 8).
    // Bar 5 crosses the old sell target; bar 7 crosses a rebased buy target (2824.80).
    bool ok = check("xtn1", true, {4, "E", -3, 2849.80}, {2, 2, 2, -1, -1, -1, -1});
    ok &= check("xtn0", false, {5, "X", -2, 2859.82}, {2, 2, 2, 2, 0, 0, 0});
    return ok ? 0 : 1;
}
