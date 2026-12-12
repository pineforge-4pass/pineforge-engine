#include "native_calc_timing_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

class MarketCascade final : public source::PineStrategyHost {
public:
    explicit MarketCascade(int limit) : limit_(limit) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.pyramiding = limit;
        configure_pine_strategy(config);
    }

    std::vector<int> fill_bars;
    std::vector<double> fill_prices;

private:
    int limit_;
    int placed_ = 0;

    void on_source_bar(const Bar&) override {
        // As the owned script recorded on TradingView on 2026-12-06, this
        // sends on any calculation once the last order has filled, the
        // bar's closing calculation included.
        if (placed_ == 0) {
            if (bar_index_ != 0) return;
        } else if (fill_bars.size() != static_cast<std::size_t>(placed_) || placed_ >= limit_) {
            return;
        }
        const double no_price = std::numeric_limits<double>::quiet_NaN();
        strategy_entry(std::to_string(++placed_), true, no_price, no_price, 1.0);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fill_bars.push_back(fill.cursor.point.interval_index);
        fill_prices.push_back(fill.resolved_price);
    }
};

const Bar flat_first_fill_bar{100, 100, 100, 100, 10, 1800000};

void check_cascade(const char* name, int limit, int first_bar, int second_bar,
                   const Bar& first_fill_bar = flat_first_fill_bar,
                   bool check_open_prices = false) {
    l5_fixture::scenario = name;
    const Bar bars[] = {
        {99, 101, 98, 100, 10, 900000},
        first_fill_bar,
        {103, 106, 102, 104, 10, 2700000},
        {105, 107, 104, 106, 10, 3600000},
    };
    MarketCascade strategy(limit);
    strategy.run(bars, 4, "15", "15");
    const auto& fills = strategy.fill_bars;
    if (!strategy.last_error().empty() || fills.size() != static_cast<std::size_t>(limit)) {
        std::fprintf(stderr, "NOT COMPARED [%s]: %d fills expected, %zu returned%s%s\n",
                     name, limit, fills.size(), strategy.last_error().empty() ? "" : ": ",
                     strategy.last_error().c_str());
        CHECK(strategy.last_error().empty() && fills.size() == static_cast<std::size_t>(limit));
        return;
    }
    CHECK(std::count(fills.begin(), fills.end(), 1) == first_bar);
    CHECK(std::count(fills.begin(), fills.end(), 2) == second_bar);
    std::vector<int> expected(first_bar, 1);
    expected.insert(expected.end(), second_bar, 2);
    CHECK(fills == expected);
    if (check_open_prices) {
        std::vector<double> expected_prices(first_bar, bars[1].open);
        expected_prices.insert(expected_prices.end(), second_bar, bars[2].open);
        const auto& prices = strategy.fill_prices;
        CHECK(std::equal(prices.begin(), prices.end(), expected_prices.begin(),
                         expected_prices.end(), l5_fixture::same));
    }
}
}  // namespace

int main() {
    // derived from the rule, not measured; the old value cites no TradingView reading
    // Four stretches still fit four fills, even on a flat bar.
    check_cascade("three entries", 3, 3, 0);
    check_cascade("five entries", 5, 4, 1);
    // Measured on TradingView with an owned script (2026-12-06) of seven
    // entries: four fill on the bar, the others on the next one.
    check_cascade("C6: six entries", 6, 4, 2, flat_first_fill_bar, true);
    // derived from the rule, not measured; the old value cites no TradingView reading
    check_cascade("eight entries", 8, 4, 4);
    check_cascade("one entry", 1, 1, 0);

    const Bar inside_open{100, 102, 98, 101, 10, 1800000};
    check_cascade("five entries with the open between extremes", 5, 4, 1, inside_open);
    check_cascade("eight entries with the open between extremes", 8, 4, 4, inside_open);

    const Bar open_at_high{102, 102, 98, 100, 10, 1800000};
    check_cascade("five entries with the open at the high", 5, 4, 1, open_at_high);
    check_cascade("eight entries with the open at the high", 8, 4, 4, open_at_high);
    return l5_fixture::failures == 0 ? 0 : 1;
}
