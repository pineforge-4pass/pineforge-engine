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
//    report must produce the adapter's closed row. A bar of this tape is one
//    price, so a fill stands at its bar's close: the two curves differ by the
//    entry's charge alone, and only while the position is open. With the
//    charge counted when it is paid they are one.
void twin_native_and_adapter_agree(bool as_adapter) {
    const auto bars = feed(60);

    auto spec = report_spec("l2-report-truth-twin");
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    spec.report_every_look = spec.report_entry_fee_when_paid = as_adapter;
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
        // Bought at bar 11's open, sold at bar 31's. The script has paid the
        // entry's charge of 2 at the fill. The program books it with the close.
        const double unpaid = !as_adapter && i >= 11 && i < 31 ? 2.0 : 0.0;
        CHECK(native_report.c.equity_curve[i].equity
              == adapter_report.c.equity_curve[i].equity + unpaid);
        CHECK(native_report.c.equity_curve[i].open_profit
              == adapter_report.c.equity_curve[i].open_profit);
    }
    // Two units bought at 105 close at 100.5, then at 105, and are sold at
    // 104.75: the program's closes run 10000, 9991, 10000, 9995.5, or 9998, 9989,
    // 9998, 9995.5 with the charge paid at the fill. Its rise counts from the
    // lowest close. The script's low moves only while the position is ahead,
    // which it never is.
    // expectation corrected: the program 11 and 0 -> 9 and 9, because its
    // extremes are the walk over its curve; the script keeps 11 and 0.
    CHECK(native_report.c.metrics.equity.max_equity_drawdown == (as_adapter ? 11 : 9));
    CHECK(native_report.c.metrics.equity.max_equity_runup == 9);
    CHECK(adapter_report.c.metrics.equity.max_equity_drawdown == 11);
    CHECK(adapter_report.c.metrics.equity.max_equity_runup == 0);
}

struct Extremes {
    double rise, rise_percent, drop, drop_percent;
};

// Each pair of bars opens and then flattens one position at the next open.
// The initial flat bar lets both hosts submit the first market order. The
// script's account looks after each lot and along each bar. The program's
// looks at each bar's close, and a new best close starts its rise anew.
struct ExcursionTape {
    double capital, tick, units;
    bool short_first;
    std::vector<Bar> bars;
    Extremes script, program;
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
    CHECK(source_host.rise == tape.script.rise);
    CHECK(source_host.up == tape.script.rise_percent);
    CHECK(source_host.drop == tape.script.drop);
    CHECK(source_host.down == tape.script.drop_percent);

    Host native;
    native.calculation = [&](Host& h) {
        if (h.calculations == static_cast<int>(tape.bars.size())) return;
        const int i = h.calculations - 1;
        if (i % 2) h.submit(flat());
        else h.submit(market(i == 0 && tape.short_first ? -tape.units : tape.units, "position"));
    };
    auto settings = report_spec("account-extremes");
    settings.initial_capital = tape.capital;
    settings.allow_zero_capital = true; // As every script's run does.
    settings.price_tick = tape.tick;
    settings.fee_value = 0;
    settings.report_policy = NativeReportPolicy::KernelRecorded;
    run_feed(native, settings, tape.bars);
    completed(native);
    REQUIRE(native.calculations == source_host.step);
    const auto check_report = [&](const BacktestEngine& engine, const Extremes& want) {
        REQUIRE(engine.closed_trade_count() == tape.bars.size() / 2);
        Report report(engine);
        const auto& e = report.c.metrics.equity;
        CHECK(e.max_equity_runup == want.rise);
        CHECK(e.max_equity_runup_pct == want.rise_percent);
        CHECK(e.max_equity_drawdown == want.drop);
        CHECK(e.max_equity_drawdown_pct == want.drop_percent);
    };
    check_report(source_host, tape.script);
    check_report(native, tape.program);
}

void independent_percentage_extremes() {
    // Balances: 1000, 1100, 2600, 600, 1700. Cash winners: 1600 and 2000.
    // expectation corrected: script 160/200, report 1600/2600 and 2000/2600
    // in percent -> 1100/1700 and 798/1000, because the last rise and first dip win.
    // The quoted 79.8% is one double below the result of marking 10 shorts
    // at binary64 179.80. Check the exact mark, without a tolerance.
    constexpr double dip = (179.80 - 100) * 10 / 1000 * 100;
    CHECK(dip == std::nextafter(79.8, 100.0));
    // The program's closes: 1000, 1000, 1100, 1100, 2600, 2600, 600, 600, 1700.
    // The drop is 2000 from the peak 2600. The rise starts anew at 2600, so
    // it is 1100 from the low 600.
    // expectation corrected: program 1600, 1100/1700, 2000, 798/1000 -> 1100,
    // 1100/600, 2000, 2000/2600, because it is measured at its closes.
    check_excursions({1000, 0.01, 10, true,
        {{100,100,100,100,1,0}, {100,179.80,100,100,1,0}, {90,90,90,90,1,0},
         {100,100,100,100,1,0}, {250,250,250,250,1,0},
         {250,250,250,250,1,0}, {50,50,50,50,1,0},
         {50,50,50,50,1,0}, {160,160,160,160,1,0}},
        {1600, 64.70588235294117, 2000, dip},
        {1100, 1100.0 / 600 * 100, 2000, 2000.0 / 2600 * 100}});
}

void zero_capital_extremes() {
    // Open gain 10 gives 10/10. The peak stays zero, so the loss of 5 gives no ratio.
    // The program's closes: 0, 10, -5. The best close is 10, so the drop is 15,
    // and nothing rises after it.
    // expectation corrected: program 10, 100, 5, 0 -> 0, 0, 15, 15/10, because
    // it is measured at its closes.
    check_excursions({0, 0.01, 1, false,
        {{100,100,100,100,1,0}, {100,110,100,110,1,0}, {95,95,95,95,1,0}},
        {10, 100, 5, 0}, {0, 0, 15, 15.0 / 10 * 100}});
}

void half_tick_extremes() {
    // The script: 99.125 rounds up to 99.25, so 10 * 0.75 = 7.50, or 0.75%.
    // The program: each bar closes at 100.
    // expectation corrected: program 7.50, 0.75 -> 0, 0, because it is
    // measured at its closes.
    check_excursions({1000, 0.25, 10, false,
        {{100,100,100,100,1,0}, {100,100,99.125,100,1,0}, {100,100,100,100,1,0}},
        {0, 0, 7.50, 0.75}, {0, 0, 0, 0}});
}

void a_gain_that_goes_again() {
    // Ten units bought at 100 close at 110 and are sold at 100. The script's
    // rise is 100 to 10100. Its peak doesn't take the open gain, so nothing
    // drops. The program's closes are 10000, 10100, 10000: the best close
    // starts the rise anew, and the drop is 100 from 10100.
    check_excursions({10000, 0.01, 10, false,
        {{100,100,100,100,1,0}, {100,110,100,110,1,0}, {100,100,100,100,1,0}},
        {100, 100.0 / 10100 * 100, 0, 0}, {0, 0, 100, 100.0 / 10100 * 100}});
}

}  // namespace

int main() {
    test("twin_native_and_adapter_agree", [] { twin_native_and_adapter_agree(false); });
    test("twin_native_measures_as_the_adapter", [] { twin_native_and_adapter_agree(true); });
    test("independent_percentage_extremes", independent_percentage_extremes);
    test("zero_capital_extremes", zero_capital_extremes);
    test("half_tick_extremes", half_tick_extremes);
    test("a_gain_that_goes_again", a_gain_that_goes_again);
    std::printf("test_native_report_truth_twin: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
