#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

const Bar bars[] = {
    {98, 100, 97, 99, 10, 0},
    {100, 103, 93, 95.125, 20, 900'000},
    {96, 99, 95, 98, 30, 1'800'000},
};

class Refill final : public source::PineStrategyHost {
public:
    explicit Refill(bool buy) : buy_(buy) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.src_series_active = true;
        config.pyramiding = 4;
        configure_pine_strategy(config);
    }

    std::vector<int> indices, entries, before, committed;
    std::vector<double> positions, averages;
    std::vector<std::size_t> closed;
    int copies = 0, put_back = 0;

private:
    bool buy_;
    int value_ = 10, saved_ = 0;

    void snapshot_script_state() override {
        ++copies;
        saved_ = value_;
    }
    void restore_script_state() override {
        ++put_back;
        value_ = saved_;
    }
    void commit_script_state() override { committed.push_back(value_); }

    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        assert(index >= 0 && index < 3);
        const auto& chart = bars[index];
        assert(bar.timestamp == chart.timestamp && bar.volume == chart.volume);
        assert(bar.open == chart.open && bar.high == chart.high);
        assert(bar.low == chart.low && bar.close == chart.close);
        assert(is_first_tick() && is_last_tick() && history_advances_new_bar());
        assert(source_series("close").size() == index + 1);
        assert(source_series("close")[0] == chart.close);
        if (index > 0) {
            assert(prev_bar_timestamp_ == bars[index - 1].timestamp);
            assert(prev_chart_close() == bars[index - 1].close);
            assert(source_series("close")[1] == bars[index - 1].close);
        }
        indices.push_back(index);
        positions.push_back(signed_position_size());
        if (position_entry_count_) averages.push_back(position_entry_price_);
        entries.push_back(position_entry_count_);
        closed.push_back(closed_trade_count());
        before.push_back(value_);
        value_ += 1 + position_entry_count_;

        // Seed the first open, then send one more entry after each fill.
        if (index < 2 && position_entry_count_ < 4)
            strategy_entry(std::to_string(position_entry_count_), buy_);
        else if (index == 1)
            strategy_close_all();
        if (index == 2 && closed_trade_count() == 4) {
            for (int i = 0; i < 4; ++i) {
                assert(closed_trade_entry_time(i) == bars[1].timestamp);
                assert(closed_trade_exit_time(i) == bars[2].timestamp);
                assert(closed_trade_entry_bar_index(i) == 1);
                assert(closed_trade_exit_bar_index(i) == 2);
                assert(closed_trade_size(i) == (buy_ ? 1 : -1));
            }
        }
    }
};

bool check(bool buy) {
    Refill host(buy);
    host.run(bars, 3, "15", "15");
    if (!host.last_error().empty() || host.indices.size() != 7) {
        std::cerr << "NOT COMPARED (" << (buy ? "long" : "short")
                  << "): expected 7 calculations without error, got " << host.indices.size()
                  << ", error: " << host.last_error() << '\n';
        return false;
    }
    const double side = buy ? 1 : -1;
    assert((host.indices == std::vector<int>{0, 1, 1, 1, 1, 2, 2}));
    assert((host.positions == std::vector<double>{0, side, 2 * side, 3 * side, 4 * side, 0, 0}));
    // The four entries trade at the open, the open again, the high and the low.
    assert((host.averages == std::vector<double>{100, 100, 101, 99}));
    assert((host.entries == std::vector<int>{0, 1, 2, 3, 4, 0, 0}));
    assert((host.closed == std::vector<std::size_t>{0, 0, 0, 0, 0, 4, 4}));
    // The rule is recorded on TradingView; the prices here are our own.
    const double prices[] = {bars[1].open, bars[1].open, bars[1].high, bars[1].low};
    assert(host.trade_count() == 4);
    for (int i = 0; i < 4; ++i) {
        const auto trade = host.get_trade(i);
        assert(trade.entry_id == std::to_string(i));
        assert(trade.entry_price == prices[i] && trade.exit_price == bars[2].open);
        assert(trade.pnl == side * (bars[2].open - prices[i]));
    }
    assert((host.before == std::vector<int>{10, 11, 11, 11, 11, 16, 16}));
    assert((host.committed == std::vector<int>{11, 16, 17}));
    // The first bar has only the calculation at its close, so nothing is copied there. The second
    // has three ahead of it and the third has one. Those of a bar share a copy, and each of them
    // is put back.
    if (host.copies != 2 || host.put_back != 4) {
        std::cerr << "FAIL (" << (buy ? "long" : "short") << "): expected 2 copies of the script's state "
                  << "and 4 times put back, got " << host.copies << " and " << host.put_back << '\n';
        return false;
    }
    return true;
}

bool cash_entry_after_take_profit() {
    static const Bar path[] = {bars[0], bars[1], {104, 108, 96, 99, 30, 1'800'000}};
    struct CashEntry final : source::PineStrategyHost {
        CashEntry() {
            source::PineStrategyConfig config;
            config.calc_on_order_fills = true;
            config.process_orders_on_close = false;
            config.initial_capital = 20'000;
            config.default_qty_type = static_cast<int>(QtyType::CASH);
            config.default_qty_value = 10'090;
            configure_pine_strategy(config);
        }

        void on_source_bar(const Bar& bar) override {
            constexpr double none = std::numeric_limits<double>::quiet_NaN();
            if (pine_bar_index() == 0) {
                strategy_entry("held", true, none, none, 1);
                strategy_exit("profit", "held", 101, none);
            } else if (signed_position_size() == 0) {
                assert(bar.high == path[pine_bar_index()].high && bar.low == path[pine_bar_index()].low
                       && bar.close == path[pine_bar_index()].close);
                strategy_entry("next", true);
                strategy_exit("profit", "next", bar.high + 2, none);
            }
        }
    } host;
    SymInfo symbol;
    symbol.mintick = 0.125;
    symbol.qty_step = 1;
    symbol.pointvalue = 1;
    host.run(path, 3, "15", "15", {}, symbol);
    if (!host.last_error().empty() || host.trade_count() != 2) {
        std::cerr << "NOT COMPARED: expected two closed trades without error, got "
                  << host.trade_count() << ", error: " << host.last_error() << '\n';
        return false;
    }
    const auto first = host.get_trade(0);
    const auto second = host.get_trade(1);
    if (first.exit_price != 101 || second.exit_price != 105) {
        std::cerr << "NOT COMPARED: expected take-profits at 101 and 105, got "
                  << first.exit_price << " and " << second.exit_price << '\n';
        return false;
    }
    // Each sale on the way up earns a calculation at that bar's high.
    // Cut 10090 / 103 and 10090 / 108 to whole units there.
    if (second.qty == 97 && host.live_position_size() == 93) return true;
    std::cerr << "FAIL: expected 97 and 93 units at successive highs, got "
              << second.qty << " and " << host.live_position_size() << '\n';
    return false;
}
} // namespace

int main() {
    return check(true) && check(false) && cash_entry_after_take_profit() ? 0 : 1;
}
