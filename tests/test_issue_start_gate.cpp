#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

namespace {
class EnterWhenFlat : public pineforge::source::PineStrategyHost {
public:
    EnterWhenFlat() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 1000;
        config.default_qty_type = static_cast<int>(pineforge::QtyType::FIXED);
        config.default_qty_value = 1;
        configure_pine_strategy(config);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        if (live_position_size() == 0) {
            strategy_entry("entry", true);
            if (!first_placement && !source_pending_view().empty())
                first_placement = bar.timestamp;
        }
    }

    std::optional<std::int64_t> first_placement;
};
} // namespace

#ifdef PINEFORGE_START_GATE_MODULE
#include <pineforge/native_module.hpp>
PINEFORGE_EXPORT_NATIVE_STRATEGY(EnterWhenFlat);
#else
int main() {
    constexpr std::int64_t minute = 60'000;
    constexpr std::int64_t chart = 15 * minute;
    constexpr std::int64_t first = 96 * chart;
    constexpr std::int64_t signal = first + 3 * chart;
    const auto check = [&](int input_minutes, std::int64_t start) {
        std::vector<pineforge::Bar> bars;
        for (auto ts = first; ts < first + 8 * chart; ts += input_minutes * minute)
            bars.push_back({10, 11, 9, 10, 100, ts});
        EnterWhenFlat script;
        script.set_trade_start_time(start);
        script.run(bars.data(), static_cast<int>(bars.size()), std::to_string(input_minutes), "15");
        const auto trades = static_cast<long long>(script.report_trade_count());
        const long long entry = trades > 0 ? static_cast<long long>(script.get_report_trade(0).entry_time) : -1;
        const long long placed = script.first_placement ? static_cast<long long>(*script.first_placement) : -1;
        std::printf("input %dm start %lld: error length %zu, trades %lld (want 1), first entry %lld (want %lld), "
                    "first placement %lld (want %lld)\n", input_minutes, static_cast<long long>(start),
                    static_cast<std::size_t>(script.last_error().size()), trades, entry,
                    static_cast<long long>(signal + chart), placed, static_cast<long long>(signal));
        std::fflush(stdout);
        assert(script.last_error().empty());
        assert(trades == 1);
        assert(entry == signal + chart);
        assert(placed == signal);
    };
    // Derived from a TradingView reference tape captured 2026-12-08.
    check(15, signal);
    // Engine-only rows below (a finer input feed naming the start); not measured on TradingView.
    // The last input of the signal bar can name the start.
    check(1, signal + chart - minute);
    // A start on a script open already names the whole signal bar.
    check(1, signal);
}
#endif
