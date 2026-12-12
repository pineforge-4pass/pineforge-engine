#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

// A strategy.entry buy stop that turns a short into a long and whose long
// costs more at its sending bar's close than the equity there is placed as a
// close-only order. The older expectation was inferred from an order that
// *passed* the submit check and failed at its fill. Those are different cases.
// expectation corrected: no fill -> close at the stop, because no opening
// units survived the submit check.
namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 10000.0;
constexpr double kFeePerUnit = 0.5;
constexpr double kShortUnits = 60.0;
constexpr double kStop = 101.0;
constexpr int kOrderBar = 1;
constexpr int kReachBar = 2;
constexpr std::int64_t kBarMs = 900'000;

// The short of 60 opens at 100 and pays 30 in fees, so strategy.equity at
// the order bar's close (100) is 10000 - 30 = 9970. A long of 110 costs
// 110 x 100 = 11000 at that close, above 9970 and above the capital, so the
// order keeps only its closing leg; at the stop it costs 110 x 101 = 11110,
// above 9970, so its sending bar cannot fund it.
constexpr double kCloseOnlyLong = 110.0;

// Sent at bar 1's close; bar 2 reaches 101 inside the bar (open 100).
const Bar kBars[] = {
    {100.0, 100.0, 100.0, 100.0, 1.0, kBarMs},
    {100.0, 100.0, 100.0, 100.0, 1.0, 2 * kBarMs},
    {100.0, 102.0, 100.0, 101.0, 1.0, 3 * kBarMs},
    {101.0, 101.0, 101.0, 101.0, 1.0, 4 * kBarMs},
};
constexpr int kBarCount = 4;

class Host final : public source::PineStrategyHost {
public:
    Host() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.pyramiding = 1;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = kFeePerUnit;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        if (index == 0) strategy_entry("Short", false, kNaN, kNaN, kShortUnits);
        if (index == kOrderBar) {
            before = signed_position_size();
            strategy_entry("Long", true, kNaN, kStop, kCloseOnlyLong);
        }
        if (index == kReachBar) {
            strategy_cancel("Long");
            after = signed_position_size();
        }
        if (index == kReachBar + 1) next = signed_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() <= kOrderBar) return;
        ++fills_after_send;
    }

    double before = kNaN, after = kNaN, next = kNaN;
    int fills_after_send = 0;
};

int expect(const char* what, double actual, double expected) {
    if (std::abs(actual - expected) <= 1e-9) return 0;
    std::fprintf(stderr, "unfunded opening at submit: FAIL %s: %g expected %g\n", what,
                 actual, expected);
    return 1;
}
} // namespace

// Derived, not measured: the stop closes the short at its own level
// before the script can cancel it at the end of the bar.
int main() {
    Host host;
    host.run(kBars, kBarCount, "15", "15");
    if (!host.last_error().empty() || host.before != -kShortUnits
        || std::isnan(host.after) || std::isnan(host.next)) {
        std::fprintf(stderr, "unfunded opening at submit: NOT COMPARED: error '%s' expected '', "
                     "short units %g expected %g, position samples %g and %g expected "
                     "both present\n",
                     host.last_error().c_str(), host.before, -kShortUnits, host.after,
                     host.next);
        return 1;
    }
    int failures = 0;
    failures += expect("position at the reach bar's close", host.after, 0);
    failures += expect("position on the bar after", host.next, 0);
    failures += expect("fills after the order was sent", host.fills_after_send, 1);
    if (host.trade_count() != 1) {
        std::fprintf(stderr, "FAIL closed trades: %d expected 1; trade detail NOT COMPARED\n",
                     host.trade_count());
        return 1;
    }
    const auto trade = host.get_trade(0);
    failures += expect("closed units", trade.qty, kShortUnits);
    failures += expect("exit bar", trade.exit_bar_index, kReachBar);
    failures += expect("exit price", trade.exit_price, kStop);
    failures += expect("exit id", trade.exit_id == "Long", true);
    return failures ? 1 : 0;
}
