#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t step = 900000LL;

class Script final : public source::PineStrategyHost {
public:
    explicit Script(int target_bar) : target_bar_(target_bar) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = true;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0)
            strategy_entry("held", true, missing, missing, 1.0);
        if (pine_bar_index() == 1)
            strategy_entry("turn", false, 110.0, missing, 1.0);
        if (pine_bar_index() == target_bar_ + 1)
            strategy_close_all();
    }

    double position_after = missing;

private:
    int target_bar_;
};

bool run_case(int target_bar, bool magnifier) {
    Script script(target_bar);
    if (!magnifier) {
        std::array<Bar, 6> bars{};
        for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
            bars[static_cast<std::size_t>(i)] = {
                100.0, i == target_bar ? 110.0 : 105.0, 95.0, 100.0,
                1000.0, start + i * step};
        }
        script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    } else {
        std::array<Bar, 12> lower{};
        for (int i = 0; i < static_cast<int>(lower.size()); ++i) {
            const int chart_bar = i / 2;
            lower[static_cast<std::size_t>(i)] = {
                100.0, chart_bar == target_bar ? 110.0 : 105.0, 95.0, 100.0,
                500.0, start + i * step / 2};
        }
        script.run(lower.data(), static_cast<int>(lower.size()), "1", "2", true,
                   4, MagnifierDistribution::ENDPOINTS);
    }
    const bool ok = script.last_error().empty();
    std::printf("%s fifo-limit-bar-%d-%s: position=%g trades=%zu\n",
                ok ? "PASS" : "FAIL", target_bar, magnifier ? "magnifier" : "plain",
                script.position_after, script.closed_trade_count());
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const bool magnifier : {false, true}) {
        ok &= run_case(3, magnifier);
        ok &= run_case(4, magnifier);
    }
    return ok ? 0 : 1;
}
