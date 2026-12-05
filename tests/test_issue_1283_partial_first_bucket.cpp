// request.security from an intraday chart: the requested bucket already open
// at the chart's first bar is not in the requested series, and the bucket
// still open at the chart's last bar is never delivered (#1283).
//
// The rule, measured on TradingView with owned scripts (2026-12-05):
// request.security weekly and monthly close from intraday charts of a TAIFEX
// future, a US stock and a 24-hour crypto pair.
//   - lookahead off: the bucket already open at the chart's first bar (it
//     began before the first bar) is absent: the result is na, and so are its
//     close[1] / close[2] at the first delivery. The result stays na up to the
//     last bar of the first complete bucket and is never na after it, each
//     value held until the next bucket's last bar. The bucket still open at
//     the chart's last bar is never delivered.
//   - lookahead on: the partial first bucket is na on all its bars.
// The case of the issue, measured on TradingView with owned scripts
// (2026-12-04): on the two-leg session (night leg 15:00-05:00 first, then the
// day leg, Asia/Taipei) a chart that holds one partial and one open week
// (month) reads the weekly (monthly) close as na on every bar.
//
// Every per-bar value below is derived from the measured rule: each bar
// closes at its own index + 1, so a bucket's close is its last bar's.
//
// Guard: a chart whose first bar opens its week reads that week from the
// week's last bar on, as before.
//
// The run is a PineStrategyHost with the request site registered the way
// generated code registers it. On each chart bar the test records what the
// chart body sees: the last completed requested bar (lookahead off) or the
// last evaluated one (lookahead on).

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

int failures = 0;

// Days since 1970-01-01 of a civil date (Howard Hinnant's days_from_civil).
std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yoe = y - era * 400;
    const std::int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

// Month key (year * 12 + month - 1) of a day count (civil_from_days).
std::int64_t month_key(std::int64_t days) {
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t m = mp < 10 ? mp + 3 : mp - 9;
    const std::int64_t y = yoe + era * 400 + (m <= 2 ? 1 : 0);
    return y * 12 + m - 1;
}

// Monday-start week key of a day count (1970-01-01 was a Thursday).
std::int64_t week_key(std::int64_t days) {
    const std::int64_t shifted = days + 3;
    return shifted >= 0 ? shifted / 7 : (shifted - 6) / 7;
}

std::int64_t utc_ms(int y, int m, int d, int h = 0, int mi = 0) {
    return days_from_civil(y, m, d) * kDay + h * kHour + mi * kMinute;
}

// Asia/Taipei is UTC+8 all year (America/New_York is UTC-4 on every date
// the stock chart below holds).
std::int64_t taipei_ms(int y, int m, int d, int h, int mi) {
    return utc_ms(y, m, d, h, mi) - 8 * kHour;
}

void append(std::vector<Bar>& bars, std::int64_t first, int count, std::int64_t step) {
    for (int k = 0; k < count; ++k) {
        const double value = static_cast<double>(bars.size() + 1);
        bars.push_back(Bar{value, value, value, value, 1.0, first + k * step});
    }
}

struct Seen {
    bool has = false;
    double close = 0.0;
};

// Request sites of one run, and what the chart body sees on every bar.
class RequestHost : public pineforge::source::PineStrategyHost {
public:
    RequestHost(const char* input_tf, const char* requested_tf, bool lookahead)
        : req_lookahead_(lookahead) {
        register_security_eval(0, requested_tf, input_tf, lookahead, false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0 || (!is_complete && !req_lookahead_)) return;
        req_latest_ = Seen{true, bar.close};
    }
    void on_source_bar(const Bar&) override { req_seen_.push_back(req_latest_); }
    const std::vector<Seen>& seen() const { return req_seen_; }

private:
    bool req_lookahead_;
    Seen req_latest_;
    std::vector<Seen> req_seen_;
};

struct Chart {
    const char* tz;
    const char* session;
    const char* tf;
    std::vector<Bar> bars;
    std::vector<std::int64_t> bucket;  // the requested bucket of every bar
};

