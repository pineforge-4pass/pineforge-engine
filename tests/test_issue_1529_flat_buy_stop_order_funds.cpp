#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kCapital = 10000.0;
constexpr double kFeePerUnit = 0.5;
constexpr double kStop = 101.0;
constexpr int kOrderBar = 1;
constexpr int kFillBar = 2;
constexpr int kLaterBar = 3;
constexpr std::int64_t kBarMs = 900'000;

const Bar kBars[] = {
    {100.0, 100.0, 100.0, 100.0, 1.0, kBarMs},
    {100.0, 100.0, 100.0, 100.0, 1.0, 2 * kBarMs},
    {100.0, 102.0, 100.0, 101.0, 1.0, 3 * kBarMs},
    {101.0, 101.0, 101.0, 101.0, 1.0, 4 * kBarMs},
};

struct Case {
    const char* name;
    double quantity;
    const Bar* bars;
    int bar_count;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& row) : row_(row) {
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
        if (index == kOrderBar)
            strategy_entry("Long", true, kNaN, kStop, row_.quantity);
        if (index == kFillBar) after = signed_position_size();
        if (index == kLaterBar) next = signed_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() <= kOrderBar
            || fill.request().label != "Long") return;
        ++order_fills;
        fill_bar = fill.interval_index();
        fill_price = fill.resolved_price;
        closed_units = std::abs(fill.closed_units);
        opened_units = fill.opened_units;
    }

    double after = kNaN;
    double next = kNaN;
    double fill_price = kNaN;
    double closed_units = kNaN;
    double opened_units = kNaN;
    int fill_bar = -1;
    int order_fills = 0;

private:
    const Case& row_;
};

bool run_case(const Case& row, Host& host) {
    host.run(row.bars, row.bar_count, "15", "15");
    if (!host.last_error().empty()) {
        std::fprintf(stderr, "%s: FAIL run error: '%s'\n",
                     row.name, host.last_error().c_str());
        return false;
    }
    return true;
}

int expect(const char* row, const char* what, double actual, double expected) {
    if (std::abs(actual - expected) <= 1e-9) return 0;
    std::fprintf(stderr, "%s: FAIL %s: %g expected %g\n", row, what, actual, expected);
    return 1;
}

// TradingView, measured 2026-12-09 (run 61, run 91 of the flat-entry class):
// an order the sending bar's equity does not cover never fills; no trade.
// This row does not assert a bar that opens beyond the stop, slippage, or the
// margin call after a fill because those cases were not measured here. The
// engine checks quantity times the fill price, while TradingView checks
// quantity times the stop; there is no fill here on which to observe a margin
// call.
int unfunded_flat_buy_stop_is_refused() {
    const Case row{"unfunded flat buy stop is refused", 100.0, kBars, 4};
    Host host(row);
    if (!run_case(row, host)) return 1;
    if (std::isnan(host.after) || std::isnan(host.next)) {
        std::fprintf(stderr,
                     "%s: NOT COMPARED: position samples at bars 2 and 3 were not observed\n",
                     row.name);
        return 1;
    }
    int failures = 0;
    failures += expect(row.name, "position at bar 2 close", host.after, 0.0);
    failures += expect(row.name, "position at bar 3 close", host.next, 0.0);
    failures += expect(row.name, "fills of the order after it was sent",
                       host.order_fills, 0.0);
    failures += expect(row.name, "closed trades", host.trade_count(), 0.0);
    return failures;
}

// TradingView, measured 2026-12-09 (run 76 of the flat-entry class): an order
// the sending bar's equity covers fills in full at its stop.
// This row does not assert a bar that opens beyond the stop or slippage because
// those cases were not measured here. The engine checks quantity times the fill
// price, while TradingView checks quantity times the stop. It also does not
// assert the position or trade count because the margin call after the fill
// was not measured here.
int funded_flat_buy_stop_fills_in_full() {
    const Case row{"funded flat buy stop fills in full", 99.0, kBars, 4};
    Host host(row);
    if (!run_case(row, host)) return 1;
    int failures = 0;
    failures += expect(row.name, "order fills after it was sent",
                       host.order_fills, 1.0);
    failures += expect(row.name, "fill bar", host.fill_bar, kFillBar);
    failures += expect(row.name, "fill price", host.fill_price, kStop);
    failures += expect(row.name, "closed units", host.closed_units, 0.0);
    failures += expect(row.name, "opened units", host.opened_units, row.quantity);
    return failures;
}
} // namespace

int main() {
    int failures = 0;
    failures += unfunded_flat_buy_stop_is_refused();
    failures += funded_flat_buy_stop_fills_in_full();
    return failures ? 1 : 0;
}
