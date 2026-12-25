// A daily request.security close on a two-leg session (night leg 15:00-05:00
// first, then the day leg 08:45-13:46, Asia/Taipei) when the session's last
// chart slot has no bar and the exchange's own daily bars are installed as a
// native "D" feed (#1421).
//
// The rule is the one test_issue_1285_last_slot_delivery pins without a
// native feed (measured on TradingView with owned scripts, 2026-12-03): on a
// 15-minute chart, lookahead off, a daily bucket's close is delivered on a
// bar only when that bar fills the session's last slot of the chart
// timeframe (13:30 here). On a day whose day leg has no bar in that slot,
// the close first appears one bar later, on the next bucket's first bar, as
// the previous bucket's value. A native daily feed decides which input bars
// belong to which day; it does not move that delivery bar.
//
// Same chart as the #1285 test: four trading days, every bar of trading
// day k closes at 1000 + k, and Wednesday's day leg ends with its 13:15 bar
// (no 13:30 bar). The native feed holds one daily bar per trading day,
// stamped at that day's first chart bar (the night leg open of the previous
// date), closing at the same 1000 + k, so only the delivery bar is tested.
// Expected, derived from the rule: Tuesday's close from Tue 13:30,
// Wednesday's from Wed 15:00 (Thursday's first night bar), Thursday's from
// Thu 13:30, Friday's from Fri 13:30. Before the fix the native partition
// of a futures symbol completes Wednesday on its 13:15 bar, one bar early.
//
// A week and a month end with their last trading day, so the same rule holds
// for them (docs/pages/timeframes.md): January 2025 and its last week end with
// a Friday that has no 13:30 bar, and their close comes on Fri 15:00.
//
// The run gets the chart as its bars, as bars of one minute that make them
// up, or as both. TradingView's chart is the same one each time, and the last
// slot is the chart's, so the expected values are the same, too.

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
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
    std::vector<Bar> daily;        // the native "D" feed
    std::vector<double> expected;  // the requested close seen on each bar, 0 = na
};

void append(Chart& chart, std::int64_t first, int count, double value) {
    for (int k = 0; k < count; ++k)
        chart.bars.push_back(Bar{value, value, value, value, 1.0, first + k * 15 * kMinute});
}

