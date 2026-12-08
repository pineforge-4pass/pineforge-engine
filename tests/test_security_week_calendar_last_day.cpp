// request.security "W" (and "D") on an intraday chart whose symbol calendar
// closes the last weekday of a week (#1454).
//
// With a symbol calendar installed (set_symbol_calendar), a weekly bucket ends
// on the calendar's last trading day of its week: the week is confirmed on that
// day's last whole slot, as a daily bucket is confirmed on its day's last whole
// slot. The session template alone ends the week on its last weekday. So an
// input bar the calendar does not hold (a print on the closed weekday) kept the
// week open past that slot, and on the input's last bar nothing confirmed it.
// Every bar here is invented: a UTC symbol on a 0900-1000 session, five-minute
// bars, a full week A (Monday .. Friday), then a week B whose Friday the
// calendar closes, then the Monday after.
//
// 1. Week B with one print on its closed Friday, calendar installed: week B is
//    confirmed on Thursday's 09:55 bar at that bar's close; the print and the
//    next Monday's first bar confirm nothing more.
//    No TradingView side: this print on a day closed by the supplied calendar
//    was not measured.
// 2. The chart ends on week B's Thursday 09:55 bar and the calendar holds the
//    next Monday: week B is confirmed on that last bar.
//    No TradingView side: this boundary ends the input at the last whole slot.
// 3. Control: the bars of 1 with no calendar. Week B stays open on Thursday's
//    09:55 bar and is confirmed by the next Monday's first bar, as before.
//    No TradingView side: control with the supplied calendar removed.
// 4. Control: week A with the calendar is confirmed on Friday's 09:55 bar
//    only, not on Thursday's.
//    No TradingView side: full week control with the invented calendar.
// 5. Control: a "D" request on the bars and calendar of 1. Each calendar day
//    is confirmed on its 09:55 bar, never on the slot before.
//    No TradingView side: daily request control for the weekly change.
//
// Rows 1 .. 5 keep the requests on the source host's own evaluator with the
// range-start flag (security_range_start_na_warmup) at week A's Monday 00:00,
// which cuts no bar here. Rows 6 and 7 set no flag: a two-leg session whose
// night leg opens the trading day, fifteen-minute bars, a "W" request only.
// On that session the chart's own bars date the trading days, and the request
// takes that default path.
//
// 6. Week B's Friday is closed, and the input holds one night-leg bar on
//    Thursday at 15:00. The session places it in the closed Friday's trading
//    day, so it is still week B's, and the next input is the following
//    Monday's night leg. Week B is confirmed on Thursday's 13:30 bar, the
//    last whole day-leg slot, at that bar's close. The night-leg bar and the
//    following Monday confirm nothing more.
//    No TradingView side: the invented night print on the closed trading
//    day was not measured.
// 7. Control: the bars of 6 with no calendar. Week B stays open on Thursday's
//    13:30 bar and is confirmed by the following Monday's first night-leg bar,
//    as before.
//    No TradingView side: control with the supplied calendar removed.
//
// Source-bound (includes pineforge/source): release profile only.

#include <pineforge/source/pine_strategy_host.hpp>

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
const char* scenario = "init";

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kDay = 24 * 60 * kMinute;
const char* const kSession = "0900-1000";
using Sessions = std::vector<std::pair<std::int64_t, std::int64_t>>;

std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

