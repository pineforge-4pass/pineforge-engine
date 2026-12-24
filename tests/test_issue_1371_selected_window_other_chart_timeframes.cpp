/*
 * test_issue_1371_selected_window_other_chart_timeframes.cpp -- #1371: a
 * selected window runs on the intraday and second chart timeframes "2", "45"
 * and "1S", and gives the bars and the trade of the run without a window.
 *
 * docs/pages/public-contract.md: a range "works on every chart timeframe", and
 * "A range over all supplied bars gives the trades of the run without a
 * range."
 *
 * Charts of days, weeks and months are in test_n_day_chart_timeframe
 * (selectors 8, 12 and 31).
 */

#include <pineforge/engine.hpp>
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

// Four bars on the timeframe's own grid, first alone and then with a window
// from the first bar's open to one interval after the last; the input and
// chart timeframes are equal. The bars open at 50, 51, 52 and 53.
void runs(const std::string& tf, std::int64_t interval) {
    std::vector<Bar> bars;
    std::vector<std::int64_t> opens;
    for (int i = 0; i < 4; ++i) {
        const double p = 50.0 + i;
        opens.push_back(base + i * interval);
        bars.push_back({p, p + 1.0, p - 1.0, p, 1.0, opens.back()});
    }
    pf_selected_window_config_v1 window{};
    window.struct_size = sizeof window;
    window.version = 1;
    window.start_ms = opens.front();
    window.end_ms = opens.back() + interval;

    for (const bool selected : {false, true}) {
        Recorder chart;
        auto handle = static_cast<pf_strategy_t>(&chart);
        strategy_set_syminfo_timezone(handle, "UTC");
        strategy_set_syminfo_session(handle, "24x7");
        const std::string name = "chart timeframe \"" + tf + "\" "
            + (selected ? "with" : "without") + " a window: ";
        if (selected)
            expect(strategy_set_selected_window_v1(handle, &window) == 0,
                   name + "the window is accepted when it is set");
        chart.run(bars.data(), static_cast<int>(bars.size()), tf, tf, false, 4,
                  MagnifierDistribution::ENDPOINTS);

        // expectation corrected: window_mode_unsupported -> the run, because a
        // range works on every chart timeframe.
        const std::string code = strategy_get_last_error_code(handle);
        expect(code.empty() && chart.last_run_status() == 0,
               name + "the run succeeds, got '" + code + "'");
        expect(chart.rows == opens, name + "each bar runs once");
        // The entry of bar 1 fills at the open of bar 2 and its close at the
        // open of bar 3.
        expect(chart.closed_trade_count() == 1, name + "one trade closes");
        if (chart.closed_trade_count() != 1) continue;
        const Trade& trade = chart.closed_trade(0);
        expect(trade.entry_time == opens[2] && trade.entry_price == 52.0,
               name + "the trade opens on the third bar at 52");
        expect(trade.exit_time == opens[3] && trade.exit_price == 53.0,
               name + "the trade closes on the fourth bar at 53");
    }
}

}  // namespace

int main() {
    runs("2", 2 * minute);
    runs("45", 45 * minute);
    runs("1S", second);
    if (failures) std::printf("#1371: %d check(s) failed\n", failures);
    else std::printf("#1371: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
