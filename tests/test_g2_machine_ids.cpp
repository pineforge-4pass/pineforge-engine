// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/order_link.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using source::OrderLink;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr auto start = 1'704'067'200'000LL;

struct Strategy final : source::PineStrategyHost {
    using Script = std::function<void(OrderLink&, int)>;
    Script script;

    explicit Strategy(int cap = 1) {
        static_assert(source::order_machine_decides);
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.pyramiding = cap;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override { script(link_, pine_bar_index()); }

    void play(const std::vector<Bar>& bars, int chart_bars, std::size_t trades,
              const char* timeframe = "1") {
        run(bars.data(), static_cast<int>(bars.size()), "1", timeframe);
        if (last_run_status() || !last_error().empty() ||
            script_bars_processed() != chart_bars || closed_trade_count() != trades) {
            std::cerr << "NOT COMPARED: expected " << chart_bars << " bars, " << trades
                      << " trades and status 0; got " << script_bars_processed() << ", "
                      << closed_trade_count() << ", " << last_run_status() << ' ' << last_error() << '\n';
            throw std::runtime_error("incomplete ID scenario");
        }
    }
};

std::vector<Bar> flat(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 100, 100, 100, 1, start + i * 60'000LL});
    return bars;
}

// test_adapter_spaced_ids_scaling (--row spaced).
void spaced_ids() {
    constexpr int rounds = 20;
    Strategy s;
    s.script = [](OrderLink& link, int i) {
        const auto id = "spaced-" + std::to_string(i / 20);
        if (i % 20 == 0) link.entry(id, true, none, none, 1, {}, {}, 0);
        if (i % 20 == 10) link.close(id, {}, none, 100, false, 1);
    };
    // derived, not measured (3, 7, 9): each fresh name owns just one
    // round trip, including the thirteenth and all those after it.
    s.play(flat(20 * rounds), 20 * rounds, rounds);
    for (int i = 0; i < rounds; ++i) {
        const auto t = s.closed_trade(i);
        assert(t.entry_id == "spaced-" + std::to_string(i) && t.is_long && t.qty == 1);
        assert(t.entry_bar_index == 20 * i + 1 && t.exit_bar_index == 20 * i + 11);
    }
    assert(s.live_position_size() == 0);
}

// test_id_adapter_storage: rotate the first name on a reused host. The
// other names ask for nearer stops so an unscoped exit would trade first.
void rotating_stops() {
    constexpr int names = 16;
    auto bars = flat(names + 2);
    bars[names].low = 98;
    Strategy s;
    for (int first : {0, 9, 0}) {
        s.script = [first](OrderLink& link, int i) {
            if (i >= names) return;
            const auto name = std::to_string((first + i) % names);
            const auto id = "E" + name;
            link.entry(id, true, none, none, 2, {}, {}, 0);
            OrderLink::Exit stop{};
            stop.id = "X" + name;
            stop.from_entry = id;
            stop.percent = 100;
            stop.stop = i == 0 ? 99 : 99.5;
            stop.qty = stop.limit = stop.profit = stop.loss = none;
            stop.trail_price = stop.trail_points = stop.trail_offset = none;
            link.exit(stop);
        };
        // derived, not measured (4, 9, 15, 16): cap one. Only the first
        // entry can open, and only its waiting stop can take those two.
        s.play(bars, names + 2, 1);
        const auto t = s.closed_trade(0);
        assert(t.entry_id == "E" + std::to_string(first) && t.exit_id == "X" + std::to_string(first));
        assert(t.qty == 2 && t.entry_price == 100 && t.exit_price == 99);
        assert(t.entry_bar_index == 1 && t.exit_bar_index == names);
        assert(s.live_position_size() == 0);
    }
}

// test_k5_script_bar_retirement: the same calls on dense and sparse
// 15-minute bars. Leave a whole interval out as well as individual minutes.
void parked_order(bool sparse) {
    std::vector<Bar> bars;
    for (int i = 0; i < 10; ++i) {
        const int bucket = i + (sparse && i >= 5 ? 1 : 0);
        for (int minute = 0; minute < 15; ++minute) {
            if (sparse && minute > 0 && minute < 14 && (i + minute) % 3 == 0) continue;
            const double low = minute != 6 ? 100 : i == 8 ? 89 : i == 7 ? 94 : 100;
            bars.push_back({100, 100, low, 100, 1, start + (bucket * 15 + minute) * 60'000LL});
        }
    }
    Strategy s(2);
    s.script = [](OrderLink& link, int i) {
        if (i == 0 || i == 6) link.order("parked", true, 90, none, 1, {}, "tie", 1);
        if (i == 2) link.order("later", true, 90, none, 3, {}, "tie", 1);
        if (i <= 6) {
            link.entry("entry", true, 96, none, 2, {}, {}, 0);
            link.order("order", true, 95, none, 4, {}, {}, 0);
            link.cancel("entry");
            link.cancel("order");
        }
        if (i == 8) link.close("parked", {}, none, 100, false, 1);
    };
    // derived, not measured (1, 5b, 5d, 8, 13, 14): bar 7 crosses only
    // cancelled prices; bar 8 reaches both bids. The repeated bid kept its
    // earlier place and its fill cancels "later". Rule 7 closes one at 100.
    s.play(bars, 10, 1, "15");
    const auto t = s.closed_trade(0);
    assert(t.entry_id == "parked" && t.qty == 1 && t.is_long);
    assert(t.entry_bar_index == 8 && t.entry_price == 90);
    assert(t.exit_bar_index == 9 && t.exit_price == 100);
    // derived, not measured (7, 15): flat, one unit earns 100 - 90.
    assert(s.live_position_size() == 0 && t.pnl == 10);
    assert(s.live_current_equity() == 100'010);
}
} // namespace

int main() {
    spaced_ids();
    rotating_stops();
    parked_order(false);
    parked_order(true);
}