// An instant `day` days after Monday 2030-01-07, UTC. Week A is days 0 .. 4,
// week B days 7 .. 10 (day 11, its Friday, is closed), the Monday after is
// day 14.
std::int64_t at(int day, int hour, int minute) {
    return (days_from_civil(2030, 1, 7) + day) * kDay + (hour * 60 + minute) * kMinute;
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

// What the script sees on one chart bar: how many weekly and daily buckets
// are confirmed so far, and the close of the last one of each.
struct Seen {
    int weeks = 0;
    double week_close = 0.0;
    int days = 0;
    double day_close = 0.0;
};

class WeekHost final : public source::PineStrategyHost {
public:
    // A UTC symbol on `session`, a chart of `chart`, a "W" request and, with
    // `daily`, a "D" request.
    WeekHost(const char* session, const char* chart, bool daily) {
        set_syminfo_session(session);
        set_syminfo_timezone("UTC");
        register_security_eval(0, "W", chart, /*lookahead_on=*/false);
        if (daily) register_security_eval(1, "D", chart, /*lookahead_on=*/false);
    }
    void evaluate_security(int sec_id, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (sec_id == 0) {
            ++now.weeks;
            now.week_close = bar.close;
        } else if (sec_id == 1) {
            ++now.days;
            now.day_close = bar.close;
        }
    }
    void on_source_bar(const Bar&) override { seen[current_bar_.timestamp] = now; }
    Seen now;
    std::map<std::int64_t, Seen> seen;
};

// One bar at `ts`; its close is its one-based position in the chart.
void add_bar(std::vector<Bar>& bars, std::int64_t ts) {
    const double close = static_cast<double>(bars.size() + 1);
    Bar b{};
    b.timestamp = ts;
    b.open = close; b.high = close + 0.5; b.low = close - 0.5; b.close = close;
    b.volume = 1.0;
    bars.push_back(b);
}

// The twelve bars 09:00 .. 09:55 of each of `days`.
void add_days(std::vector<Bar>& bars, std::initializer_list<int> days) {
    for (const int day : days)
        for (int slot = 0; slot < 12; ++slot) add_bar(bars, at(day, 9, 5 * slot));
}

double close_at(const std::vector<Bar>& bars, std::int64_t ts) {
    for (const Bar& b : bars)
        if (b.timestamp == ts) return b.close;
    return -1.0;
}

// The calendar: every day of week A, Monday .. Thursday of week B, and the
// Monday and Tuesday after, each 09:00 .. 10:00.
Sessions calendar() {
    Sessions out;
    for (const int day : {0, 1, 2, 3, 4, 7, 8, 9, 10, 14, 15})
        out.emplace_back(at(day, 9, 0), at(day, 10, 0));
    return out;
}

// Week A, week B up to its Thursday, a print on week B's closed Friday, and
// the Monday after.
std::vector<Bar> bars_with_print() {
    std::vector<Bar> bars;
    add_days(bars, {0, 1, 2, 3, 4, 7, 8, 9, 10});
    add_bar(bars, at(11, 9, 0));
    add_days(bars, {14});
    return bars;
}

// Runs `bars` on `host`'s chart of `chart`, with `sessions` installed as the
// symbol calendar when given.
std::map<std::int64_t, Seen> run_on(WeekHost& host, const std::vector<Bar>& bars,
                                    const Sessions* sessions, const char* chart) {
    if (sessions != nullptr) {
        ++checks;
        if (!host.set_symbol_calendar(*sessions)) {
            ++failures;
            std::printf("  FAIL [%s] the calendar was refused\n", scenario);
        }
    }
    host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    ++checks;
    if (!host.last_error().empty() || host.seen.size() != bars.size()) {
        ++failures;
        std::printf("  FAIL [%s] run: error '%s', %zu of %zu bars seen\n", scenario,
                    host.last_error().c_str(), host.seen.size(), bars.size());
    }
    return host.seen;
}

std::map<std::int64_t, Seen> run(const std::vector<Bar>& bars, bool with_calendar) {
    WeekHost host(kSession, "5", /*daily=*/true);
    host.set_syminfo_metadata("security_range_start_na_warmup",
                              static_cast<double>(at(0, 0, 0)));
    const Sessions sessions = calendar();
    return run_on(host, bars, with_calendar ? &sessions : nullptr, "5");
}

// ─── A two-leg session, night leg first, on the default request path ────────
//
// A session of two legs whose night leg opens the trading day: the trading
// day of day `d` opens at 15:00 on the weekday before it (a Monday's on the
// Friday before), runs to 05:00, and its day leg runs 08:45 .. 13:45. Trading
// days are Monday .. Friday. Fifteen-minute bars. No range-start flag and only
// the "W" request: the request takes the run's default path, on which the
// chart's own bars date its trading days.
const char* const kNightFirst = "1500-0500,0845-1345:23456";

// The day, relative to Monday 2030-01-07, whose 15:00 opens trading day `d`.
int night_open_day(int d) { return d % 7 == 0 ? d - 3 : d - 1; }

// Two night-leg bars (15:00, 15:15) and the day leg's twenty bars
// (08:45 .. 13:30) of each trading day in `days`.
void add_two_leg_days(std::vector<Bar>& bars, std::initializer_list<int> days) {
    for (const int d : days) {
        add_bar(bars, at(night_open_day(d), 15, 0));
        add_bar(bars, at(night_open_day(d), 15, 15));
        for (int slot = 0; slot < 20; ++slot) add_bar(bars, at(d, 8, 45 + 15 * slot));
    }
}

// The calendar of the two-leg session: week A's days, Monday .. Thursday of
// week B (its Friday, day 11, is closed), and the Monday and Tuesday after,
// each from its night leg's 15:00 to its day leg's 13:45. The Monday after
// opens on the closed Friday's evening.
Sessions two_leg_calendar() {
    Sessions out;
    for (const int d : {0, 1, 2, 3, 4, 7, 8, 9, 10, 14, 15})
        out.emplace_back(at(night_open_day(d), 15, 0), at(d, 13, 45));
    return out;
}

// Week A, week B up to its Thursday, then one night-leg bar on Thursday at
// 15:00: the session places it in the closed Friday's trading day, so it is
// still week B's, and the next input is the following Monday's night leg.
// Then the following Monday.
std::vector<Bar> two_leg_bars() {
    std::vector<Bar> bars;
    add_two_leg_days(bars, {0, 1, 2, 3, 4, 7, 8, 9, 10});
    add_bar(bars, at(10, 15, 0));
    add_two_leg_days(bars, {14});
    return bars;
}

std::map<std::int64_t, Seen> run_two_leg(const std::vector<Bar>& bars, bool with_calendar) {
    WeekHost host(kNightFirst, "15", /*daily=*/false);
    const Sessions sessions = two_leg_calendar();
    return run_on(host, bars, with_calendar ? &sessions : nullptr, "15");
}

Seen at_bar(const std::map<std::int64_t, Seen>& seen, std::int64_t bar) {
    const auto it = seen.find(bar);
    if (it != seen.end()) return it->second;
    ++checks;
    ++failures;
    std::printf("  FAIL [%s] no bar %s\n", scenario, spell(bar).c_str());
    return Seen{};
}

void expect_int(const char* what, std::int64_t bar, int got, int want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s %s: %d, expected %d\n", scenario, spell(bar).c_str(), what,
                got, want);
}

