// A daily request.security close on a two-leg session (night leg 15:00-05:00
// first, then the day leg 08:45-13:46, Asia/Taipei) when the session's last
// chart slot has no bar (#1285).
//
// The rule, measured on TradingView with owned scripts (2026-12-03), a
// 15-minute chart with the session listed night leg first, lookahead off:
// TradingView delivers a daily bucket's close on a bar only when that bar
// fills the session's last slot of the chart timeframe (13:30 on a 15-minute
// chart of this session). On a day whose day leg has no bar in that slot,
// the close first appears one bar later, on the next bucket's first bar, as
// the previous bucket's value.
//
// The chart below holds four trading days; every bar of trading day k closes
// at 1000 + k. Wednesday's day leg ends with its 13:15 bar (no 13:30 bar).
// Expected, derived from the rule: Tuesday's close from Tue 13:30, Wednesday's
// from Wed 15:00 (Thursday's first night bar), Thursday's from Thu 13:30,
// Friday's from Fri 13:30.
//
// Guard: on a one-leg session (0845-1345), which the measurement does not
// cover, a day without its 13:30 bar keeps the engine's delivery on its last
// bar (13:15), as before.
//
// The run is a PineStrategyHost with the daily site registered the way
// generated code registers it; on each chart bar the test records the daily
// close the chart body sees (the last completed requested bar).

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
constexpr char kZone[] = "Asia/Taipei";

int failures = 0;

std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// Asia/Taipei is UTC+8 all year.
std::int64_t taipei_ms(int y, int m, int d, int h, int mi) {
    return days_from_civil(y, m, d) * kDay + (h - 8) * kHour + mi * kMinute;
}

struct Chart {
    std::vector<Bar> bars;
    std::vector<double> expected;  // the daily close seen on each bar, 0 = na
};

void append(Chart& chart, std::int64_t first, int count, double value) {
    for (int k = 0; k < count; ++k)
        chart.bars.push_back(Bar{value, value, value, value, 1.0, first + k * 15 * kMinute});
}

class DailyHost : public pineforge::source::PineStrategyHost {
public:
    DailyHost() {
        const char* input_tf = "15";
        const char* daily = "D";
        register_security_eval(0, daily, input_tf, false, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id == 0 && is_complete) req_latest_ = bar.close;
    }
    void on_source_bar(const Bar&) override { req_seen_.push_back(req_latest_); }
    const std::vector<double>& seen() const { return req_seen_; }

private:
    double req_latest_ = 0.0;
    std::vector<double> req_seen_;
};

void row(const char* name, const Chart& chart, const char* session) {
    DailyHost host;
    host.set_syminfo_timezone(kZone);
    host.set_syminfo_session(session);
    host.run(chart.bars.data(), static_cast<int>(chart.bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, host.last_error().c_str());
        return;
    }
    const std::vector<double>& seen = host.seen();
    if (seen.size() != chart.expected.size()) {
        ++failures;
        std::printf("ROW %s FAIL \"chart bars %zu\" \"NOT COMPARED: chart bars %zu\"\n", name,
                    chart.expected.size(), seen.size());
        return;
    }
    for (std::size_t i = 0; i < seen.size(); ++i) {
        if (seen[i] == chart.expected[i]) continue;
        ++failures;
        std::printf("ROW %s FAIL \"bar %zu (%lld) sees %.17g\" \"%.17g\"\n", name, i,
                    static_cast<long long>(chart.bars[i].timestamp), chart.expected[i],
                    seen[i]);
        return;
    }
    std::printf("ROW %s PASS\n", name);
}

// The expected value seen on every bar: `value` from the bar at `from` on.
void expect_from(Chart& chart, std::int64_t from, double value) {
    chart.expected.resize(chart.bars.size(), 0.0);
    for (std::size_t i = 0; i < chart.bars.size(); ++i)
        if (chart.bars[i].timestamp >= from) chart.expected[i] = value;
}

}  // namespace

int main() {
    // Trading days Tue 2025-03-04 .. Fri 03-07, each a night leg from the
    // previous date's 15:00 (56 bars) and its day leg (20 bars, 19 on
    // Wednesday); one closing bar opens Monday's trading day on Fri 15:00.
    {
        Chart chart;
        for (int k = 0; k < 4; ++k) {
            const double value = 1000.0 + k;
            append(chart, taipei_ms(2025, 3, 3 + k, 15, 0), 56, value);
            append(chart, taipei_ms(2025, 3, 4 + k, 8, 45), k == 1 ? 19 : 20, value);
        }
        append(chart, taipei_ms(2025, 3, 7, 15, 0), 1, 1004.0);
        chart.expected.assign(chart.bars.size(), 0.0);
        expect_from(chart, taipei_ms(2025, 3, 4, 13, 30), 1000.0);
        // Measured on TradingView with owned scripts (2026-12-03): no bar in
        // the 13:30 slot, the close waits for the next bucket's first bar.
        expect_from(chart, taipei_ms(2025, 3, 5, 15, 0), 1001.0);
        expect_from(chart, taipei_ms(2025, 3, 6, 13, 30), 1002.0);
        expect_from(chart, taipei_ms(2025, 3, 7, 13, 30), 1003.0);
        row("two_leg_daily_close_waits_for_the_last_slot", chart, "1500-0500,0845-1346");
    }
    // Guard: one leg, Tue 03-04 .. Thu 03-06, Wednesday without its 13:30
    // bar; one closing bar on Fri 08:45.
    {
        Chart chart;
        for (int k = 0; k < 3; ++k)
            append(chart, taipei_ms(2025, 3, 4 + k, 8, 45), k == 1 ? 19 : 20, 1000.0 + k);
        append(chart, taipei_ms(2025, 3, 7, 8, 45), 1, 1003.0);
        chart.expected.assign(chart.bars.size(), 0.0);
        expect_from(chart, taipei_ms(2025, 3, 4, 13, 30), 1000.0);
        expect_from(chart, taipei_ms(2025, 3, 5, 13, 15), 1001.0);
        expect_from(chart, taipei_ms(2025, 3, 6, 13, 30), 1002.0);
        row("guard_one_leg_daily_close_on_the_last_bar", chart, "0845-1345");
    }
    std::printf("test_issue_1285_last_slot_delivery: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
