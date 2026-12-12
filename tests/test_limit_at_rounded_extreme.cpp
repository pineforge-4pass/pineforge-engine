// A limit exit set to the entry bar's own high or low, rounded to the tick.
//
// With calc_on_order_fills a stop entry fills inside a bar. The script runs on
// that fill and places its exit limit at the bar's high (a short: its low),
// rounded to the tick.
//
// Recorded on TradingView with an owned script of this shape on two US stock
// charts (15 minutes, trades from April 2025 to April 2026): such exits fill on
// the entry's bar at the rounded high or low, beyond the entry price or equal to
// it. Derived, not measured: the raw high or low of those bars lies just short of
// the tick, and the limit is tested against the rounded bar. The prices below are
// invented.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {

using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

int failures = 0;

bool near(double left, double right) { return std::fabs(left - right) <= 1e-9; }

Bar minute_bar(int index, double open, double high, double low, double close) {
    Bar bar;
    bar.open = open; bar.high = high; bar.low = low; bar.close = close;
    bar.volume = 100.0; bar.timestamp = std::int64_t{60'000} * (index + 1);
    return bar;
}

class Host final : public source::PineStrategyHost {
public:
    // `beyond` moves the limit away from the rounded extreme, in price.
    Host(bool is_long, double stop, double beyond)
        : long_(is_long), stop_(stop), beyond_(beyond) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.calc_on_order_fills = true;
        config.process_orders_on_close = false;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) strategy_entry("E", long_, kNaN, stop_);
        if (signed_position_size() == 0.0) return;
        if (std::isnan(limit))
            limit = tick_grid_price(tick_grid_price(long_ ? bar.high : bar.low) + beyond_);
        strategy_exit("X", "E", limit, kNaN);
    }

    double size() const { return signed_position_size(); }
    double limit = kNaN;

private:
    bool long_;
    double stop_;
    double beyond_;
};

struct Row {
    const char* name;
    bool is_long;
    double stop;
    Bar entry_bar;
    double beyond;
    double limit;  // the level the script must have computed
    bool fills;
};

void check(const Row& row) {
    const double side = row.is_long ? 1.0 : -1.0;
    // The last bar stays well short of every limit.
    const double quiet = 10.00 - side * 0.05;
    const std::vector<Bar> bars{
        minute_bar(0, 10.00, 10.01, 9.99, 10.00),
        row.entry_bar,
        minute_bar(2, quiet, quiet + 0.01, quiet - 0.01, quiet),
    };
    Host host(row.is_long, row.stop, row.beyond);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (!host.last_error().empty() || !near(host.limit, row.limit)) {
        ++failures;
        std::printf("%s NOT COMPARED: error '%s' expected ''; limit %.17g expected %.17g\n",
                    row.name, host.last_error().c_str(), host.limit, row.limit);
        return;
    }
    const int trades = row.fills ? 1 : 0;
    const double size = row.fills ? 0.0 : side;
    if (host.trade_count() != trades || host.size() != size) {
        ++failures;
        std::printf("%s FAIL: trades %d expected %d; final size %g expected %g\n",
                    row.name, host.trade_count(), trades, host.size(), size);
        return;
    }
    if (!row.fills) return;
    const Trade trade = host.get_trade(0);
    // An open past the stop fills the entry there, rounded to the tick.
    const double open = std::round(row.entry_bar.open * 100.0) / 100.0;
    const double entry = row.is_long ? std::max(row.stop, open) : std::min(row.stop, open);
    if (trade.entry_bar_index != 1 || trade.exit_bar_index != 1
        || !near(trade.entry_price, entry) || !near(trade.exit_price, row.limit)) {
        ++failures;
        std::printf("%s FAIL: entry bar %d price %.17g expected 1, %.17g; "
                    "exit bar %d price %.17g expected 1, %.17g\n",
                    row.name, trade.entry_bar_index, trade.entry_price, entry,
                    trade.exit_bar_index, trade.exit_price, row.limit);
    }
}

}  // namespace

int main() {
    // The raw extreme is short of its tick: 10.068 gives 10.07, 9.932 gives 9.93.
    check({"long, high first", true, 10.03,
           minute_bar(1, 10.00, 10.068, 9.90, 9.95), 0.0, 10.07, true});
    check({"long, low first", true, 10.03,
           minute_bar(1, 10.00, 10.068, 9.95, 10.00), 0.0, 10.07, true});
    check({"short, low first", false, 9.97,
           minute_bar(1, 10.00, 10.10, 9.932, 10.05), 0.0, 9.93, true});
    check({"short, high first", false, 9.97,
           minute_bar(1, 10.00, 10.05, 9.932, 10.00), 0.0, 9.93, true});
    // The limit equals the entry price.
    check({"long, same price", true, 10.07,
           minute_bar(1, 10.00, 10.068, 9.90, 9.95), 0.0, 10.07, true});
    check({"short, same price", false, 9.93,
           minute_bar(1, 10.00, 10.10, 9.932, 10.05), 0.0, 9.93, true});
    // Derived, not measured: the bar opens at its high (a short: its low), so
    // the entry fills at the price the limit then names.
    check({"long, opens at its high", true, 10.03,
           minute_bar(1, 10.068, 10.068, 9.90, 9.95), 0.0, 10.07, true});
    check({"short, opens at its low", false, 9.97,
           minute_bar(1, 9.932, 10.10, 9.932, 10.05), 0.0, 9.93, true});
    // Control: the raw extreme is beyond its tick.
    check({"long, past the tick", true, 10.03,
           minute_bar(1, 10.00, 10.063, 9.90, 9.95), 0.0, 10.06, true});
    check({"short, past the tick", false, 9.97,
           minute_bar(1, 10.00, 10.10, 9.937, 10.05), 0.0, 9.94, true});
    // Control: one tick further than the rounded bar reaches.
    check({"long, one tick beyond", true, 10.03,
           minute_bar(1, 10.00, 10.068, 9.90, 9.95), 0.01, 10.08, false});
    check({"short, one tick beyond", false, 9.97,
           minute_bar(1, 10.00, 10.10, 9.932, 10.05), -0.01, 9.92, false});
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
