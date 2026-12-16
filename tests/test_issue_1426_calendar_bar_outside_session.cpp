/*
 * test_issue_1426_calendar_bar_outside_session.cpp -- #1426: with
 * calc_on_every_history_tick on, a daily chart walked on its own bars, without
 * the bar magnifier, keeps running when a bar falls outside the declared
 * session. The issue states that the reference platform runs such charts: the
 * run completes and each bar is one interval, so the script runs at each bar's
 * open, high, low and close, as on a daily chart whose bars open their
 * sessions. Before, such a run was refused with "history tick chart interval
 * unavailable".
 *
 * Shape A: the declared session runs from one evening to the next day's late
 * afternoon with a one-hour break, and every daily bar opens at the start of
 * that break.
 * Shape B: a daily chart on a day session where one session day's only bar is
 * an extra evening bar, outside the regular window, as a special session adds.
 *
 * Every time and price here is invented.
 */

#include <pineforge/source/magnifier_intrabars.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pineforge;
using namespace pineforge::source;

namespace {

constexpr std::int64_t kHourMs = 3'600'000;
constexpr std::int64_t kDayMs = 24 * kHourMs;
// An invented Monday, 00:00 UTC.
constexpr std::int64_t kMonday = 1'041'811'200'000LL;

int failures = 0;

void expect(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL #1426 %s\n", what.c_str());
}

struct Read {
    int index;
    double quote;
    bool first, last;
};

class Walker final : public PineStrategyHost {
public:
    Walker() {
        PineStrategyConfig config{};
        config.calc_on_every_history_tick = true;
        config.varip_storage = PineVaripStorage::OutsideStore;
        config.src_series_active = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }

    std::vector<Read> reads;

    void on_source_bar(const Bar& bar) override {
        reads.push_back({pine_bar_index(), bar.close, is_first_tick(), is_last_tick()});
    }
};

// Three daily bars at the given opens. Each bar's open is nearer its high
// than its low, so each bar walks open, high, low, close.
std::vector<Bar> daily_bars(const std::vector<std::int64_t>& opens) {
    const double prices[3][4] = {{200, 203, 194, 199}, {205, 207, 197, 204}, {211, 214, 202, 209}};
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < opens.size() && k < 3; ++k)
        bars.push_back({prices[k][0], prices[k][1], prices[k][2], prices[k][3], 10, opens[k]});
    return bars;
}

void outside_session(const std::string& shape, const char* session,
                     const std::vector<std::int64_t>& opens) {
    const auto bars = daily_bars(opens);
    const std::size_t n = bars.size();
    Walker walker;
    walker.set_syminfo_session(session);
    walker.set_syminfo_timezone("UTC");
    walker.run(bars.data(), static_cast<int>(n), "1D", "1D", false);

    const auto& coverage = walker.history_tick_coverage();
    std::printf("#1426 %s: status %d error '%s' coverage rows %zu executions %zu\n",
                shape.c_str(), walker.last_run_status(), walker.last_error().c_str(),
                coverage.size(), walker.reads.size());
    for (const auto& row : coverage)
        std::printf("#1426 %s: coverage open %lld end %lld points %d reason '%s'\n", shape.c_str(),
                    static_cast<long long>(row.chart_open_ms.value_or(-1)),
                    static_cast<long long>(row.chart_end_ms.value_or(-1)), row.actual_points,
                    row.reason.c_str());

    expect(walker.last_error().empty() && walker.last_run_status() == 0,
           shape + ": the run completes without a refusal, got '" + walker.last_error() + "'");
    expect(coverage.size() == n, shape + ": one interval per daily bar");
    for (std::size_t k = 0; k < coverage.size() && k < n; ++k) {
        const auto& row = coverage[k];
        const std::string bar = shape + ": bar " + std::to_string(k);
        expect(row.reason.empty(), bar + " is accepted, got reason '" + row.reason + "'");
        expect(row.path_kind == "chart OHLC only" && row.required_points == 4
                   && row.actual_points == 4,
               bar + " is one interval walked at its open, high, low and close");
        expect(row.chart_open_ms && *row.chart_open_ms == bars[k].timestamp,
               bar + " is an interval that opens at the bar");
        expect(row.chart_end_ms && *row.chart_end_ms > bars[k].timestamp
                   && (k + 1 == n || *row.chart_end_ms <= bars[k + 1].timestamp),
               bar + " is an interval that ends after it opens and no later than the next bar");
    }
    expect(walker.reads.size() == 4 * n, shape + ": the script runs four times per bar");
    for (std::size_t i = 0; i < walker.reads.size() && i < 4 * n; ++i) {
        const auto& read = walker.reads[i];
        const auto& b = bars[i / 4];
        const double points[] = {b.open, b.high, b.low, b.close};
        const std::string run = shape + ": execution " + std::to_string(i);
        expect(read.index == static_cast<int>(i / 4), run + " belongs to bar " + std::to_string(i / 4));
        expect(read.quote == points[i % 4], run + " runs at the bar's open, high, low and close in turn");
        // Derived from rule 24; the old value had no TradingView reading
        expect(read.first && read.last, run + " is new and confirmed");
    }
}

}  // namespace

int main() {
    // Shape A: the session runs 19:00 to 18:00 the next day; its one-hour
    // break starts at 18:00. Each daily bar opens at 18:00, inside the break.
    outside_session("daily bars at the start of the session break", "1900-1800",
                    {kMonday + kDayMs + 18 * kHourMs, kMonday + 2 * kDayMs + 18 * kHourMs,
                     kMonday + 3 * kDayMs + 18 * kHourMs});
    // Shape B: a 09:00 to 17:00 day session. The middle session day has one
    // bar only, an extra evening bar at 19:00, after the regular close.
    outside_session("an extra evening bar outside the regular session", "0900-1700",
                    {kMonday + kDayMs + 9 * kHourMs, kMonday + 2 * kDayMs + 19 * kHourMs,
                     kMonday + 3 * kDayMs + 9 * kHourMs});
    if (failures) std::printf("#1426: %d check(s) failed\n", failures);
    else std::printf("#1426: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
