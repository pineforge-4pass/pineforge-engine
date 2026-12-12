// Not measured on TradingView: invented bars; the expected values follow the rule stated in #1533.
// request.security "W" on a session with two windows a day, a night window that opens the next
// trading day and a day window, with a "D" feed installed, in a week that holds one non-trading
// weekday. An installed symbol calendar dates the trading day of the final daily stamp (#1533).
//
// The rule (#1533): a weekly value moves only on the last chart
// bar of a weekly bucket, and the buckets follow the trading days: a night window belongs to the next
// trading day, and a non-trading day is skipped. When the night window before that non-trading
// day opens the next trading day, in the next week, the week ends on the last chart bar before
// that night window, even when the chart ends inside it.
//
// Every bar here is invented: a UTC symbol on the session 1725-0500,0845-1346, fifteen-minute
// bars, night bars 17:25, 17:40, 04:30, 04:45 and day bars 08:45 .. 13:30 (no 13:45 bar).
// Week A (days 0 .. 4) trades Monday .. Friday. Week B trades Monday .. Thursday (days 7 .. 10):
// its Friday (day 11) is not a trading day, so the night window that opens on Thursday evening
// trades for the Monday after (day 14), in week C. The "W" request has no feed of its own: its
// buckets come from the installed "D" feed. No finer feed.
//
// 1. week_end_calendar_at_data_end: a calendar of the trading days (day 11 not among them); the
//    chart ends inside that Thursday night window, after its D stamp, and the feed ends at that
//    stamp. Week B's value first changes on Thursday's 13:30 bar, to Thursday's daily close, and
//    no later bar changes it.
// 2. week_end_no_calendar_at_data_end: the same bars, no calendar. Nothing in the run tells this
//    week from a normal one, so the week stays open to the end of the data.
// 3. week_end_data_continues: no calendar, the chart and the feed going on into week C, to inside
//    its Wednesday night window; week B ends on the same bar, at the same value.
//
// Source-bound (includes pineforge/source): release profile only.

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kDay = 24 * 60 * kMinute;
// Day 0, a Monday: 21921 days after the Unix epoch.
constexpr std::int64_t kBaseDay = 21921;
// A trading day opens at 17:25 on the evening of the trading day before, its night window runs
// to 05:00, and its day window runs 08:45 .. 13:46.
const char* const kSession = "1725-0500,0845-1346";

// An instant `day` days after day 0, UTC.
std::int64_t at(int day, int hour, int minute) {
    return (kBaseDay + day) * kDay + (hour * 60 + minute) * kMinute;
}

// "d<day> HH:MM" of an instant.
std::string spell(std::int64_t ms) {
    const std::int64_t minutes = (ms - at(0, 0, 0)) / kMinute;
    char out[72];
    std::snprintf(out, sizeof out, "d%lld %02lld:%02lld",
                  static_cast<long long>(minutes / (24 * 60)),
                  static_cast<long long>(minutes % (24 * 60) / 60),
                  static_cast<long long>(minutes % 60));
    return out;
}

// What the script sees on one chart bar: how many weekly buckets are confirmed so far, and
// the close of the last one.
struct Seen {
    int weeks = 0;
    double week_close = 0.0;
};

class TradingDayWeekScript final : public source::PineStrategyHost {
public:
    TradingDayWeekScript() {
        set_syminfo_session(kSession);
        set_syminfo_timezone("UTC");
        // An exchange instrument: its session template knows early closes.
        set_syminfo_type("futures");
        register_security_eval(0, "W", "15", /*lookahead_on=*/false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool complete) override {
        if (!complete || sec_id != 0) return;
        ++now.weeks;
        now.week_close = bar.close;
    }
    void on_source_bar(const Bar&) override { seen[current_bar_.timestamp] = now; }
    Seen now;
    std::map<std::int64_t, Seen> seen;
};

// The exchange calendar of the trading days `days`, the way a run hands it over: one session per
// trading day, from its night window's open (the evening of the trading day before, `before`)
// to its day window's close. A non-trading day is simply not listed.
void set_calendar(TradingDayWeekScript& script, const std::vector<int>& days, int before) {
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    for (const int d : days) {
        sessions.emplace_back(at(before, 17, 25), at(d, 13, 46));
        before = d;
    }
    script.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(sessions.size()));
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        const auto index = std::to_string(i);
        script.set_syminfo_metadata("symbol_calendar_open:" + index,
                                    static_cast<double>(sessions[i].first));
        script.set_syminfo_metadata("symbol_calendar_close:" + index,
                                    static_cast<double>(sessions[i].second));
    }
}

