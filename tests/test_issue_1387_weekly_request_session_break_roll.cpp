// Not measured on TradingView: invented bars; the expected values follow the rule stated in #1387.
// request.security("W", (high - low)[1], lookahead off) on a chart with two session legs.
#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t minute = 60'000, day = 1440 * minute;
constexpr auto monday = (4 + 3200 * 7) * day;

struct Read {
    std::int64_t stamp;
    double range;
};

struct PreviousRange final : source::PineStrategyHost {
    Series<double> weeks{2};
    std::vector<Read> reads;

    PreviousRange() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1500-0500,0845-1345:23456");
        register_security_eval(0, "W", "15", false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) weeks.push(bar.high - bar.low);
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, weeks[1]});
    }
};

}  // namespace

int main() {
    std::vector<std::pair<std::int64_t, std::int64_t>> days;
    std::vector<Bar> chart;
    std::vector<double> expected;
    // Week zero spans 39 - 27, week one 58 - 35, week two 71 - 40.
    // Within the week neither leg alone contains both extremes.
    const double highs[] = {39, 58, 71}, lows[] = {27, 35, 40};
    const double ranges[] = {12, 23, 31};
    double previous = na<double>();
    for (int w = 0; w < 3; ++w) {
        for (int d = 0; d < 5; ++d) {
            const auto morning = monday + (7 * w + d) * day;
            // Monday's night leg starts the preceding Friday. No bar spans the break.
            const auto night = morning - (d == 0 ? 3 : 1) * day + 15 * 60 * minute;
            days.emplace_back(night, morning + (13 * 60 + 45) * minute);
            const double p = lows[w] + 4;
            chart.push_back({p, d == 0 ? highs[w] : p + 1, p - 1, p, 1, night});
            expected.push_back(previous);
            chart.push_back({p, p + 1, p - 1, p, 1, morning + 525 * minute});
            expected.push_back(previous);
            chart.push_back({p, p + 1, d == 4 ? lows[w] : p - 1, p, 1, morning + 810 * minute});
            // The last day bar of Friday confirms this week: only now may its caller read
            // the prior week's range. All other bars keep their most recent confirmed read.
            if (d == 4 && w > 0) previous = ranges[w - 1];
            expected.push_back(previous);
        }
    }
    // Also observe the carried value when the next week's night leg opens.
    const auto next_night = monday + 18 * day + 15 * 60 * minute;
    days.emplace_back(next_night, monday + 21 * day + (13 * 60 + 45) * minute);
    chart.push_back({48, 49, 47, 48, 1, next_night});
    expected.push_back(previous);

    PreviousRange host;
    if (!host.set_symbol_calendar(days)) {
        std::fprintf(stderr, "NOT COMPARED: expected session calendar accepted, got refused\n");
        return 1;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu reads and no error, got %zu, error '%s'\n",
                     chart.size(), host.reads.size(), host.last_error().c_str());
        return 1;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& r = host.reads[i];
        if (r.stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED: chart bar %zu expected %lld, got %lld\n", i,
                         static_cast<long long>(chart[i].timestamp),
                         static_cast<long long>(r.stamp));
            return 1;
        }
        std::fprintf(stderr, "bar %zu: requested previous range %g expected %g\n",
                     i, r.range, expected[i]);
        assert(is_na(expected[i]) ? is_na(r.range) : r.range == expected[i]);
    }
}
