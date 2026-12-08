// request.security "W" on a two-leg session whose evening leg opens the next
// trading day, with a symbol calendar that closes the last weekday of a week
// (#1454).
//
// A calendar day trades for the period of its own trading date, the date it
// closes on. A day that opens on the evening before a closed Friday and closes
// on the Monday after belongs to the next week, so the week ends on the eve's
// last day-leg bar. And a day whose close cuts its last input slot ends its
// week on that cut slot, not on the whole slot before it.
//
// TradingView: the two-leg symbol's trading days these rows rebuild (the
// evening leg opens the next trading day; the day before a closed Friday),
// measured 2026-12-07.
// Every bar here is invented: a UTC symbol on the session 1500-0500,0845-1345
// (Monday .. Friday), whose evening leg opens the next trading day (a
// Monday's on the Friday before), fifteen-minute bars, a full week A and a
// week B whose Friday the calendar closes. No range-start flag and only the
// "W" request: the chart's own bars date the trading days, and the request
// takes the run's default path.
//
// 1. The chart ends on two bars of the eve's evening leg, and the calendar's
//    next day opens on that evening and closes on the Monday after. Week B is
//    confirmed on Thursday's 13:30 bar, the last day-leg slot, at that bar's
//    close; the 13:15 bar confirms nothing.
// 2. Control: the bars of 1 with no calendar. Week B stays open on Thursday's
//    13:30 bar.
// 3. Week B's Thursday trades its evening leg only: the calendar day runs from
//    Wednesday 15:00 to Thursday 04:50, a close inside the 04:45 slot. Its
//    Friday is closed, and the next calendar day opens on Friday's evening for
//    the Monday after. Week B is confirmed on the 04:45 bar, the day's last
//    slot, at that bar's close; the 04:30 bar, the last whole slot, confirms
//    nothing.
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
// Trading day `d` opens at 15:00 on the weekday before it (a Monday's on the
// Friday before), its evening leg runs to 05:00, and its day leg runs
// 08:45 .. 13:45.
const char* const kSession = "1500-0500,0845-1345:23456";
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
// week B days 7 .. 11 (day 11, its Friday, is closed), the Monday after is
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

// What the script sees on one chart bar: how many weekly buckets are
// confirmed so far, and the close of the last one.
struct Seen {
    int weeks = 0;
    double week_close = 0.0;
};