// One bar at `ts`; its close is its one-based position in the chart.
void add_bar(std::vector<Bar>& bars, std::int64_t ts) {
    const double close = static_cast<double>(bars.size() + 1);
    Bar b{};
    b.timestamp = ts;
    b.open = close; b.high = close + 0.5; b.low = close - 0.5; b.close = close;
    b.volume = 1.0;
    bars.push_back(b);
}

// The night window that opens on the evening of day `open`: its first two bars (17:25, 17:40)
// and its last two (04:30, 04:45 the next morning).
void add_night(std::vector<Bar>& bars, int open) {
    add_bar(bars, at(open, 17, 25));
    add_bar(bars, at(open, 17, 40));
    add_bar(bars, at(open + 1, 4, 30));
    add_bar(bars, at(open + 1, 4, 45));
}

// The day window of trading day `d`: its twenty bars 08:45 .. 13:30.
void add_day(std::vector<Bar>& bars, int d) {
    for (int slot = 0; slot < 20; ++slot) add_bar(bars, at(d, 8, 45 + 15 * slot));
}

// Daily bars: one per trading day, stamped at its first chart bar, its night window's open.
// That open is on the evening of the trading day before, so a non-trading day has no bar and
// the stamp before it carries the next trading day. The close, 1000 + d, is unlike any chart's.
void add_daily(std::vector<Bar>& daily, int open, int d) {
    const double close = 1000.0 + d;
    Bar b{};
    b.timestamp = at(open, 17, 25);
    b.open = close; b.high = close + 0.5; b.low = close - 0.5; b.close = close;
    b.volume = 1.0;
    daily.push_back(b);
}

double daily_close(int d) { return 1000.0 + d; }

Seen seen_at(const char* row, const std::map<std::int64_t, Seen>& seen, std::int64_t bar) {
    const auto it = seen.find(bar);
    if (it != seen.end()) return it->second;
    ++checks;
    ++failures;
    std::printf("  FAIL [%s] no bar %s\n", row, spell(bar).c_str());
    return Seen{};
}

void expect_weeks(const char* row, std::int64_t bar, int got, int want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s weeks confirmed: %d, expected %d\n",
                row, spell(bar).c_str(), got, want);
}

void expect_close(const char* row, std::int64_t bar, double got, double want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s week close: %.2f, expected %.2f\n",
                row, spell(bar).c_str(), got, want);
}

// The trading days `full` with both windows, then the night window of trading day `last` alone,
// where the chart ends. The first night window opens on the Friday evening before day 0, each
// later one on the evening of the trading day before. The daily feed ends at `last`'s stamp.
// With `calendar`, the run gets the calendar of every trading day, `last` included.
bool run_chart(const char* row, std::initializer_list<int> full, int last, bool calendar,
               std::map<std::int64_t, Seen>& seen) {
    constexpr int kFirstEvening = -3;
    std::vector<Bar> bars;
    std::vector<Bar> daily;
    std::vector<int> days;
    int before = kFirstEvening;
    for (const int d : full) {
        add_night(bars, before);
        add_day(bars, d);
        add_daily(daily, before, d);
        days.push_back(d);
        before = d;
    }
    add_night(bars, before);
    add_daily(daily, before, last);
    days.push_back(last);

    TradingDayWeekScript script;
    if (calendar) set_calendar(script, days, kFirstEvening);
    ++checks;
    if (strategy_set_native_security_feed(static_cast<pf_strategy_t>(&script), "D",
            reinterpret_cast<const pf_bar_t*>(daily.data()),
            static_cast<int>(daily.size())) != 0) {
        ++failures;
        std::printf("  FAIL [%s] the daily feed is refused\n", row);
        return false;
    }
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    ++checks;
    if (!script.last_error().empty() || script.seen.size() != bars.size()) {
        ++failures;
        std::printf("  FAIL [%s] run: error '%s', %zu of %zu bars seen\n", row,
                    script.last_error().c_str(), script.seen.size(), bars.size());
        return false;
    }
    seen = script.seen;
    return true;
}