std::vector<Seen> run_chart(const Chart& chart, const char* requested_tf, bool lookahead,
                            std::string& error) {
    RequestHost host(chart.tf, requested_tf, lookahead);
    if (chart.tz[0] != '\0') host.set_syminfo_timezone(chart.tz);
    if (chart.session[0] != '\0') host.set_syminfo_session(chart.session);
    host.run(chart.bars.data(), static_cast<int>(chart.bars.size()), chart.tf, chart.tf);
    error = host.last_error();
    return host.seen();
}

// The measured rule, lookahead off: the first bar's bucket (when it began
// before the chart) and the last bar's bucket (still open at the end) are
// never delivered; every other bucket's close is seen from its last bar on.
std::vector<Seen> rule_lookahead_off(const Chart& chart, bool first_is_partial) {
    std::vector<Seen> out(chart.bars.size());
    Seen held;
    const std::size_t n = chart.bars.size();
    for (std::size_t i = 0; i < n; ++i) {
        const bool last_of_bucket = i + 1 == n || chart.bucket[i + 1] != chart.bucket[i];
        const bool absent = (first_is_partial && chart.bucket[i] == chart.bucket.front())
            || chart.bucket[i] == chart.bucket.back();
        if (last_of_bucket && !absent) held = Seen{true, chart.bars[i].close};
        out[i] = held;
    }
    return out;
}

// The measured rule, lookahead on: na on every bar of the partial first
// bucket, a value from the first bar of the next bucket on (only presence is
// compared).
std::vector<Seen> rule_lookahead_on_presence(const Chart& chart) {
    std::vector<Seen> out(chart.bars.size());
    for (std::size_t i = 0; i < chart.bars.size(); ++i)
        out[i].has = chart.bucket[i] != chart.bucket.front();
    return out;
}

std::size_t leading_na(const std::vector<Seen>& seen) {
    std::size_t k = 0;
    while (k < seen.size() && !seen[k].has) ++k;
    return k;
}

void row(const char* name, const Chart& chart, const char* requested_tf, bool lookahead,
         const std::vector<Seen>& expected, bool presence_only) {
    std::string error;
    const std::vector<Seen> got = run_chart(chart, requested_tf, lookahead, error);
    if (!error.empty()) {
        ++failures;
        std::printf("ROW %s FAIL \"run succeeds\" \"%s\"\n", name, error.c_str());
        return;
    }
    if (got.size() != expected.size()) {
        ++failures;
        std::printf("ROW %s FAIL \"chart bars %zu\" \"NOT COMPARED: chart bars %zu\"\n", name,
                    expected.size(), got.size());
        return;
    }
    for (std::size_t i = 0; i < got.size(); ++i) {
        const bool same = got[i].has == expected[i].has
            && (presence_only || !got[i].has || got[i].close == expected[i].close);
        if (same) continue;
        ++failures;
        std::printf("ROW %s FAIL \"bar %zu (%lld): %s %.17g, first non-na bar %zu\" "
                    "\"%s %.17g, first non-na bar %zu\"\n",
                    name, i, static_cast<long long>(chart.bars[i].timestamp),
                    expected[i].has ? "value" : "na", expected[i].close, leading_na(expected),
                    got[i].has ? "value" : "na", got[i].close, leading_na(got));
        return;
    }
    std::printf("ROW %s PASS (first non-na bar %zu of %zu)\n", name, leading_na(got),
                got.size());
}

// The two-leg session, 15-minute bars: the chart starts in the day leg of Wed
// 2025-05-28 and ends with the day leg of Tue 2025-06-03. The week of
// 2025-05-26 and May began before the first bar; the week of 2025-06-02 and
// June are still open at the last bar.
Chart two_leg_chart() {
    Chart chart{"Asia/Taipei", "1500-0500,0845-1346", "15", {}, {}};
    const int days[][3] = {{2025, 5, 28}, {2025, 5, 29}, {2025, 5, 30}, {2025, 6, 2},
                           {2025, 6, 3}};
    for (std::size_t k = 0; k < 5; ++k) {
        append(chart.bars, taipei_ms(days[k][0], days[k][1], days[k][2], 8, 45), 20,
               15 * kMinute);
        if (k + 1 < 5)
            append(chart.bars, taipei_ms(days[k][0], days[k][1], days[k][2], 15, 0), 56,
                   15 * kMinute);
    }
    return chart;
}

