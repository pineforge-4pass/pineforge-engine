// Both drawdown limits stand. Whichever is reached first blocks later
// orders, regardless of the order of the calls or the units they use.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>

namespace {
using namespace pineforge;

constexpr int attempts = 40;
constexpr int bars_needed = 2 * attempts + 1;
constexpr double price = 100;
constexpr double fee = 50;

struct Limit {
    double amount;
    bool percent;
};

struct Row {
    const char* name;
    Limit first, second;
    int trips;
};

class RoundTrips final : public source::PineStrategyHost {
public:
    explicit RoundTrips(const Row& row) : row_(row) {
        source::PineStrategyConfig config{};
        config.initial_capital = 10'000;
        config.margin_long = config.margin_short = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = fee;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            set_pine_risk_max_drawdown(row_.first.amount, row_.first.percent);
            set_pine_risk_max_drawdown(row_.second.amount, row_.second.percent);
        }
        ++callbacks;
        if (bar >= 2 * row_.trips && first_bad_bar < 0 &&
            (physical_position().lot_count != 0 || fills() != 2u * row_.trips))
            first_bad_bar = bar;

        // Keep asking even after the limit. Each order fills at the next open.
        if (bar < 2 * attempts) {
            const bool buy = bar % 2 == 0;
            strategy_order(buy ? "buy" : "sell", buy, 1);
        }
    }

    std::uint64_t fills() const { return broker_fill_event_seq_; }
    int callbacks = 0;
    int first_bad_bar = -1;

private:
    const Row& row_;
};

bool check(const Row& row) {
    std::array<Bar, bars_needed> bars{};
    for (int i = 0; i < bars_needed; ++i)
        bars[i] = {price, price, price, price, 1, 86'400'000LL + i * 60'000LL};
    RoundTrips host(row);
    host.run(bars.data(), bars_needed, "1", "1");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.callbacks != bars_needed) {
        std::cerr << "FAIL " << row.name << ": expected status 0, no error and " << bars_needed
                  << " callbacks, got " << host.last_run_status() << ", '" << host.last_error()
                  << "' and " << host.callbacks << "; round trips NOT COMPARED\n";
        return false;
    }
    const auto lots = host.physical_position().lot_count;
    if (host.trade_count() != row.trips || lots != 0 || host.fills() != 2u * row.trips
        || host.first_bad_bar >= 0) {
        std::cerr << "FAIL " << row.name << ": expected " << row.trips << " trades, "
                  << 2 * row.trips << " fills and no lots from bar " << 2 * row.trips
                  << "; got " << host.trade_count() << " trades, " << host.fills()
                  << " fills, " << lots << " lots; first mismatch at bar " << host.first_bad_bar
                  << "; individual trips NOT COMPARED\n";
        return false;
    }
    for (int i = 0; i < row.trips; ++i) {
        const auto trade = host.get_trade(i);
        if (trade.entry_id != "buy" || trade.exit_id != "sell" || !trade.is_long || trade.qty != 1
            || trade.entry_bar_index != 2 * i + 1 || trade.exit_bar_index != 2 * i + 2
            || trade.entry_price != price || trade.exit_price != price
            || trade.commission != 2 * fee || trade.pnl != -2 * fee) {
            std::cerr << "FAIL " << row.name << " trip " << i + 1 << ": expected buy/sell 1 at "
                      << price << " on bars " << 2 * i + 1 << '/' << 2 * i + 2
                      << " with fees 100 and P&L -100; got " << trade.entry_id << '/' << trade.exit_id
                      << ' ' << trade.qty << " at " << trade.entry_price << '/' << trade.exit_price
                      << " on bars " << trade.entry_bar_index << '/' << trade.exit_bar_index
                      << " with fees " << trade.commission << " and P&L " << trade.pnl << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    // Only a sale triggers the drawdown look. Fees then total 100 per trip.
    constexpr Row rows[] = {
        {"percent, smaller first", {7.8, true}, {25.8, true}, 8},
        {"percent, larger first", {25.8, true}, {7.8, true}, 8},
        {"cash", {2580, false}, {580, false}, 6},
        {"percent then cash", {7.8, true}, {2580, false}, 8},
    };
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
