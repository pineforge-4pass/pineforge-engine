#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint64_t site = (21ULL << 32) | 9ULL;
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t step = 900000LL;

bool near(double actual, double expected) {
    return std::fabs(actual - expected) <= 1e-12;
}

class Script final : public source::PineStrategyHost {
public:
    explicit Script(bool long_side) : long_side_(long_side) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("A", long_side_, missing, missing, 2.0);
            break;
        case 1:
            strategy_entry("B", long_side_, missing, missing, 1.0);
            break;
        case 2:
            strategy_close("A", "first", missing, missing, false, site);
            strategy_close("A", "second", missing, missing, false, site);
            break;
        case 3:
            position_after = live_position_size();
            break;
        case 4:
            strategy_close_all();
            break;
        }
    }

    double position_after = missing;

private:
    bool long_side_;
};
} // namespace

int main() {
    bool ok = true;
    for (const bool long_side : {true, false}) {
        std::array<Bar, 7> bars{};
        for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
            const double price = 200.0 + i;
            bars[static_cast<std::size_t>(i)] = {
                price, price + 0.5, price - 0.5, price, 1000.0, start + i * step};
        }
        Script script(long_side);
        script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
        const double direction = long_side ? 1.0 : -1.0;
        // Every term below is printed first, so a red names the term that differs.
        std::printf("%s: error='%s' position_after=%g (want %g) closed=%zu (want 3)\n",
                    long_side ? "long" : "short", script.last_error().c_str(),
                    script.position_after, direction * 2.0, script.closed_trade_count());
        for (std::size_t k = 0; k < script.closed_trade_count(); ++k) {
            const Trade row = script.get_trade(static_cast<int>(k));
            std::printf("  trade %zu: entry=%s exit=%s exit_comment=%s qty=%g entry_bar=%lld"
                        " exit_bar=%lld\n", k, row.entry_id.c_str(), row.exit_id.c_str(),
                        row.exit_comment.c_str(), row.qty,
                        static_cast<long long>(row.entry_bar_index),
                        static_cast<long long>(row.exit_bar_index));
        }
        ok = ok && script.last_error().empty()
            && near(script.position_after, direction * 2.0)
            && script.closed_trade_count() == 3;
        if (script.closed_trade_count() == 3) {
            const Trade first = script.get_trade(0);
            const Trade second = script.get_trade(1);
            const Trade third = script.get_trade(2);
            // Repeating the close at one call site books one unit with the second comment:
            // measured on TradingView with owned scripts (2026-12-05). The exit id is the engine's.
            ok = ok && first.entry_id == "A" && first.exit_comment == "second"
                && first.qty == 1.0 && first.entry_bar_index == 1
                && first.exit_bar_index == 3
                && second.entry_id == "A" && second.qty == 1.0
                && second.exit_bar_index == 5
                && third.entry_id == "B" && third.qty == 1.0
                && third.exit_bar_index == 5;
        }
    }
    std::printf("test_issue_1319_repeated_close_guard: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
