// A program's extremes inside a selected window: the closes of its bars alone.
#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>
#include <pineforge/selected_window.h>
#include <cstdio>

namespace pineforge {
inline namespace engine_script_run_v23 {
int native_set_selected_window_v1(BacktestEngine*, const pf_selected_window_config_v1*) noexcept;
}
}

using namespace pineforge;

namespace {
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t minute = 60000;

struct Window final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.script_bar_open_ms == start)
            (void)submit({native_order::Transact{1}, "entry", ""});
    }
};
}

int main() {
    Window host;
    NativeRunSpec spec;
    spec.identity = {"window", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    const auto setup = host.configure_native(spec).status;
    if (setup != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "window NOT COMPARED: native status %d/%d\n",
                     static_cast<int>(setup), static_cast<int>(NativeSetupStatus::Applied));
        return 1;
    }
    const pf_selected_window_config_v1 window{sizeof window, 1, start, start + 4 * minute};
    if (const int status = native_set_selected_window_v1(&host, &window); status != 0) {
        std::fprintf(stderr, "window NOT COMPARED: selection status %d/0\n", status);
        return 1;
    }
    const Bar bars[] = {{50, 150, 40, 50, 1, start - minute},
                        {100, 100, 100, 100, 1, start},
                        {100, 107, 99, 103, 1, start + minute},
                        {103, 104, 90, 98, 1, start + 2 * minute},
                        {98, 120, 98, 101, 1, start + 3 * minute}};
    host.run(bars, 5);
    if (!host.last_error().empty()) {
        std::fprintf(stderr, "window NOT COMPARED: run error '%s'/''\n", host.last_error().c_str());
        return 1;
    }
    ReportC report{};
    host.fill_report(&report);
    const auto e = report.metrics.equity;
    // The position opens at 100. The window's closes give 1000, 1003, 998 and
    // 1001: a drop of 5 from 1003 and a rise of 3 from 998.
    // expectation corrected: 7 and 1 -> 3 and 5, because a program's extremes
    // are measured at the closes and not at a bar's high and low.
    constexpr double up = 3.0 / 998 * 100;
    constexpr double down = 5.0 / 1003 * 100;
    BacktestEngine::free_report(&report);
    if (e.max_equity_runup == 3 && e.max_equity_runup_pct == up
        && e.max_equity_drawdown == 5 && e.max_equity_drawdown_pct == down) return 0;
    std::fprintf(stderr, "FAIL window: rise %.17g/3 (%.17g/%.17g%%), drop %.17g/5 (%.17g/%.17g%%)\n",
                 e.max_equity_runup, e.max_equity_runup_pct, up,
                 e.max_equity_drawdown, e.max_equity_drawdown_pct, down);
    return 1;
}
