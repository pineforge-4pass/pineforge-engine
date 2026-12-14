// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Position {
    int bar;
    double units;
};

struct RoundTrip {
    const char* entry;
    int entry_bar;
    double entry_price;
    const char* exit;
    int exit_bar;
    double exit_price;
    double signed_qty;
};

bool near(double a, double b) {
    return std::abs(a - b) < 1e-9;
}

struct Replay : source::PineStrategyHost {
    std::vector<Position> seen;

    explicit Replay(bool on_close = false, bool after_fills = true, int slippage = 0) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = on_close;
        config.calc_on_order_fills = after_fills;
        config.slippage = slippage;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.0001);
    }

    virtual void calls(int bar, double held) = 0;

    void on_source_bar(const Bar&) final {
        const int bar = pine_bar_index();
        const double held = signed_position_size();
        seen.push_back({bar, held});
        calls(bar, held);
    }

    template<std::size_t N>
    bool check(const char* name, const Bar (&bars)[N], const std::vector<Position>& expected,
               const RoundTrip& trade) {
        constexpr int count = static_cast<int>(N);
        run(bars, count, "1", "1");
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count ||
            seen.size() != expected.size() || closed_trade_count() != 1) {
            std::cerr << name << " NOT COMPARED: status " << last_run_status() << "/0, error '"
                      << last_error() << "'/'', bars " << script_bars_processed() << '/' << count
                      << ", calculations " << seen.size() << '/' << expected.size()
                      << ", closed trades " << closed_trade_count() << "/1\n";
            return false;
        }
        for (std::size_t i = 0; i < seen.size(); ++i) {
            if (seen[i].bar != expected[i].bar || !near(seen[i].units, expected[i].units)) {
                std::cerr << name << " FAIL calculation " << i << ": bar " << seen[i].bar
                          << '/' << expected[i].bar << ", position " << seen[i].units
                          << '/' << expected[i].units << '\n';
                return false;
            }
        }
        const auto t = closed_trade(0);
        const double qty = t.is_long ? t.qty : -t.qty;
        if (t.entry_id != trade.entry || t.entry_bar_index != trade.entry_bar ||
            !near(t.entry_price, trade.entry_price) || t.exit_id != trade.exit ||
            t.exit_bar_index != trade.exit_bar || !near(t.exit_price, trade.exit_price) ||
            !near(qty, trade.signed_qty) || !near(live_position_size(), expected.back().units)) {
            std::cerr << name << " FAIL entry " << t.entry_id << '/' << trade.entry
                      << " bar " << t.entry_bar_index << '/' << trade.entry_bar
                      << " price " << t.entry_price << '/' << trade.entry_price
                      << ", exit " << t.exit_id << '/' << trade.exit
                      << " bar " << t.exit_bar_index << '/' << trade.exit_bar
                      << " price " << t.exit_price << '/' << trade.exit_price
                      << ", quantity " << qty << '/' << trade.signed_qty
                      << ", remaining " << live_position_size() << '/' << expected.back().units << '\n';
            return false;
        }
        return true;
    }
};

struct Recall final : Replay {
    bool buy;

    Recall(bool is_long, bool on_close) : Replay(on_close, false), buy(is_long) {}

    void calls(int bar, double held) override {
        if (bar == 0) strategy_entry("L", buy, none, none, 1);
        if (bar >= 1 && bar <= 3) {
            const double ticks = bar == 3 ? none : 3000;
            strategy_exit("x", "L", none, none, none, none, none, 100, "", none, "", ticks, ticks);
        }
        if (bar == 5 && held != 0)
            strategy_exit("y", "L", buy ? none : 65, buy ? 125 : none);
        if (bar == 6) {
            strategy_cancel_all();
            if (held != 0) strategy_order("clear", !buy, 1);
        }
    }
};

