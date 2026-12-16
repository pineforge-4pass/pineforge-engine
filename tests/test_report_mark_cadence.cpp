#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000;
constexpr std::array<double, 6> closes{100, 90, 102, 108, 96, 105};

class Host final : public source::PineStrategyHost {
public:
    Host() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 100;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        config.pyramiding = 2;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    void on_source_bar(const Bar& bar) override {
        // Sample the open lots at calculation time, before any close fills.
        profits.push_back(open_profit(bar.close));
        if (pine_bar_index() == 0) strategy_entry("first", true);
        if (pine_bar_index() == 2) strategy_entry("second", true);
    }

    std::vector<double> profits;
};
} // namespace

int main() {
    std::vector<Bar> bars;
    for (const double price : closes)
        bars.push_back({price, price, price, price, 1, static_cast<std::int64_t>(bars.size()) * hour});
    Host host;
    host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    // Derived from rule 3 (machine play); no TradingView reading
    // One calculation per close. Both 100-unit orders fill after their call.
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.script_bars_processed() != 6 || host.profits.size() != closes.size()
        || host.live_position_size() != 200) {
        std::cerr << "NOT COMPARED: status " << host.last_run_status() << "/0, error '"
                  << host.last_error() << "'/'', bars " << host.script_bars_processed()
                  << "/6, calculations " << host.profits.size() << '/' << closes.size()
                  << ", units " << host.live_position_size() << "/200\n";
        return 1;
    }
    // Derived from rule 17 (machine play); no TradingView reading
    // PROBE: On six flat hourly bars at 100, 90, 102, 108, 96, 105 from 0 ms UTC, start with 100000, point value 1, tick 0.01 and a 0.1% fee. Buy 100 at closes 0 and 2 without exiting. How many report marks appear, in what order, and what are the timestamp, equity and open profit at each, including the last with both lots open? What are the peak, trough, maximum drawdown and maximum runup?
    // First 100 units at 100, then 200 at an average of 101. Commission
    // reduces equity, not the gross value of the open lots.
    constexpr std::array<double, 6> expected{0, -1000, 200, 1400, -1000, 800};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (host.profits[i] != expected[i]) {
            std::cerr << std::setprecision(17) << "FAIL: open profit at close " << i
                      << " got " << host.profits[i] << ", expected " << expected[i] << '\n';
            return 1;
        }
    }
    return 0;
}