void expect_close(const char* what, std::int64_t bar, double got, double want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s %s: %.2f, expected %.2f\n", scenario, spell(bar).c_str(),
                what, got, want);
}

// The week is confirmed on `bar` (one more week than on `before`, closing at
// `bar`'s close).
void expect_week_on(const std::map<std::int64_t, Seen>& seen, const std::vector<Bar>& bars,
                    std::int64_t before, std::int64_t bar) {
    const Seen prior = at_bar(seen, before), now = at_bar(seen, bar);
    expect_int("weeks confirmed", bar, now.weeks, prior.weeks + 1);
    expect_close("week close", bar, now.week_close, close_at(bars, bar));
}

void test_print_on_closed_day() {
    scenario = "a print on the closed Friday, calendar installed";
    const auto bars = bars_with_print();
    const auto seen = run(bars, true);
    expect_week_on(seen, bars, at(10, 9, 50), at(10, 9, 55));
    const Seen thursday = at_bar(seen, at(10, 9, 55));
    for (const std::int64_t later : {at(11, 9, 0), at(14, 9, 0), at(14, 9, 55)}) {
        const Seen s = at_bar(seen, later);
        expect_int("weeks confirmed", later, s.weeks, thursday.weeks);
        expect_close("week close", later, s.week_close, close_at(bars, at(10, 9, 55)));
    }
}

