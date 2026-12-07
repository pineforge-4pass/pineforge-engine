/*
 * test_issue_1371_selected_window_other_chart_timeframes.cpp -- #1371: a
 * selected window on a chart timeframe the selected-window planner does not
 * plan is refused at run begin as window_mode_unsupported with capability
 * selected_window_chart_timeframe and the chart's timeframe, before any bar
 * runs; never as engine_invariant.
 *
 * The 1D and 1W own-bar charts, the "60" control, an off-grid start and a
 * chart time zone that differs from the exchange's are covered by
 * test_n_day_chart_timeframe (selectors 31 and 32). This file covers the
 * issue's other example: intraday and second timeframes outside the planner's
 * intraday tokens ("2", "45", "1S"), which the issue says take the same path.
 */

#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t second = 1000;
constexpr std::int64_t minute = 60 * second;
// An invented UTC day start.
constexpr std::int64_t base = 11'000LL * 86'400'000LL;

class Recorder final : public source::PineStrategyHost {
public:
    std::vector<std::int64_t> rows;

    Recorder() {
        source::PineStrategyConfig config;
        config.initial_capital = 1'000'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) override {
        rows.push_back(bar.timestamp);
        if (pine_bar_index() == 1) strategy_entry("L", true);
        if (pine_bar_index() == 2) strategy_close("L");
    }
};

int failures = 0;

void expect(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL #1371 %s\n", what.c_str());
}

// Four bars on the timeframe's own grid and a window from the first bar's open
// to one interval after the last; the input and chart timeframes are equal.
void refused(const std::string& tf, std::int64_t interval) {
    std::vector<Bar> bars;
    for (int i = 0; i < 4; ++i) {
        const double p = 50.0 + i;
        bars.push_back({p, p + 1.0, p - 1.0, p, 1.0, base + i * interval});
    }
    pf_selected_window_config_v1 window{};
    window.struct_size = sizeof window;
    window.version = 1;
    window.start_ms = bars.front().timestamp;
    window.end_ms = bars.back().timestamp + interval;

    Recorder chart;
    auto handle = static_cast<pf_strategy_t>(&chart);
    strategy_set_syminfo_timezone(handle, "UTC");
    strategy_set_syminfo_session(handle, "24x7");
    const std::string name = "chart timeframe \"" + tf + "\": ";
    expect(strategy_set_selected_window_v1(handle, &window) == 0,
           name + "the window is accepted when it is set");
    chart.run(bars.data(), static_cast<int>(bars.size()), tf, tf, false, 4,
              MagnifierDistribution::ENDPOINTS);

    const std::string code = strategy_get_last_error_code(handle);
    const std::string args = strategy_get_last_error_args(handle);
    std::printf("#1371 %s code '%s' args '%s' status %d bars run %zu\n", name.c_str(),
                code.c_str(), args.c_str(), chart.last_run_status(), chart.rows.size());
    expect(code != "engine_invariant", name + "the refusal is not an engine invariant failure");
    expect(code == "window_mode_unsupported",
           name + "the run is refused as window_mode_unsupported, got '" + code + "'");
    expect(args == "{\"capability\":\"selected_window_chart_timeframe\",\"timeframe\":\"" + tf + "\"}",
           name + "the refusal names capability selected_window_chart_timeframe and the chart "
                  "timeframe, got '" + args + "'");
    expect(chart.last_run_status() != 0, name + "the run reports a failure status");
    expect(chart.native_state().kind == NativeLifecycleKind::Failed,
           name + "the run ends in the failed state");
    expect(chart.rows.empty(), name + "no bar runs before the refusal");
    expect(chart.closed_trade_count() == 0, name + "no trade closes");
    expect(chart.report_trade_count() == 0, name + "no trade is reported");
}

}  // namespace

int main() {
    refused("2", 2 * minute);
    refused("45", 45 * minute);
    refused("1S", second);
    if (failures) std::printf("#1371: %d check(s) failed\n", failures);
    else std::printf("#1371: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