bool recall(bool buy, bool on_close) {
    Recall script(buy, on_close);
    const double target = buy ? 130 : 70;
    const Bar bars[] = {
        {100, 101, 99, 100, 1, 60'000},
        {100, 101, 99, 100, 1, 120'000},
        {100, 101, 99, 100, 1, 180'000},
        {100, 101, 99, 100, 1, 240'000},
        {100, buy ? 131.0 : 101.0, buy ? 99.0 : 69.0, target, 1, 300'000},
        {target, target + 2, target - 2, target, 1, 360'000},
        {target, target + 1, target - 6, target - 4, 1, 420'000},
        {target - 3, target - 2, target - 4, target - 3, 1, 480'000},
    };
    const char* name = buy ? (on_close ? "long close" : "long open")
                           : (on_close ? "short close" : "short open");
    const double lot = buy ? 1 : -1;
    // recorded (pna2, pna4, pna6, pna8)
    return script.check(name, bars,
        {{0, 0}, {1, lot}, {2, lot}, {3, lot}, {4, lot}, {5, lot}, {6, lot}, {7, 0}},
        {"L", on_close ? 0 : 1, 100, "clear", on_close ? 6 : 7, target - (on_close ? 4 : 3), lot});
}

struct ReplaceTarget final : Replay {
    int visits = 0;

    void calls(int bar, double) override {
        if (bar == 0) strategy_entry("C", true, none, none, 38.6786);
        if (bar == 3)
            strategy_exit("X", "C", 90, none, none, none, none, 100, "", 24.9186);
        // Place Y at the close, after the calculation caused by X's fill.
        if (bar == 4 && ++visits == 2)
            strategy_exit("Y", "C", none, none, none, none, none, 100, "", none, "", 407);
        if (bar == 5) {
            strategy_exit("X", "C", none, 92);
            strategy_exit("Y", "C", none, none);
        }
        if (bar == 8) strategy_cancel_all();
        if (bar == 9) strategy_order("O", false, 13.76);
    }
};

bool replace_target() {
    ReplaceTarget script;
    // Bar 6 crosses both the spent X's stop and Y's withdrawn target.
    const Bar bars[] = {
        {99.90, 108, 98, 100, 1, 60'000},
        {100, 105, 94, 99.70, 1, 120'000},
        {99.60, 99.90, 91, 94, 1, 180'000},
        {94, 96, 86, 89, 1, 240'000},
        {88.90, 97, 88, 95, 1, 300'000},
        {95.10, 96, 88, 93, 1, 360'000},
        {93.10, 111, 85, 108, 1, 420'000},
        {107.90, 120, 98, 114, 1, 480'000},
        {113.90, 116, 106, 107, 1, 540'000},
        {107, 117, 101, 116, 1, 600'000},
    };
    // recorded (ine34:923)
    return script.check("replace target", bars,
        {{0, 0}, {1, 38.6786}, {1, 38.6786}, {2, 38.6786}, {3, 38.6786},
         {4, 13.76}, {4, 13.76}, {5, 13.76}, {6, 13.76}, {7, 13.76}, {8, 13.76}, {9, 13.76}},
        {"C", 1, 100, "X", 4, 90, 24.9186});
}

struct FirstClaim final : Replay {
    FirstClaim() : Replay(false, true, 1) {}

    void calls(int bar, double) override {
        if (bar == 0) strategy_entry("C", true, none, none, 57.6557);
        if (bar == 3)
            strategy_exit("X", "C", none, none, none, none, none, 100, "", 19.2225);
        if (bar == 5) {
            strategy_exit("Y", "C", 98, none);
            strategy_exit("X", "C", none, 90, none, none, none, 50);
        }
        if (bar == 8) strategy_cancel_all();
        if (bar == 9) strategy_order("O", false, 28.8279);
    }
};

bool first_claim() {
    FirstClaim script;
    // Y asks for the whole lot. Only the older X can reach the stop on bar 7.
    const Bar bars[] = {
        {95, 101, 95, 99.99, 1, 60'000},
        {100, 100.50, 91, 92, 1, 120'000},
        {91.90, 94, 79, 84, 1, 180'000},
        {83.90, 90.50, 83, 87, 1, 240'000},
        {87, 94.50, 87, 94, 1, 300'000},
        {93.90, 95, 88, 93, 1, 360'000},
        {93, 97, 92.50, 94.50, 1, 420'000},
        {94.50, 94.50, 82, 85, 1, 480'000},
        {85, 86, 80, 83, 1, 540'000},
        {83, 84, 75, 78, 1, 600'000},
    };
    // recorded (inh9:303)
    return script.check("first claim", bars,
        {{0, 0}, {1, 57.6557}, {1, 57.6557}, {2, 57.6557}, {3, 57.6557}, {4, 57.6557},
         {5, 57.6557}, {6, 57.6557}, {7, 28.8279}, {7, 28.8279}, {8, 28.8279}, {9, 28.8279}},
        {"C", 1, 100.01, "X", 7, 89.99, 28.8278});
}

} // namespace

int main() {
    bool ok = true;
    for (bool buy : {true, false})
        for (bool on_close : {false, true})
            ok &= recall(buy, on_close);
    ok &= replace_target();
    ok &= first_claim();
    return ok ? 0 : 1;
}
