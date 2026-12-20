// R5 L2 report-truth, the §3.1b twin: one rule through the bare native host
// recording its own report and through the adapter recording the curve
// itself. This half binds pineforge/source, so tests/CMakeLists.txt registers
// it only when PINEFORGE_BUILD_SOURCE_LAYER is ON; the native witnesses live in
// tests/test_native_report_truth.cpp and run in the kernel-only profile.
#include "native_report_truth_fixture.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <vector>

using namespace r4_test;
using namespace l2_fixture;

namespace {

// ── Adapter twin ────────────────────────────────────────────────────────
// The same rule expressed in source commands. Nothing here configures a
// native report policy: the adapter keeps HostRecorded and records the curve
// itself, which is exactly what the twin has to show is equivalent.
class TwinAdapterProbe final : public pineforge::source::PineStrategyHost {
public:
    TwinAdapterProbe() {
        pineforge::source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 2.0;
        config.pyramiding = 1;
        config.slippage = 0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 2.0;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar&) override {
        const int index = seen_++;
        if (index == 10) strategy_entry("L", true, na<double>(), na<double>(), 2.0);
        else if (index == 30) strategy_close("L");
    }

private:
    int seen_ = 0;
};

void twin_native_rule(Host& host) {
    switch (host.calculations - 1) {
    case 10: host.submit(market(2.0, "twin-enter")); break;
    case 30: host.submit(market(-2.0, "twin-exit")); break;
    default: break;
    }
}

// 4. §3.1b twin: one rule, two hosts. The bare native host recording its own
//    report must produce the adapter's closed row and the adapter's curve.
void twin_native_and_adapter_agree() {
    const auto bars = feed(60);

    auto spec = report_spec("l2-report-truth-twin");
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    Host native;
    native.calculation = twin_native_rule;
    run_feed(native, spec, bars);
    completed(native);

    TwinAdapterProbe adapter;
    adapter.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(adapter.last_error().empty());

    Report native_report(native);
    Report adapter_report(adapter);

    REQUIRE(native_report.c.trades_len == 1);
    REQUIRE(adapter_report.c.trades_len == native_report.c.trades_len);
    for (int i = 0; i < native_report.c.trades_len; ++i) {
        const TradeC& left = native_report.c.trades[i];
        const TradeC& right = adapter_report.c.trades[i];
        CHECK(left.entry_time == right.entry_time);
        CHECK(left.exit_time == right.exit_time);
        CHECK(left.entry_price == right.entry_price);
        CHECK(left.exit_price == right.exit_price);
        CHECK(left.qty == right.qty);
        CHECK(left.pnl == right.pnl);
        CHECK(left.commission == right.commission);
        CHECK(left.is_long == right.is_long);
    }

    REQUIRE(native_report.c.equity_curve_len == 60);
    REQUIRE(adapter_report.c.equity_curve_len == native_report.c.equity_curve_len);
    for (std::int64_t i = 0; i < native_report.c.equity_curve_len; ++i) {
        CHECK(native_report.c.equity_curve[i].time_ms
              == adapter_report.c.equity_curve[i].time_ms);
        CHECK(native_report.c.equity_curve[i].equity
              == adapter_report.c.equity_curve[i].equity);
        CHECK(native_report.c.equity_curve[i].open_profit
              == adapter_report.c.equity_curve[i].open_profit);
    }
    CHECK(native_report.c.metrics.equity.max_equity_drawdown
          == adapter_report.c.metrics.equity.max_equity_drawdown);
    CHECK(native_report.c.metrics.equity.max_equity_runup
          == adapter_report.c.metrics.equity.max_equity_runup);
}

// Each pair of bars opens and then flattens one position at the next open.
// The initial flat bar lets both hosts submit the first market order.
struct ExcursionTape {
    double capital, tick, units;
    bool short_first;
    std::vector<Bar> bars;
    double rise, rise_percent, drop, drop_percent;
};

struct ExcursionSource final : source::PineStrategyHost {
    const ExcursionTape& tape;
    int step = 0;
    double rise = 0, up = 0, drop = 0, down = 0;

