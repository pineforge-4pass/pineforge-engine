#include <pineforge/native_host.hpp>
#include <pineforge/native_toolkit.hpp>
#include <pineforge/run_failure.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>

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
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 5;
    spec.report_policy = NativeReportPolicy::KernelRecorded;
    OneEntry host;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::cerr << "FAIL " << row << ": expected setup Applied, got "
                  << static_cast<int>(setup.status) << "; report NOT COMPARED\n";
        return false;
    }

    // One unit fills at 10. The fee leaves -2, so equity at price p is -2 + (p - 10).
    Bar bars[N]{};
    std::int64_t time = 1'704'067'200'000;
    for (std::size_t i = 0; i < N; ++i, time += 60'000) {
        const double p = i < 2 ? 10 : 12 + curve[i];
        bars[i] = {p, p, p, p, 1, time};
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
    if (equity.max_equity_runup == cash && equity.max_equity_runup_pct == percent) return true;
    std::cerr << "FAIL " << row << ": expected run-up " << cash << " (" << percent
              << "%), got " << equity.max_equity_runup << " (" << equity.max_equity_runup_pct << "%)\n";
    return false;
}
} // namespace

int main() {
    // follows the rule; no measured case: 4 / 2 beats the later 8 / 6.
    const bool recovery = check("recovery", {3, -2, 0, 2, 6}, 8, 200);
    // follows the rule; no measured case: reaching zero counts only in cash.
    const bool zero = check("zero only", {3, -2, 0}, 2, 0);
    // follows the rule; no measured case: zero cannot erase the earlier 4 / 2.
    const bool earlier = check("earlier record", {3, -2, 2, -2, 0}, 4, 200);
    // follows the rule; no measured case: 1 / -1 is negative and cannot beat 0%.
    const bool negative = check("negative high", {3, -2, -1}, 1, 0);
    return recovery && zero && earlier && negative ? 0 : 1;
}