class RequestHost : public pineforge::source::PineStrategyHost {
public:
    explicit RequestHost(const char* requested) {
        const char* input_tf = "15";
        register_security_eval(0, requested, input_tf, false, false);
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

enum class Way { Bars, Minutes, Both };

void row(const std::string& row_name, const Chart& chart, const char* session, Way way,
         const char* requested = "D") {
    const std::string full = row_name
        + (way == Way::Bars ? "" : way == Way::Minutes ? "_from_minutes" : "_beside_minutes");
    const char* name = full.c_str();
    RequestHost host(requested);
    host.set_syminfo_timezone(kZone);
    host.set_syminfo_session(session);
    // An exchange instrument: its session template knows early closes, so
    // a native partition alone would close the day on its last bar. The
    // default type (crypto) already waits for the scheduled close.
    host.set_syminfo_type("futures");
    std::vector<Bar> minutes;
    for (Bar bar : chart.bars)
        for (int i = 0; i < 15; ++i, bar.timestamp += kMinute) minutes.push_back(bar);
    const int count = static_cast<int>(minutes.size());
    if (way == Way::Both && !host.set_aux_security_feed(minutes.data(), count, "1")) {
        ++failures;
        std::printf("ROW %s FAIL \"minutes install\" \"NOT COMPARED: %s\"\n", name,
                    host.last_error().c_str());
        return;
    }
    if (strategy_set_native_security_feed(static_cast<pf_strategy_t>(&host), "D",
            reinterpret_cast<const pf_bar_t*>(chart.daily.data()),
            static_cast<int>(chart.daily.size())) != 0) {
        ++failures;
        std::printf("ROW %s FAIL \"native feed installs\" \"NOT COMPARED: refused\"\n", name);
        return;
    }
    if (way == Way::Minutes) host.run(minutes.data(), count, "1", "15");
    else host.run(chart.bars.data(), static_cast<int>(chart.bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, host.last_error().c_str());
        return;
    }
    // The site must read the native feed, or this row tests the path
    // the #1285 test already covers.
    const long long routed = static_cast<long long>(
        host.native_security_substitutions() + host.native_security_misses());
    if (routed == 0) {
        ++failures;
        std::printf("ROW %s FAIL \"native feed routed\" \"NOT COMPARED: 0 completions\"\n",
                    name);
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
    // Each trading day's native daily bar is stamped at its first bar.
    {
        Chart chart;
        for (int k = 0; k < 4; ++k) {
            const double value = 1000.0 + k;
            const std::int64_t first = taipei_ms(2025, 3, 3 + k, 15, 0);
            chart.daily.push_back(Bar{value, value, value, value, 1.0, first});
            append(chart, first, 56, value);
            append(chart, taipei_ms(2025, 3, 4 + k, 8, 45), k == 1 ? 19 : 20, value);
        }
        const std::int64_t monday = taipei_ms(2025, 3, 7, 15, 0);
        chart.daily.push_back(Bar{1004.0, 1004.0, 1004.0, 1004.0, 1.0, monday});
        append(chart, monday, 1, 1004.0);
        chart.expected.assign(chart.bars.size(), 0.0);
        expect_from(chart, taipei_ms(2025, 3, 4, 13, 30), 1000.0);
        // No bar in Wednesday's 13:30 slot: the close waits for the next
        // bucket's first bar (Wed 15:00), not Wednesday's 13:15 bar.
        expect_from(chart, taipei_ms(2025, 3, 5, 15, 0), 1001.0);
        expect_from(chart, taipei_ms(2025, 3, 6, 13, 30), 1002.0);
        expect_from(chart, taipei_ms(2025, 3, 7, 13, 30), 1003.0);
        for (const Way way : {Way::Bars, Way::Minutes, Way::Both})
            row("native_daily_close_waits_for_the_last_slot", chart, "1500-0500,0845-1346", way);
    }
    // The trading days of January 2025, from Wed 01-01 to Fri 01-31, for the
    // month, and those of its last week for the week. Each has three bars: the
    // first one of its night, on the weekday before, and those of 13:15 and
    // 13:30, but Friday the 31st those of 13:00 and 13:15. One closing bar opens
    // Monday's trading day on Fri 15:00.
    for (const char* const requested : {"M", "W"}) {
        Chart chart;
        const bool month = *requested == 'M';
        std::int64_t night = month ? taipei_ms(2024, 12, 31, 15, 0) : taipei_ms(2025, 1, 24, 15, 0);
        double value = 1000.0;
        for (int day = month ? 1 : 27; day <= 31; ++day) {
            if (day % 7 == 4 || day % 7 == 5) continue;  // the 4th is a Saturday
            value += 1.0;
            chart.daily.push_back(Bar{value, value, value, value, 1.0, night});
            append(chart, night, 1, value);
            append(chart, taipei_ms(2025, 1, day, 13, day == 31 ? 0 : 15), 2, value);
            night = taipei_ms(2025, 1, day, 15, 0);
        }
        chart.daily.push_back(Bar{2000.0, 2000.0, 2000.0, 2000.0, 1.0, night});
        append(chart, night, 1, 2000.0);
        chart.expected.assign(chart.bars.size(), 0.0);
        expect_from(chart, night, value);
        for (const Way way : {Way::Bars, Way::Minutes, Way::Both})
            row(month ? "month_waits_for_the_last_slot" : "week_waits_for_the_last_slot", chart,
                "1500-0500,0845-1346", way, requested);
    }
    std::printf("test_issue_1421_native_daily_last_slot: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
