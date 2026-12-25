#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <optional>
#include <string>

// The C call of a strategy module that hands the caller's number on.
extern "C" void run_backtest_full(pf_strategy_t strategy, pf_bar_t* bars, int n, const char* input_tf,
                                  const char* script_tf, int bar_magnifier, int magnifier_samples,
                                  pf_magnifier_distribution_t magnifier_dist, pf_report_t*) {
    static_cast<pineforge::BacktestEngine*>(strategy)->run(
        reinterpret_cast<const pineforge::Bar*>(bars), n, input_tf, script_tf, bar_magnifier,
        magnifier_samples, static_cast<pineforge::MagnifierDistribution>(magnifier_dist));
}

namespace {
using namespace pineforge;

int declaration = 0;
int reads = 0;

// Buy ten at 100. Equity is 10 * price - 450, required margin is
// 5 * price. Both lows are below the margin threshold of 90.
std::array<Bar, 6> bars{{
    {100, 100, 100, 100, 1, 120'000},
    {100, 100, 100, 100, 1, 180'000},
    {100, 100, 100, 100, 1, 240'000},
    {100, 100, 100, 100, 1, 300'000},
    {100, 100,  80, 100, 1, 360'000},
    {100, 100,  70, 100, 1, 420'000},
}};
const int n = static_cast<int>(bars.size());

class LeveragedLong final : public source::PineStrategyHost {
public:
    LeveragedLong() {
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_string("currency", "USD");
        set_syminfo_metadata("qty_step", 1);
        source::PineStrategyConfig config;
        config.initial_capital = 550;
        config.margin_long = 50;
        config.default_qty_value = 10;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("buy", true);
    }
};

// The number goes through the C call. Without one, the C++ calls keep their default.
bool first_call(const char* row, int declared, double expected, std::optional<int> magnifier,
                bool with_inputs = false) {
    declaration = declared;
    reads = 0;
    LeveragedLong host;
    if (magnifier)
        run_backtest_full(static_cast<BacktestEngine*>(&host), reinterpret_cast<pf_bar_t*>(bars.data()),
                          n, "1", "2", *magnifier, 4, PF_MAGNIFIER_ENDPOINTS, nullptr);
    else if (with_inputs)
        host.run(bars.data(), n, "1", "2", InputsMap{}, SymInfo{});
    else
        host.run(bars.data(), n, "1", "2");
    if (host.last_run_status() != 0 || !host.last_error().empty() || !host.trade_count()) {
        std::cerr << row << " NOT COMPARED: expected a completed run with a margin call at "
                  << expected << ", got status " << host.last_run_status() << ", error '"
                  << host.last_error() << "' and " << host.trade_count() << " trades\n";
        return false;
    }
    const Trade first = host.get_trade(0);
    // Case a: "expected = the first margin call the magnifier gives;"
    // Case c: "no declaration and no setting: the chart-bar margin call (the default), as a control."
    if (first.close_cause == execution::CloseCause::Liquidation && first.exit_price == expected)
        return true;
    std::cerr << row << " FAIL: expected a first margin call at " << expected
              << ", got '" << first.exit_comment << "' at " << first.exit_price << '\n';
    return false;
}

// run(bars, n) has no switch. Its chart bars are the input bars, so the first
// margin call is the same either way. The report says what the run used.
bool plain_run(const char* row, int declared) {
    declaration = declared;
    LeveragedLong host;
    host.run(bars.data(), n);
    ReportC report{};
    host.fill_report(&report);
    const int used = report.bar_magnifier_enabled;
    BacktestEngine::free_report(&report);
    if (host.last_run_status() == 0 && host.last_error().empty() && used == declared) return true;
    std::cerr << row << " FAIL: expected a completed run with bar_magnifier_enabled " << declared
              << ", got " << used << ", status " << host.last_run_status() << " and error '"
              << host.last_error() << "'\n";
    return false;
}

// A stream runs without the magnifier. Its warnings say so when the script declares it.
bool stream(const char* row, int declared, const std::string& warnings) {
    declaration = declared;
    LeveragedLong host;
    const bool begun = host.stream_begin(bars.data(), n, "1", "1");
    ReportC report{};
    host.fill_report(&report);
    const int used = report.bar_magnifier_enabled;
    BacktestEngine::free_report(&report);
    const std::string listed = strategy_get_run_warnings(static_cast<BacktestEngine*>(&host));
    if (begun && host.last_error().empty() && !used && listed == warnings) return true;
    std::cerr << row << " FAIL: expected a stream with bar_magnifier_enabled 0 and the warnings "
              << warnings << ", got " << (begun ? "a stream" : "no stream") << " with " << used
              << ", the warnings " << listed << " and error '" << host.last_error() << "'\n";
    return false;
}
} // namespace

// Stand in for the compiled module. Zero reports no declaration.
extern "C" int strategy_declares_bar_magnifier() {
    ++reads;
    return declaration;
}

int main() {
    // Ruling: "the script's use_bar_magnifier declaration takes effect ONCE,
    // before the run opens and before the first price is delivered."
    // docs/order-machine.md:189 "Walk each smaller bar in turn by rule 1."
    // docs/order-machine.md:699 "The account looks at each pause, at the closing
    // looks of rule 3a and after each lot a fill closes, cuts or opens."
    // A negative number means the caller gave no switch: the declaration counts.
    bool ok = first_call("declared, not given", 1, 80, -1);
    if (ok && reads != 1) {
        std::cerr << "declared, not given FAIL: expected one declaration read, got " << reads << '\n';
        ok = false;
    }
    // Generated code asks for this mark before it hands on a negative number.
#if PINEFORGE_HAS_BAR_MAGNIFIER_NOT_GIVEN_V1 != 1
    std::cerr << "mark FAIL: expected PINEFORGE_HAS_BAR_MAGNIFIER_NOT_GIVEN_V1 to be 1\n";
    ok = false;
#endif

    // Ruling: "Everybody who says nothing keeps what the script declares, as TradingView does."
    // The defaults of the C++ calls and the calls without a switch say nothing.
    ok &= first_call("declared, run() default", 1, 80, std::nullopt);
    ok &= first_call("declared, run() with inputs, default", 1, 80, std::nullopt, true);
    ok &= plain_run("declared, run(bars, n)", 1);
    // docs/pages/magnifier.md:37 "The bar magnifier works on history only."
    // docs/pages/public-contract.md:192 names the warning.
    ok &= stream("declared, stream", 1, "[{\"args\":{},\"code\":\"bar_magnifier_not_live\"}]");

    // expectation corrected: 80 -> 70, because the run is off when the caller says 0.
    ok &= first_call("declared magnifier", 1, 70, 0);  // "The caller's switch decides, as in 1.16.0."
    ok &= first_call("declared, caller 1", 1, 80, 1);

    // Ruling: "The run's explicit settings (StrategyOverrides) rank over the
    // declaration; an unset field never overrides; the engine default (off) is last."
    // docs/order-machine.md:144 "A bar is walked from its open over the nearer
    // extreme and the other extreme to its close."
    ok &= first_call("no declaration", 0, 70, 0);
    ok &= first_call("no declaration, not given", 0, 70, -1);
    ok &= plain_run("no declaration, run(bars, n)", 0);
    ok &= stream("no declaration, stream", 0, "[]");

    // Ruling: "A host begin argument set to true keeps its effect today (the
    // magnifier is on)." No declaration and the begin argument on: the same
    // bars give the magnifier's first margin call, the value the declared
    // case expects.
    ok &= first_call("begin argument", 0, 80, 1);
    return ok ? 0 : 1;
}
