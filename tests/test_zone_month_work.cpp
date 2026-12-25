// SPDX-License-Identifier: Apache-2.0
// The month of an equity point asks the chart's zone only near a month's border,
// where the zone decides it, and once. Every key is compared with libc's own.
#include <pineforge/metrics.hpp>
#include <pineforge/metrics_fold.hpp>
#include <pineforge/native_host.hpp>

#include "../src/timezone.hpp"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <dlfcn.h>
#include <iostream>
#include <vector>

namespace {

std::size_t conversions = 0;

std::tm* libc_local(const std::time_t* seconds, std::tm* out) {
    static const auto real =
        reinterpret_cast<std::tm* (*)(const std::time_t*, std::tm*)>(dlsym(RTLD_NEXT, "localtime_r"));
    return real(seconds, out);
}

} // namespace

// Count the questions to the zone, including those inside inlined lookups.
extern "C" std::tm* localtime_r(const std::time_t* seconds, std::tm* out) noexcept {
    ++conversions;
    return libc_local(seconds, out);
}

namespace {

using namespace pineforge;

class SummaryHost final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void record(const std::vector<pf_equity_point_t>& points, const char* zone) {
        active_equity_report_mode_ = ReportMode::SUMMARY_ONLY;
        chart_timezone_ = zone;
        for (const auto& point : points) record_equity_point(point.time_ms);
    }
};

int check(const char* zone) {
    // Fourteen months of ten-minute bars from the last day of 2023.
    constexpr std::int64_t start = 1703980800000, step = 600000, n = 14 * 30 * 144;
    std::vector<pf_equity_point_t> points;
    std::vector<std::int64_t> months;
    {
        const tz_util::ScopedTimezone guard(zone);
        for (std::int64_t i = 0; i < n; ++i) {
            const std::int64_t at = start + i * step;
            const std::time_t seconds = at / 1000;
            std::tm local{};
            libc_local(&seconds, &local);
            months.push_back((local.tm_year + std::int64_t{1900}) * 12 + local.tm_mon);
            points.push_back({at, 10000.0 + static_cast<double>(i % 97), 0.0});
        }
    }
    conversions = 0;
    for (std::int64_t i = 0; i < n; ++i) {
        const auto month = metrics::equity_month_key(points[i].time_ms, zone);
        if (month == months[i]) continue;
        std::cerr << "FAIL: " << zone << ", point " << i << ", month " << month << '/'
                  << months[i] << '\n';
        return 1;
    }
    const auto asked = conversions;
    if (!asked) {
        std::cerr << "NOT COMPARED: " << zone << ", no question to the zone was counted\n";
        return 1;
    }
    // 52 of the 672 to 744 hours of a month lie within 26 hours of its border.
    if (asked * 10 > static_cast<std::size_t>(n)) {
        std::cerr << "FAIL: " << zone << ", " << asked << " questions for " << n << " points\n";
        return 1;
    }
    // The report walks its points twice for the monthly ratios.
    conversions = 0;
    (void)metrics::compute_equity_stats(points.data(), n, 10000.0, zone, 1.0, 1.0, 0, 0.0);
    if (conversions != 2 * asked) {
        std::cerr << "FAIL: " << zone << ", " << conversions << " questions of the report, expected "
                  << 2 * asked << '\n';
        return 1;
    }
    // A summary replaces its held point at the next one, and knows its month already.
    SummaryHost host;
    conversions = 0;
    host.record(points, zone);
    if (conversions != asked) {
        std::cerr << "FAIL: " << zone << ", " << conversions << " questions of the summary, expected "
                  << asked << '\n';
        return 1;
    }
    return 0;
}

} // namespace

int main() {
    // The last two lie as far from UTC as a TZ string can say, the first of them
    // with an hour of summer time on top.
    int failed = 0;
    for (const char* zone : {"America/New_York", "Pacific/Kiritimati", "FAR-24:59:59SUN", "LOW24:59:59"})
        failed |= check(zone);
    return failed;
}
