// SPDX-License-Identifier: Apache-2.0
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Book : source::PineStrategyHost {
    explicit Book(bool buy) : buy(buy) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    const bool buy;
    double price(double p) const { return buy ? p : 200 - p; }
    Bar bar(int i, double open, double high, double low, double close) const {
        return {price(open), price(buy ? high : low), price(buy ? low : high),
                price(close), 100, (i + 1) * 60'000LL};
    }

    bool finished(int bars, std::size_t trades) const {
        return !last_run_status() && last_error().empty() && script_bars_processed() == bars
            && closed_trade_count() == trades && live_position_size() == 0;
    }
    bool closed(std::size_t i, int entry, double basis, const char* exit, int end, double at, double qty) const {
        const auto& t = closed_trade(i);
        return t.is_long == buy && t.entry_id == "lot" && t.entry_bar_index == entry
            && t.entry_price == price(basis) && t.exit_id == exit && t.exit_bar_index == end
            && t.exit_price == price(at) && t.qty == qty;
    }
};

// Expected fills derived from the order rules: the nearer extreme comes
// first. The stop reserves one or all three units before the target asks
// for the rest. The return leg crosses the target only after the stop.
struct StopFirst final : Book {
    StopFirst(bool buy, int units) : Book(buy), units(units) {}
    const int units;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", buy, none, none, 3);
        if (pine_bar_index() == 1) {
            strategy_exit("stop", "lot", none, price(96), none, none, none, none, {}, units);
            strategy_exit("target", "lot", price(108), none);
        }
    }
};

bool stop_then_target(bool buy, int units) {
    StopFirst h(buy, units);
    const Bar bars[] = {h.bar(0, 100, 101, 99, 100), h.bar(1, 100, 101, 99, 100),
                        h.bar(2, 100, 110, 94, 100)};
    h.run(bars, 3, "1", "1");
    if (h.finished(3, units == 3 ? 1 : 2) && h.closed(0, 1, 100, "stop", 2, 96, units)
        && (units == 3 || h.closed(1, 1, 100, "target", 2, 108, 3 - units))) return true;
    std::cerr << "FAIL stop then target, long=" << buy << " stop units=" << units
              << " closed=" << h.closed_trade_count() << " " << h.last_error() << '\n';
    return false;
}

// Expected fills derived from the order rules: the limit already passed
// at the close takes the next open. The named target stays in line when
// the same id adds a lot. Each target is six ticks from its own entry.
struct AddLot final : Book {
    using Book::Book;
    std::uint64_t add = 0;
    std::vector<std::uint64_t> targets;
    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0: strategy_entry("lot", buy, none, none, 3); break;
        case 1: strategy_exit("past", "", price(98), none, none, none, none, none, {}, 1); break;
        case 2: strategy_exit("target", "lot", none, none, none, none, none, 100, {}, none, {}, 6); break;
        case 3: strategy_entry("lot", buy, none, none, 1); break;
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == "lot" && fill.interval_index() == 4)
            add = fill.handle().incarnation;
        if (fill.request().label == "target") targets.push_back(fill.handle().incarnation);
    }
};

bool passed_limit_then_add(bool buy) {
    AddLot h(buy);
    const Bar bars[] = {h.bar(0, 100, 101, 99, 100), h.bar(1, 100, 101, 99, 100),
                        h.bar(2, 102, 103, 101, 102), h.bar(3, 102, 103, 101, 102),
                        h.bar(4, 103, 104, 102, 103), h.bar(5, 103, 107, 102, 105),
                        h.bar(6, 105, 111, 104, 110)};
    h.run(bars, 7, "1", "1");
    if (h.finished(7, 3) && h.closed(0, 1, 100, "past", 2, 102, 1)
        && h.closed(1, 1, 100, "target", 5, 106, 2)
        && h.closed(2, 4, 103, "target", 6, 109, 1)
        && h.targets.size() == 2 && h.targets[0] < h.add && h.add < h.targets[1]) return true;
    std::cerr << "FAIL passed limit then add, long=" << buy << " closed=" << h.closed_trade_count()
              << " add place=" << h.add << " targets=" << h.targets.size() << " " << h.last_error() << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (bool buy : {true, false}) {
        ok &= stop_then_target(buy, 1);
        ok &= stop_then_target(buy, 3);
        ok &= passed_limit_then_add(buy);
    }
    return ok ? 0 : 1;
}