// Week B ends on Thursday's 13:30 bar (day 10), the last chart bar before the night window that
// trades for the Monday after, at Thursday's daily close; nothing moves the value up to `last`.
void expect_week_b_end(const char* row, const std::map<std::int64_t, Seen>& seen,
                       std::int64_t last) {
    const std::int64_t wednesday = at(9, 13, 30), before = at(10, 13, 15);
    const std::int64_t bar = at(10, 13, 30);
    const Seen open = seen_at(row, seen, wednesday), prior = seen_at(row, seen, before);
    const Seen now = seen_at(row, seen, bar), end = seen_at(row, seen, last);
    expect_weeks(row, before, prior.weeks, open.weeks);
    expect_weeks(row, bar, now.weeks, prior.weeks + 1);
    expect_close(row, bar, now.week_close, daily_close(10));
    expect_weeks(row, last, end.weeks, now.weeks);
    expect_close(row, last, end.week_close, daily_close(10));
}

// Week B stays open from Wednesday's 13:30 bar (day 9) to `last`: no bucket is confirmed and the
// weekly close stays the one of the week before.
void expect_week_b_open(const char* row, const std::map<std::int64_t, Seen>& seen,
                        std::int64_t last) {
    const std::int64_t wednesday = at(9, 13, 30), bar = at(10, 13, 30);
    const Seen open = seen_at(row, seen, wednesday);
    const Seen now = seen_at(row, seen, bar), end = seen_at(row, seen, last);
    expect_weeks(row, bar, now.weeks, open.weeks);
    expect_weeks(row, last, end.weeks, open.weeks);
    expect_close(row, last, end.week_close, open.week_close);
}

// The chart ends at Friday 04:45 (day 11), inside the Thursday night window, after its D stamp;
// the calendar lists day 14 after day 10.
void test_week_end_calendar_at_data_end() {
    const char* const row = "week_end_calendar_at_data_end";
    std::map<std::int64_t, Seen> seen;
    if (!run_chart(row, {0, 1, 2, 3, 4, 7, 8, 9, 10}, 14, true, seen)) return;
    expect_week_b_end(row, seen, at(11, 4, 45));
}

// The same bars without a calendar: the week does not complete before the data ends.
void test_week_end_no_calendar_at_data_end() {
    const char* const row = "week_end_no_calendar_at_data_end";
    std::map<std::int64_t, Seen> seen;
    if (!run_chart(row, {0, 1, 2, 3, 4, 7, 8, 9, 10}, 14, false, seen)) return;
    expect_week_b_open(row, seen, at(11, 4, 45));
}

// The same bars, then week C's Monday and Tuesday; the chart ends at Wednesday 04:45 (day 16).
void test_week_end_data_continues() {
    const char* const row = "week_end_data_continues";
    std::map<std::int64_t, Seen> seen;
    if (!run_chart(row, {0, 1, 2, 3, 4, 7, 8, 9, 10, 14, 15}, 16, false, seen)) return;
    expect_week_b_end(row, seen, at(16, 4, 45));
}

}  // namespace

int main() {
    std::printf("request.security W from a daily feed: a week with a non-trading weekday ends on "
                "its last trading day\n");
    test_week_end_calendar_at_data_end();
    test_week_end_no_calendar_at_data_end();
    test_week_end_data_continues();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
