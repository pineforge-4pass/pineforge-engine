// SPDX-License-Identifier: Apache-2.0
// test_script_run_prepare_l4d: the script and its trades on a reused host.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr Bar bars[] = {
    {100, 101, 98, 100, 1, 1704067200000LL},
    {101, 101, 101, 101, 1, 1704067260000LL},
    {102, 102, 102, 102, 1, 1704067320000LL},
    {103, 103, 103, 103, 1, 1704067380000LL},
};

void count(const char* what, std::size_t expected, std::size_t actual) {
    if (actual == expected) return;
    std::cerr << "NOT COMPARED: expected " << expected << ' ' << what << ", got " << actual << '\n';
    throw std::runtime_error("incomplete host run");
}

struct Script final : source::PineStrategyHost {
    int preparations = 0;
    int units = 0;
    bool fail = false;
    std::vector<double> positions;

    Script() {
        static_assert(source::order_machine_decides);
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
    }

    // engine.hpp:1789: once, after reset, with the current input overrides.
    void prepare_script_run(const Bar*, int, bool) override {
        ++preparations;
        assert(signed_position_size() == 0);
        count("trades at preparation", 0, closed_trade_count());
        positions.clear();
        units = get_input_int("units", 0);
        if (fail) throw std::runtime_error("preparation failed");
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(signed_position_size());
        switch (pine_bar_index()) {
        case 0: strategy_entry("current", true, none, none, units); break;
        case 1: strategy_close("current", "finished"); break;
        case 2: strategy_entry("carry", true, none, none, 1); break;
        // Leaves both an open lot and an order marketable on the NEXT
        // run's first bar. A plain order is independent of the entry cap.
        case 3: strategy_order("waiting", true, 5, 99); break;
        }
    }
};

// engine.hpp:2167 and order_link.hpp:36: the same observations as run one.
void compare(const Script& reused, const Script& fresh) {
    assert(reused.last_run_status() == 0 && reused.last_error().empty());
    assert(fresh.last_run_status() == 0 && fresh.last_error().empty());
    assert(reused.units == fresh.units && fresh.units == 7);
    count("fresh callbacks", 4, fresh.positions.size());
    count("reused callbacks", 4, reused.positions.size());
    assert((fresh.positions == std::vector<double>{0, 7, 0, 1}));
    assert(reused.positions == fresh.positions);
    count("fresh trades", 1, fresh.closed_trade_count());
    count("reused trades", 1, reused.closed_trade_count());
    const auto a = reused.closed_trade(0);
    const auto b = fresh.closed_trade(0);
    assert(a.entry_id == b.entry_id && b.entry_id == "current");
    assert(a.exit_comment == b.exit_comment && b.exit_comment == "finished");
    assert(a.qty == b.qty && b.qty == fresh.units);
    assert(a.entry_time == b.entry_time && a.exit_time == b.exit_time);
    assert(a.entry_price == b.entry_price && a.exit_price == b.exit_price);
    assert(reused.live_position_size() == fresh.live_position_size());
}

void reuse() {
    Script reused, fresh;
    BacktestEngine& host = reused;
    host.set_input("units", "2");
    host.run(bars, 4);
    assert(host.last_error().empty());
    count("preparations", 1, reused.preparations);
    count("initial callbacks", 4, reused.positions.size());
    assert((reused.positions == std::vector<double>{0, 2, 0, 1}));
    count("initial trades", 1, host.closed_trade_count());
    assert(host.live_position_size() == 1);

    host.set_input("units", "7");
    fresh.set_input("units", "7");
    fresh.run(bars, 4);
    host.run(bars, 4);
    count("fresh preparations", 1, fresh.preparations);
    count("reused preparations", 2, reused.preparations);
    compare(reused, fresh);

    // engine.hpp:2501: failure is visible until the next run.
    reused.fail = true;
    host.run(bars, 4);
    assert(!host.last_error().empty());
    count("preparations including failure", 3, reused.preparations);
    count("callbacks after failed preparation", 0, reused.positions.size());
    count("trades after failed preparation", 0, host.closed_trade_count());
    reused.fail = false;
    host.run(bars, 4);
    count("preparations after recovery", 4, reused.preparations);
    compare(reused, fresh);

    // engine.hpp:1789 and :2326: warmup and live ticks share one lifecycle.
    for (int stream = 0; stream < 2; ++stream) {
        assert(host.stream_begin(bars, 2, "1", "1"));
        count("preparations at warmup", 5 + stream, reused.preparations);
        count("warmup callbacks", 2, reused.positions.size());
        assert((reused.positions == std::vector<double>{0, 7}));
        for (int i = 2; i < 4; ++i) {
            assert(host.stream_push_tick(TradeTick{bars[i].timestamp + 1, 1u + i, bars[i].open, 1}));
            assert(host.stream_advance_time(bars[i].timestamp + 60'000));
        }
        assert(host.stream_end());
        count("preparations at stream end", 5 + stream, reused.preparations);
        compare(reused, fresh);
    }
}
} // namespace

int main() {
    reuse();
}