// A US stock (0930-1600 America/New_York), 60-minute bars on every weekday
// from Wed 2025-04-23 through Tue 2025-06-03. Week keys or month keys by the
// bar's local date.
Chart stock_chart(bool by_month) {
    Chart chart{"America/New_York", "0930-1600", "60", {}, {}};
    for (std::int64_t day = days_from_civil(2025, 4, 23); day <= days_from_civil(2025, 6, 3);
         ++day) {
        const std::int64_t wday = ((day + 4) % 7 + 7) % 7;  // 0 = Sunday
        if (wday == 0 || wday == 6) continue;
        const std::int64_t open = day * kDay + 9 * kHour + 30 * kMinute + 4 * kHour;
        append(chart.bars, open, 7, kHour);
        for (int k = 0; k < 7; ++k)
            chart.bucket.push_back(by_month ? month_key(day) : week_key(day));
    }
    return chart;
}

// A 24-hour crypto pair (UTC, no session), hourly bars over [first, last].
Chart crypto_chart(std::int64_t first_day, std::int64_t last_day, bool by_month) {
    Chart chart{"", "", "60", {}, {}};
    for (std::int64_t day = first_day; day <= last_day; ++day) {
        append(chart.bars, day * kDay, 24, kHour);
        for (int k = 0; k < 24; ++k)
            chart.bucket.push_back(by_month ? month_key(day) : week_key(day));
    }
    return chart;
}

}  // namespace

int main() {
    // The case of the issue: one partial and one open week (month) on the
    // two-leg session; na on every bar.
    {
        const Chart chart = two_leg_chart();
        const std::vector<Seen> all_na(chart.bars.size());
        row("two_leg_weekly_partial_and_open_is_na_on_every_bar", chart, "W", false, all_na,
            false);
        row("two_leg_monthly_partial_and_open_is_na_on_every_bar", chart, "M", false, all_na,
            false);
    }
    // A US stock from a Wednesday: the partial week and April are absent,
    // the week of 06-02 and June are never delivered.
    {
        const Chart weeks = stock_chart(false);
        row("stock_weekly_partial_first_absent_open_last_never", weeks, "W", false,
            rule_lookahead_off(weeks, true), false);
        const Chart months = stock_chart(true);
        row("stock_monthly_partial_first_absent_open_last_never", months, "M", false,
            rule_lookahead_off(months, true), false);
    }
    // A 24-hour crypto pair from Wed 2025-03-26 through Tue 2025-05-06.
    {
        const std::int64_t first = days_from_civil(2025, 3, 26);
        const std::int64_t last = days_from_civil(2025, 5, 6);
        const Chart weeks = crypto_chart(first, last, false);
        row("crypto_weekly_partial_first_absent_open_last_never", weeks, "W", false,
            rule_lookahead_off(weeks, true), false);
        const Chart months = crypto_chart(first, last, true);
        row("crypto_monthly_partial_first_absent_open_last_never", months, "M", false,
            rule_lookahead_off(months, true), false);
        row("crypto_weekly_lookahead_on_partial_first_is_na", weeks, "W", true,
            rule_lookahead_on_presence(weeks), true);
    }
    // Guard: the chart's first bar opens its week (Mon 2025-03-31 00:00 UTC);
    // that week is complete and is delivered from its last bar on.
    {
        const Chart weeks = crypto_chart(days_from_civil(2025, 3, 31),
                                         days_from_civil(2025, 5, 6), false);
        row("guard_crypto_weekly_first_bar_opens_the_week", weeks, "W", false,
            rule_lookahead_off(weeks, false), false);
    }
    std::printf("test_issue_1283_partial_first_bucket: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
