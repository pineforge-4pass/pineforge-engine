#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>
#include <pineforge/run_failure.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

struct OneEntry final : NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        if (context.coordinate.interval_index == 0)
            (void)submit({native_order::Transact{1.0}, "entry", ""});
    }
};

template<std::size_t N>
bool check(const char* row, const double (&curve)[N], double cash, double percent) {
    NativeRunSpec spec;
    spec.identity = {"runup-zero-high", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "sample";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 3;
    spec.point_value = spec.price_tick = spec.account_fx = 1;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    OneEntry host;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "FAIL " << row << ": expected setup Applied, got "
                  << static_cast<int>(setup.status) << "; report NOT COMPARED\n";
        return false;
    }

    // One unit fills at the second bar's open, at 10. Equity at the close p is
    // 3 + (p - 10).
    Bar bars[N]{};
    std::int64_t time = 1'704'067'200'000;
    for (std::size_t i = 0; i < N; ++i, time += 60'000) {
        const double p = 7 + curve[i];
        bars[i] = i == 1 ? Bar{10, 10, p, p, 1, time} : Bar{p, p, p, p, 1, time};
    }
    host.run(bars, static_cast<int>(N));
    if (host.last_run_status() || !host.last_error().empty()) {
        std::cerr << "FAIL " << row << ": expected run status 0, got " << host.last_run_status()
                  << ": " << host.last_error() << "; report NOT COMPARED\n";
        return false;
    }

    ReportC report{};
    try {
        host.fill_report(&report);
    } catch (const std::exception& error) {
        host.free_report(&report);
        const auto failure = classify_run_failure(error);
        std::cerr << "FAIL " << row << ": " << error.what();
        if (failure.args) std::cerr << ' ' << *failure.args;
        std::cerr << '\n';
        return false;
    }
    const auto equity = report.metrics.equity;
    bool matched = report.equity_curve_len == static_cast<std::int64_t>(N) && report.equity_curve;
    if (!matched)
        std::cerr << "FAIL " << row << ": expected " << N << " equity points, got "
                  << report.equity_curve_len << "; run-up NOT COMPARED\n";
    for (std::size_t i = 0; matched && i < N; ++i) {
        matched = report.equity_curve[i].equity == curve[i];
        if (!matched)
            std::cerr << "FAIL " << row << ": expected equity[" << i << "] " << curve[i]
                      << ", got " << report.equity_curve[i].equity << "; run-up NOT COMPARED\n";
    }
    host.free_report(&report);
    if (!matched) return false;
    const bool same_percent = std::isnan(percent) ? std::isnan(equity.max_equity_runup_pct)
                                                  : equity.max_equity_runup_pct == percent;
    if (equity.max_equity_runup == cash && same_percent) return true;
    std::cerr << "FAIL " << row << ": expected run-up " << cash << " (" << percent
              << "%), got " << equity.max_equity_runup << " (" << equity.max_equity_runup_pct << "%)\n";
    return false;
}
} // namespace

int main() {
    // A program's rise is a part of the low it left, and a low at or below
    // zero gives no percentage. A new best close starts the rise anew.
    constexpr double none = std::numeric_limits<double>::quiet_NaN();
    // expectation corrected: 8 and 200% -> 4 and none, because the rise from
    // -2 ends at 2 and the close at 6 is a new best.
    const bool recovery = check("recovery", {3, -2, 0, 2, 6}, 4, none);
    // expectation corrected: 0% -> none, here and below, because the low is -2.
    const bool zero = check("zero only", {3, -2, 0}, 2, none);
    // expectation corrected: 200% -> none, for the same low of -2.
    const bool earlier = check("earlier record", {3, -2, 2, -2, 0}, 4, none);
    const bool negative = check("negative high", {3, -2, -1}, 1, none);
    // The best close of 4 starts anew; from 2 to 3 is a rise of 1, half of the low.
    const bool above = check("low above zero", {3, -2, 4, 2, 3}, 1, 50);
    return recovery && zero && earlier && negative && above ? 0 : 1;
}
