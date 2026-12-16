#include <pineforge/source/pine_strategy_host.hpp>

#include <iomanip>
#include <iostream>

namespace {
constexpr double kDeclaredTick = 0.1;

class Strategy final : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const pineforge::Bar&) override {}

    bool check(double price, double expected_accounting, double expected_round) const {
        const double tick = price_tick_at(price);
        const double booked = accounting_price(price);
        const double rounded = round_to_mintick(price);
        if (tick == kDeclaredTick && syminfo_mintick_ == tick &&
            booked == expected_accounting && rounded == expected_round)
            return true;

        std::cerr << std::setprecision(17) << "price " << price
                  << ", banded " << !price_tick_table().empty()
                  << ": tick " << tick << ", script tick " << syminfo_mintick_
                  << " (expected " << kDeclaredTick << "), accounting " << booked
                  << " (expected " << expected_accounting << "), rounded " << rounded
                  << " (expected " << expected_round << ")\n";
        return false;
    }

    bool check_prices() const {
        // Accounting uses the tick product on the grid and keeps off-grid prices.
        return check(0.3, 3 * kDeclaredTick, 3 * kDeclaredTick) &&
               check(1.0, 1.0, 1.0) &&
               check(1.25, 1.25, 13 * kDeclaredTick) &&
               check(2.14, 2.14, 21 * kDeclaredTick);
    }
};

bool check_default_tick_slippage() {
    struct MarketEntry final : pineforge::source::PineStrategyHost {
        MarketEntry() {
            pineforge::source::PineStrategyConfig config;
            config.slippage = 2;
            configure_pine_strategy(config);
        }
        void on_source_bar(const pineforge::Bar&) override {
            if (pine_bar_index() == 0) strategy_entry("buy", true);
        }
    } strategy;
    constexpr double open = 1.25;
    const pineforge::Bar bars[] = {
        {1.20, 1.20, 1.20, 1.20, 1, 60000},
        {open, open, open, open, 1, 120000},
    };
    strategy.run(bars, 2, "1", "1");
    if (!strategy.last_error().empty()) {
        std::cerr << "NOT COMPARED: expected a successful run, got " << strategy.last_error() << '\n';
        return false;
    }
    const auto lots = strategy.native_open_lots(open);
    if (lots.size() != 1) {
        std::cerr << "NOT COMPARED: expected one open lot, got " << lots.size() << '\n';
        return false;
    }
    constexpr double expected = open + 2 * 0.01;
    if (lots.front().entry_price == expected) return true;
    std::cerr << std::setprecision(17) << "default tick: expected market fill " << expected
              << ", got " << lots.front().entry_price << '\n';
    return false;
}
}  // namespace

int main() {
    if (!check_default_tick_slippage()) return 1;

    // Derived from rule 1 (machine play); no TradingView reading
    constexpr double tick = 0.010000005;
    const double grid = pineforge::internal::nearest_grid_price(1.0, tick);
    const double booked = pineforge::internal::accounting_price(1.0, tick);
    if (grid != 100 * tick || booked != 1.0) {
        std::cerr << std::setprecision(17) << "expected tick product " << 100 * tick
                  << " and booked price 1, got " << grid << " and " << booked << '\n';
        return 1;
    }
    Strategy strategy;
    strategy.set_syminfo_mintick(kDeclaredTick);
    if (!strategy.check_prices()) return 1;

    // Pine keeps the declared tick, including at the threshold (issue 1189).
    const double thresholds[] = {1.0, 2.0};
    const double ticks[] = {0.125, 0.25, 0.5};
    strategy.set_price_tick_table(thresholds, ticks, 2);
    const auto& table = strategy.price_tick_table();
    if (table.ticks.size() != 3 || table.thresholds.size() != 2) {
        std::cerr << "NOT COMPARED Pine: expected three ticks and two thresholds, got "
                  << table.ticks.size() << " and " << table.thresholds.size() << '\n';
        return 1;
    }
    return strategy.check_prices() ? 0 : 1;
}
