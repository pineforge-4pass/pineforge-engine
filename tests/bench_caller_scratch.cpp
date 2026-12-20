// One new chart and one new input per minute, as in request_input_caller.
// Time admission through the host's catalog; audit its ordered fold separately.
#include <pineforge/source/pine_strategy_host.hpp>
#if __has_include(<pineforge/detail/native_rows.hpp>)
#include <pineforge/detail/scratch_file.hpp>
#endif

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>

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
#if __has_include(<pineforge/detail/native_rows.hpp>)
        // Same shared scratch owner as BacktestEngine::run. Earlier archives
        // keep the entire catalog in the ordered map.
        using Run = ::pineforge::detail::ScratchRun;
        Run::Scope scratch(std::make_shared<Run>(CacheDefaults::default_history_bytes));
#endif
        Host host;
        const auto start = std::chrono::steady_clock::now();
        for (std::int64_t i = 0; i < bars; ++i) {
            const auto time = stamp(i);
            const auto chart = host.request_caller_id({2, time, i, time, 0, {}});
            const auto input = host.request_caller_id({1, i, time, time, 0, {}});
            const auto expected = static_cast<std::uint64_t>(2 * i + 1);
            if (chart != expected || input != expected + 1) {
                std::cerr << "NOT COMPARED bar=" << i << " chart=" << chart << '/' << expected
                          << " input=" << input << '/' << expected + 1 << '\n';
                return 1;
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto& ids = host.request_caller_ids_;
        std::int64_t rows = 0;
        bool valid = true;
        ids.for_each([&](const auto& key, std::int64_t second, std::uint64_t id) {
            const bool input = rows < bars;
            const auto i = input ? rows : rows - bars;
            const auto time = stamp(i);
            valid &= key.kind == (input ? 1 : 2) && key.first == (input ? i : time)
                && second == (input ? time : i) && key.third == time
                && key.occurrence == 0 && key.text.empty()
                && id == static_cast<std::uint64_t>(2 * i + (input ? 2 : 1));
            ++rows;
        });
        if (!valid || rows != 2 * bars || ids.size() != 2 * bars) {
            std::cerr << "NOT COMPARED ordered=" << valid << "/1 rows=" << rows << '/' << 2 * bars
                      << " size=" << ids.size() << '/' << 2 * bars << '\n';
            return 1;
        }
        const double ns = std::chrono::duration<double, std::nano>(elapsed).count() / bars;
        std::cout << std::setprecision(12) << "CALLER_SCRATCH bars=" << bars
                  << " rows=" << rows << " ns_per_bar=" << ns;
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