void test_chart_ends_on_last_day() {
    scenario = "the chart ends on the week's last calendar day";
    std::vector<Bar> bars;
    add_days(bars, {0, 1, 2, 3, 4, 7, 8, 9, 10});
    const auto seen = run(bars, true);
    expect_week_on(seen, bars, at(10, 9, 50), at(10, 9, 55));
}

void test_no_calendar_control() {
    scenario = "the bars with the print, no calendar";
    const auto bars = bars_with_print();
    const auto seen = run(bars, false);
    const Seen before = at_bar(seen, at(10, 9, 50)), thursday = at_bar(seen, at(10, 9, 55));
    expect_int("weeks confirmed", at(10, 9, 55), thursday.weeks, before.weeks);
    const Seen monday = at_bar(seen, at(14, 9, 0));
    expect_int("weeks confirmed", at(14, 9, 0), monday.weeks, thursday.weeks + 1);
}

void test_full_week_control() {
    scenario = "a full week, calendar installed";
    const auto bars = bars_with_print();
    const auto seen = run(bars, true);
    const Seen wednesday = at_bar(seen, at(2, 9, 55));
    for (const std::int64_t open : {at(3, 9, 50), at(3, 9, 55), at(4, 9, 50)})
        expect_int("weeks confirmed", open, at_bar(seen, open).weeks, wednesday.weeks);
    expect_week_on(seen, bars, at(4, 9, 50), at(4, 9, 55));
}

void test_daily_control() {
    scenario = "a daily request, calendar installed";
    const auto bars = bars_with_print();
    const auto seen = run(bars, true);
    for (const int day : {0, 1, 2, 3, 4, 7, 8, 9, 10}) {
        const Seen early = at_bar(seen, at(day, 9, 45)), before = at_bar(seen, at(day, 9, 50));
        const Seen last = at_bar(seen, at(day, 9, 55));
        expect_int("days confirmed", at(day, 9, 50), before.days, early.days);
        expect_int("days confirmed", at(day, 9, 55), last.days, before.days + 1);
        expect_close("day close", at(day, 9, 55), last.day_close, close_at(bars, at(day, 9, 55)));
    }
}

void test_two_leg_night_bar_on_closed_day() {
    scenario = "two legs, a night-leg bar of the closed Friday, calendar installed";
    const auto bars = two_leg_bars();
    const auto seen = run_two_leg(bars, true);
    // Week B is confirmed on its Thursday's last whole day-leg slot.
    expect_week_on(seen, bars, at(10, 13, 15), at(10, 13, 30));
    const Seen thursday = at_bar(seen, at(10, 13, 30));
    for (const std::int64_t later : {at(10, 15, 0), at(11, 15, 0), at(14, 13, 30)}) {
        const Seen s = at_bar(seen, later);
        expect_int("weeks confirmed", later, s.weeks, thursday.weeks);
        expect_close("week close", later, s.week_close, close_at(bars, at(10, 13, 30)));
    }
}

void test_two_leg_no_calendar_control() {
    scenario = "two legs, the same bars, no calendar";
    const auto bars = two_leg_bars();
    const auto seen = run_two_leg(bars, false);
    const Seen before = at_bar(seen, at(10, 13, 15)), thursday = at_bar(seen, at(10, 13, 30));
    expect_int("weeks confirmed", at(10, 13, 30), thursday.weeks, before.weeks);
    const Seen next = at_bar(seen, at(11, 15, 0));
    expect_int("weeks confirmed", at(11, 15, 0), next.weeks, thursday.weeks + 1);
}

}  // namespace

int main() {
    std::printf("request.security W: the calendar's last trading day ends the week\n");
    test_print_on_closed_day();
    test_chart_ends_on_last_day();
    test_no_calendar_control();
    test_full_week_control();
    test_daily_control();
    test_two_leg_night_bar_on_closed_day();
    test_two_leg_no_calendar_control();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
