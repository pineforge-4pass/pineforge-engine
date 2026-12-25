// One new chart and one new input per minute, as in request_input_caller.
// Time the numbers that they take; what the table keeps is checked separately.
#include <pineforge/source/pine_strategy_host.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>

namespace pineforge::source {
namespace {
constexpr std::int64_t bars = 262144;
constexpr std::int64_t stamp(std::int64_t i) { return 1'704'067'200'000LL + i * 60'000; }

struct Host final : PineStrategyHost {
    void on_source_bar(const Bar&) override {}
};
} // namespace

struct ReportSinkEquityTestAccess {
    static int measure(double reference) {
        Host host;
        host.pine_security_states_.try_emplace(0);
        NativeInputContext input{};
        const auto start = std::chrono::steady_clock::now();
        for (std::int64_t i = 0; i < bars; ++i) {
            const auto time = stamp(i);
            input.input_index = static_cast<int>(i);
            input.input_interval.open_ms = input.script_interval.open_ms = time;
            input.script_interval.last_traded_close_ms = time + 60'000;
            const auto caller = host.request_input_caller(input);
            const auto expected = static_cast<std::uint64_t>(2 * i + 2);
            if (caller != expected || host.request_chart_caller_for(time) != expected - 1) {
                std::cerr << "NOT COMPARED bar=" << i << " chart=" << host.request_chart_caller_for(time)
                          << '/' << expected - 1 << " input=" << caller << '/' << expected << '\n';
                return 1;
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto& rows = host.request_caller_ids_.rows();
        if (rows.size() != 1 || rows.front().caller != 2 * bars || host.request_chart_callers_.size() != 2) {
            std::cerr << "NOT COMPARED inputs kept=" << rows.size() << "/1 chart bars kept="
                      << host.request_chart_callers_.size() << "/2\n";
            return 1;
        }
        const double ns = std::chrono::duration<double, std::nano>(elapsed).count() / bars;
        std::cout << std::setprecision(12) << "CALLER_SCRATCH bars=" << bars << " ns_per_bar=" << ns;
        if (reference) std::cout << " ratio=" << ns / reference;
        std::cout << '\n';
        return reference && ns > 1.05 * reference ? 1 : 0;
    }
};
} // namespace pineforge::source

int main(int argc, char** argv) {
    char* end = nullptr;
    const double reference = argc == 2 ? std::strtod(argv[1], &end) : 0;
    if (argc > 2 || (argc == 2 && (*end || !std::isfinite(reference) || reference <= 0))) {
        std::cerr << "usage: bench_caller_scratch [v1.16.0-ns-per-bar]\n";
        return 2;
    }
    return pineforge::source::ReportSinkEquityTestAccess::measure(reference);
}
