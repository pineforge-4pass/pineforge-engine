#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;
using execution::CloseCause;

constexpr double entry = 1.00;
constexpr double flat_above_limit = 1.03;
constexpr std::int64_t start = 1'736'121'600'000LL;
constexpr std::int64_t interval = 15 * 60'000;

class LossStrategy final : public source::PineStrategyHost {
public:
    LossStrategy(bool is_long, double limit_price) : is_long_(is_long), limit_price_(limit_price) {
        source::PineStrategyConfig config{};
        config.initial_capital = 1000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 100.0;
        config.process_orders_on_close = true;
        config.commission_value = 0.0;
        configure_pine_strategy(config);
        set_margin_call_enabled(false);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_chart_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_pine_risk_max_intraday_loss(1.5, false);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("E", is_long_, limit_price_);
        if (pine_bar_index() == 2) strategy_close("E");
    }

private:
    bool is_long_;
    double limit_price_;
};

struct Row {
    const char* name;
    bool is_long;
    double extreme;
    CloseCause cause;
    int exit_bar;
    double exit_price;
    double prior_day_limit = std::numeric_limits<double>::quiet_NaN();
};

bool check_exit(const Row& row) {
    // A row with a prior-day limit starts one interval earlier, at 23:45 UTC,
    // with flat bars at flat_above_limit; the midnight bar crosses the limit on
    // the way down to the low, then recovers to its opening price. Every other
    // row starts at `start` with flat bars at `entry`.
    const bool prior_day = std::isfinite(row.prior_day_limit);
    const auto first = prior_day ? start - interval : start;
    const double flat = prior_day ? flat_above_limit : entry;
    const Bar bars[] = {
        {flat, flat, flat, flat, 1.0, first},
        {flat, row.is_long ? flat : row.extreme, row.is_long ? row.extreme : flat,
         flat, 1.0, first + interval},
        {flat, flat, flat, flat, 1.0, first + 2 * interval},
    };
    LossStrategy strategy(row.is_long, row.prior_day_limit);
    strategy.run(bars, 3, "15", "15");
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED: %s: status 0 and no error expected, %d '%s' returned\n",
                     row.name, strategy.last_run_status(), strategy.last_error().c_str());
        return false;
    }
    if (strategy.trade_count() != 1) {
        std::fprintf(stderr, "NOT COMPARED: %s: 1 closed trade expected, %d returned\n",
                     row.name, strategy.trade_count());
        return false;
    }
    const Trade trade = strategy.get_trade(0);
    bool ok = true;
    const auto CHECK = [&](const char* field, double actual, double expected) {
        if (actual != expected) {
            std::fprintf(stderr, "FAIL %s: %s: %.17g expected, %.17g returned\n",
                         row.name, field, expected, actual);
            ok = false;
        }
    };
    CHECK("close cause", BacktestEngine::classify_report_close_cause(trade), static_cast<int>(row.cause));
    CHECK("exit bar", trade.exit_bar_index, row.exit_bar);
    CHECK("exit price", trade.exit_price, row.exit_price);
    if (ok) std::printf("PASS %s\n", row.name);
    return ok;
}
} // namespace

int main() {
    const Row rows[] = {
        {"long_keeps_position_at_half_tick", true, 0.985, CloseCause::Script, 2, entry},
        {"short_keeps_position_at_half_tick", false, 1.015, CloseCause::Script, 2, entry},
        {"long_closes_at_tick_past_cap", true, 0.98, CloseCause::RiskLimit, 1, 0.98},
        {"short_closes_at_tick_past_cap", false, 1.02, CloseCause::RiskLimit, 1, 1.02},
        {"long_keeps_position_at_tick_before_cap", true, 0.99, CloseCause::Script, 2, entry},
        {"long_keeps_limit_entry_through_new_day_low", true, 0.985, CloseCause::Script, 2, flat_above_limit, entry},
    };
    int failures = 0;
    for (const auto& row : rows) {
        if (!check_exit(row)) ++failures;
    }
    return failures == 0 ? 0 : 1;
}
