#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

struct Refill final : source::PineStrategyHost {
    explicit Refill(bool after_fills) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = after_fills;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 10;
        config.commission_value = 0.0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:spindle");
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
    }

    void on_source_bar(const Bar&) override {
        const auto lots = physical_position().lot_count;
        if (pine_bar_index() <= 1 && lots < 6)
            strategy_entry("L" + std::to_string(lots), true);
    }

    double entry_price(int index) const { return open_trade_entry_price(index); }
};

std::vector<Bar> minutes() {
    std::vector<Bar> bars;
    // The two-minute piece across the first chart boundary opens at
    // a different price from the chart. The third bar can fill a late entry.
    for (std::int64_t minute = 0; minute < 3 * 15; ++minute) {
        const double open = 62.0 + minute - 2 * (minute % 2);
        const double close = open + (minute % 2 == 0 ? 1.0 : -1.0);
        bars.push_back({open, open + 3.0, open - 5.0, close, 10.0, (1440 + minute) * 60'000});
    }
    return bars;
}

bool run_case(const std::vector<Bar>& bars, const char* name, bool after_fills,
              std::optional<std::size_t> expected_lots = {}) {
    std::cout << name << " START" << std::endl;
    Refill script(after_fills);
    script.run(bars.data(), static_cast<int>(bars.size()), "1", "15", true);
    if (script.last_run_status() != 0 || !script.last_error().empty()) {
        std::cout << name << " FAIL: " << script.last_error() << std::endl;
        return false;
    }

    const auto lots = script.physical_position().lot_count;
    const bool ok = !expected_lots || lots == *expected_lots;
    std::cout << name << (ok ? " PASS" : " FAIL") << " lots=" << lots;
    if (!ok) std::cout << " expected=" << *expected_lots;
    std::cout << " entries:" << std::fixed << std::setprecision(2);
    for (std::size_t i = 0; i < lots; ++i)
        std::cout << ' ' << script.entry_price(static_cast<int>(i));
    std::cout << std::endl;
    return ok;
}
}  // namespace

int main() {
    const auto bars = minutes();
    const bool off = run_case(bars, "A after fills off", false);
    const bool on = run_case(bars, "B after fills on", true, 6);
    return off && on ? 0 : 1;
}