class TwoLegWeekHost final : public source::PineStrategyHost {
public:
    TwoLegWeekHost() {
        set_syminfo_session(kSession);
        set_syminfo_timezone("UTC");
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

// One bar at `ts`; its close is its one-based position in the chart.
void add_bar(std::vector<Bar>& bars, std::int64_t ts) {
    const double close = static_cast<double>(bars.size() + 1);
    Bar b{};
    b.timestamp = ts;
    b.open = close; b.high = close + 0.5; b.low = close - 0.5; b.close = close;
    b.volume = 1.0;
    bars.push_back(b);
}

// The day, relative to Monday 2030-01-07, whose 15:00 opens trading day `d`.
int evening_open_day(int d) { return d % 7 == 0 ? d - 3 : d - 1; }

// Two evening-leg bars (15:00, 15:15) and the day leg's twenty bars
// (08:45 .. 13:30) of each trading day in `days`.
void add_trading_days(std::vector<Bar>& bars, std::initializer_list<int> days) {
    for (const int d : days) {
        add_bar(bars, at(evening_open_day(d), 15, 0));
        add_bar(bars, at(evening_open_day(d), 15, 15));
        for (int slot = 0; slot < 20; ++slot) add_bar(bars, at(d, 8, 45 + 15 * slot));
    }
}

// Each trading day in `days`, from its evening leg's 15:00 to its day leg's
// 13:45.
void add_calendar_days(Sessions& out, std::initializer_list<int> days) {
    for (const int d : days) out.emplace_back(at(evening_open_day(d), 15, 0), at(d, 13, 45));
}

double close_at(const std::vector<Bar>& bars, std::int64_t ts) {
    for (const Bar& b : bars)
        if (b.timestamp == ts) return b.close;
    return -1.0;
}

// Runs `bars` on a fifteen-minute chart, with `sessions` installed as the
// symbol calendar when given.
std::map<std::int64_t, Seen> run(const std::vector<Bar>& bars, const Sessions* sessions) {
    TwoLegWeekHost host;
    if (sessions != nullptr) {
        ++checks;
        if (!host.set_symbol_calendar(*sessions)) {
            ++failures;
            std::printf("  FAIL [%s] the calendar was refused\n", scenario);
        }
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    ++checks;
    if (!host.last_error().empty() || host.seen.size() != bars.size()) {
        ++failures;
        std::printf("  FAIL [%s] run: error '%s', %zu of %zu bars seen\n", scenario,
                    host.last_error().c_str(), host.seen.size(), bars.size());
    }
    return host.seen;
}

Seen seen_at(const std::map<std::int64_t, Seen>& seen, std::int64_t bar) {
    const auto it = seen.find(bar);
    if (it != seen.end()) return it->second;
    ++checks;
    ++failures;
    std::printf("  FAIL [%s] no bar %s\n", scenario, spell(bar).c_str());
    return Seen{};
}

void expect_weeks(std::int64_t bar, int got, int want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s weeks confirmed: %d, expected %d\n", scenario,
                spell(bar).c_str(), got, want);
}

void expect_week_close(std::int64_t bar, double got, double want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s week close: %.2f, expected %.2f\n", scenario,
                spell(bar).c_str(), got, want);
}

// The week is confirmed on `bar` (one more week than on `before`, closing at
// `bar`'s close), and not on `before` (as many weeks as on `earlier`).
void expect_week_ends_on(const std::map<std::int64_t, Seen>& seen,
                         const std::vector<Bar>& bars, std::int64_t earlier,
                         std::int64_t before, std::int64_t bar) {
    const Seen first = seen_at(seen, earlier), prior = seen_at(seen, before);
    const Seen now = seen_at(seen, bar);
    expect_weeks(before, prior.weeks, first.weeks);
    expect_weeks(bar, now.weeks, prior.weeks + 1);
    expect_week_close(bar, now.week_close, close_at(bars, bar));
}

// Week A, week B up to its Thursday, then two bars of Thursday's evening leg,
// which trade for the Monday after. The chart ends there.
std::vector<Bar> eve_bars() {
    std::vector<Bar> bars;
    add_trading_days(bars, {0, 1, 2, 3, 4, 7, 8, 9, 10});
    add_bar(bars, at(10, 15, 0));
    add_bar(bars, at(10, 15, 15));
    return bars;
}

// Week A's days, Monday .. Thursday of week B, the Monday after, opening on
// Thursday's evening (Friday is closed), and the Tuesday after.
Sessions eve_calendar() {
    Sessions out;
    add_calendar_days(out, {0, 1, 2, 3, 4, 7, 8, 9, 10});
    out.emplace_back(at(10, 15, 0), at(14, 13, 45));
    add_calendar_days(out, {15});
    return out;
}

void test_eve_day_leg_ends_week() {
    scenario = "the eve's day leg, calendar installed";
    const auto bars = eve_bars();
    const Sessions sessions = eve_calendar();
    const auto seen = run(bars, &sessions);
    expect_week_ends_on(seen, bars, at(10, 13, 0), at(10, 13, 15), at(10, 13, 30));
}

void test_eve_day_leg_without_calendar() {
    scenario = "the eve's day leg, no calendar";
    const auto bars = eve_bars();
    const auto seen = run(bars, nullptr);
    const Seen before = seen_at(seen, at(10, 13, 15)), last = seen_at(seen, at(10, 13, 30));
    expect_weeks(at(10, 13, 30), last.weeks, before.weeks);
}

void test_cut_last_slot_ends_week() {
    scenario = "a calendar day whose close cuts its last slot";
    // Week A, Monday .. Wednesday of week B, then Thursday's evening leg on
    // Wednesday night up to the 04:45 slot, then the Monday and Tuesday after.
    std::vector<Bar> bars;
    add_trading_days(bars, {0, 1, 2, 3, 4, 7, 8, 9});
    add_bar(bars, at(9, 15, 0));
    add_bar(bars, at(9, 15, 15));
    add_bar(bars, at(10, 4, 30));
    add_bar(bars, at(10, 4, 45));
    add_trading_days(bars, {14, 15});
    Sessions sessions;
    add_calendar_days(sessions, {0, 1, 2, 3, 4, 7, 8, 9});
    sessions.emplace_back(at(9, 15, 0), at(10, 4, 50));
    sessions.emplace_back(at(11, 15, 0), at(14, 13, 45));
    add_calendar_days(sessions, {15});
    const auto seen = run(bars, &sessions);
    expect_week_ends_on(seen, bars, at(9, 15, 15), at(10, 4, 30), at(10, 4, 45));
}

}  // namespace

int main() {
    std::printf("request.security W: a two-leg week ends on its calendar's last trading day\n");
    test_eve_day_leg_ends_week();
    test_eve_day_leg_without_calendar();
    test_cut_last_slot_ends_week();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