    explicit ExcursionSource(const ExcursionTape& t) : tape(t) {
        source::PineStrategyConfig config;
        config.initial_capital = t.capital;
        config.margin_long = config.margin_short = 0;
        config.commission_value = 0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = t.units;
        configure_pine_strategy(config);
        set_syminfo_mintick(t.tick);
        set_syminfo_pointvalue(1);
    }
    void on_source_bar(const Bar&) override {
        rise = max_runup_;
        up = max_runup_percent();
        drop = max_drawdown_;
        down = max_drawdown_percent();
        const int i = step++;
        if (step == static_cast<int>(tape.bars.size())) return;
        if (i % 2) strategy_close("position");
        else strategy_entry("position", i != 0 || !tape.short_first);
    }
};

void check_excursions(ExcursionTape tape) {
    for (std::size_t i = 0; i < tape.bars.size(); ++i)
        tape.bars[i].timestamp = T + static_cast<std::int64_t>(i) * 60000;
    ExcursionSource source_host(tape);
    source_host.run(tape.bars.data(), static_cast<int>(tape.bars.size()), "1", "1");
    REQUIRE(source_host.last_error().empty());
    REQUIRE(source_host.step == static_cast<int>(tape.bars.size()));
    CHECK(source_host.rise == tape.rise);
    CHECK(source_host.up == tape.rise_percent);
    CHECK(source_host.drop == tape.drop);
    CHECK(source_host.down == tape.drop_percent);

    Host native;
    native.calculation = [&](Host& h) {
        if (h.calculations == static_cast<int>(tape.bars.size())) return;
        const int i = h.calculations - 1;
        if (i % 2) h.submit(flat());
        else h.submit(market(i == 0 && tape.short_first ? -tape.units : tape.units, "position"));
    };
    auto settings = report_spec("account-extremes");
    settings.initial_capital = tape.capital;
    settings.price_tick = tape.tick;
    settings.fee_value = 0;
    settings.report_policy = NativeReportPolicy::KernelRecorded;
    run_feed(native, settings, tape.bars);
    completed(native);
    REQUIRE(native.calculations == source_host.step);
    for (const BacktestEngine* engine : {static_cast<const BacktestEngine*>(&source_host),
                                         static_cast<const BacktestEngine*>(&native)}) {
        REQUIRE(engine->closed_trade_count() == tape.bars.size() / 2);
        Report report(*engine);
        const auto& e = report.c.metrics.equity;
        CHECK(e.max_equity_runup == tape.rise);
        CHECK(e.max_equity_runup_pct == tape.rise_percent);
        CHECK(e.max_equity_drawdown == tape.drop);
        CHECK(e.max_equity_drawdown_pct == tape.drop_percent);
    }
}

void independent_percentage_extremes() {
    // Balances: 1000, 1100, 2600, 600, 1700. Cash winners: 1600 and 2000.
    // expectation corrected: script 160/200, report 1600/2600 and 2000/2600
    // in percent -> 1100/1700 and 798/1000, because the last rise and first dip win.
    // The quoted 79.8% is one double below the result of marking 10 shorts
    // at binary64 179.80. Check the exact mark on both hosts, without a tolerance.
    constexpr double dip = (179.80 - 100) * 10 / 1000 * 100;
    CHECK(dip == std::nextafter(79.8, 100.0));
    check_excursions({1000, 0.01, 10, true,
        {{100,100,100,100,1,0}, {100,179.80,100,100,1,0}, {90,90,90,90,1,0},
         {100,100,100,100,1,0}, {250,250,250,250,1,0},
         {250,250,250,250,1,0}, {50,50,50,50,1,0},
         {50,50,50,50,1,0}, {160,160,160,160,1,0}},
        1600, 64.70588235294117, 2000, dip});
}

void zero_capital_extremes() {
    // Open gain 10 gives 10/10. The peak stays zero, so the loss of 5 gives no ratio.
    check_excursions({0, 0.01, 1, false,
        {{100,100,100,100,1,0}, {100,110,100,110,1,0}, {95,95,95,95,1,0}},
        10, 100, 5, 0});
}

void half_tick_extremes() {
    // Both rules: 99.125 rounds up to 99.25, so 10 * 0.75 = 7.50, or 0.75%.
    check_excursions({1000, 0.25, 10, false,
        {{100,100,100,100,1,0}, {100,100,99.125,100,1,0}, {100,100,100,100,1,0}},
        0, 0, 7.50, 0.75});
}

}  // namespace

int main() {
    test("twin_native_and_adapter_agree", twin_native_and_adapter_agree);
    test("independent_percentage_extremes", independent_percentage_extremes);
    test("zero_capital_extremes", zero_capital_extremes);
    test("half_tick_extremes", half_tick_extremes);
    std::printf("test_native_report_truth_twin: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
