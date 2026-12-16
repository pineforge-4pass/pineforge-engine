// time() / time_close() reading a later bar over a session slot the input
// holds no bar for, with no symbol calendar installed (the default).
//
// TradingView reads the bar after a chart bar from its calendar for the
// symbol, not from the chart's bars (tests/test_symbol_calendar_tapes.cpp, its
// opening note). A slot of the symbol's session that lies between two bars the
// input holds in one session day is such a calendar slot, so the host reads it
// forward without a calendar too (PineStrategyHost::pine_time_offset,
// unprinted_slot). A session that never closes ("24x7") has no day that ends
// early and none to skip, so there the slot is read between two bars on any
// days: across the trading-day roll and at a day's edge. Every bar here is
// invented: UTC charts, five-minute on a 0900-1000 session unless a scenario
// names another.
//
// 1. One slot without a bar (09:10): each overload reads it as the next bar,
//    through the calls generated code makes.
// 2. The same bars with the session installed as the symbol calendar
//    (set_symbol_calendar): the same readings, the control.
// 3. Two slots without a bar (09:10, 09:15), a whole "10" bar: the next "10"
//    bar is the one no bar was printed in.
// 4. The input's next bar on another session day stands: only a calendar says
//    whether the day went on past its last bar. The control for what does not
//    move.
// 5. A 24x7 session, one minute, bars at 23:53, 23:58 and 00:01: time("", -1)
//    reads 23:54, 23:59 and 00:02. The 23:59 slot lies across the trading-day
//    roll from the input's next bar, and is read as the 23:54 slot inside the
//    day is. These three readings were observed on TradingView with a
//    synthetic script; nothing else is asserted on these bars.
// 6. A session with an overnight break (0900-1000), slots without a bar at
//    the day's edges on both sides of the break: the input's next bar stands,
//    as in 4. Not compared with TradingView: these rows pin the answer the
//    24x7 reading leaves alone.
// 7. A session of two legs with a break inside each day (#1452), 15 minutes,
//    the second leg's open off the first leg's grid, with and without a
//    symbol calendar whose days run from the first leg's open the evening
//    before to the second leg's close (one weekday closed, one early close,
//    Monday's day opening on Friday evening): the bar after a leg's last bar
//    is the next leg's open, never a slot in the break, and a leg's slots are
//    on its own grid.
// 8. The same bars with the legs as separate sessions (the "session_legs"
//    metadata): a leg's last bar is a last bar with and without the calendar,
//    and the bar reaching an early close is one with the calendar.
//    No TradingView side: checks the host's flags with separate leg metadata.
// 9. The same bars with the session's flags per day: the calendar keeps the
//    last bar the session gives before the weekend.
//    No TradingView side: control for the host's per-day flags.
// 10. A session of one window with a calendar: the last bar the input prints
//     on a day well before the calendar day's close is no last bar (the
//     calendar day goes on), while the bar reaching a full day's close is one.
//     No TradingView side: this partial input and supplied calendar are an
//     invented boundary for the host's last-bar flag.
//
// Source-bound (includes pineforge/source): release profile only.

#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

int checks = 0;
int failures = 0;
const char* scenario = "init";

#define CHECK(expr)                                                            \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expr)) {                                                         \
            ++failures;                                                        \
            std::printf("  FAIL [%s] line %d: %s\n", scenario, __LINE__, #expr); \
        }                                                                      \
    } while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kDay = 24 * 60 * kMinute;
const char* const kSession = "0900-1000";
// The session that never closes.
const char* const kAllDay = "24x7";
using Sessions = std::vector<std::pair<std::int64_t, std::int64_t>>;

std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

// An instant of Tuesday 2030-01-08 (`day` 0) or of the Wednesday after it
// (`day` 1), UTC.
std::int64_t at(int day, int hour, int minute) {
    return (days_from_civil(2030, 1, 8) + day) * kDay + (hour * 60 + minute) * kMinute;
}

// "d<day> HH:MM" of an instant, "na" for na.
std::string spell(std::int64_t ms) {
    if (is_na(ms)) return "na";
    const std::int64_t minutes = (ms - at(0, 0, 0)) / kMinute;
    char out[72];
    std::snprintf(out, sizeof out, "d%lld %02lld:%02lld",
                  static_cast<long long>(minutes / (24 * 60)),
                  static_cast<long long>(minutes % (24 * 60) / 60),
                  static_cast<long long>(minutes % 60));
    return out;
}

void expect(const char* what, std::int64_t bar, std::int64_t got, std::int64_t want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s %s: host %s, expected %s\n", scenario, spell(bar).c_str(),
                what, spell(got).c_str(), spell(want).c_str());
}

// What one bar reads, each field the call generated code makes for the Pine
// expression beside it.
struct Reading {
    std::int64_t next_open = 0;      // time("", bars_back = -1)
    std::int64_t next_close = 0;     // time_close("", bars_back = -1)
    std::int64_t session_open = 0;   // time("", "0900-1000", -1)
    std::int64_t session_close = 0;  // time_close("", "0900-1000", -1)
    std::int64_t zone_open = 0;      // time("", "0900-1000", "UTC", -1)
    std::int64_t zone_close = 0;     // time_close("", "0900-1000", "UTC", -1)
    std::int64_t step_open = 0;      // time("", 0, -1)
    std::int64_t step_close = 0;     // time_close("", 0, -1)
    std::int64_t second_open = 0;    // time("", bars_back = -2)
    std::int64_t prior_open = 0;     // time("", bars_back = 1)
    std::int64_t ten_open = 0;       // time("10", 0, -1)
    std::int64_t ten_close = 0;      // time_close("10", 0, -1)
    std::int64_t step_back_open = 0; // time("", 0, 1)
    bool islastbar = false;          // session.islastbar
    bool islastbar_regular = false;  // session.islastbar_regular
};

class SlotHost final : public source::PineStrategyHost {
public:
    // A UTC symbol whose session is `symbol_session`.
    explicit SlotHost(const char* symbol_session) {
        set_syminfo_session(symbol_session);
        set_syminfo_timezone("UTC");
    }
    void on_source_bar(const Bar&) override {
        const std::int64_t t = current_bar_.timestamp;
        const std::string none;
        const std::string session = kSession;
        const std::string utc = "UTC";
        const std::string ten = "10";
        Reading r;
        r.next_open = pine_time_offset(t, -1, none, none, none, 0, false);
        r.next_close = pine_time_offset(t, -1, none, none, none, 0, true);
        r.session_open = pine_time_offset(t, -1, none, session, none, 0, false);
        r.session_close = pine_time_offset(t, -1, none, session, none, 0, true);
        r.zone_open = pine_time_offset(t, -1, none, session, utc, 0, false);
        r.zone_close = pine_time_offset(t, -1, none, session, utc, 0, true);
        r.step_open = pine_time_offset(t, 0, none, none, none, -1, false);
        r.step_close = pine_time_offset(t, 0, none, none, none, -1, true);
        r.second_open = pine_time_offset(t, -2, none, none, none, 0, false);
        r.prior_open = pine_time_offset(t, 1, none, none, none, 0, false);
        r.ten_open = pine_time_offset(t, 0, ten, none, none, -1, false);
        r.ten_close = pine_time_offset(t, 0, ten, none, none, -1, true);
        r.step_back_open = pine_time_offset(t, 0, none, none, none, 1, false);
        r.islastbar = session_islastbar_;
        r.islastbar_regular = session_islastbar_regular_;
        seen[t] = r;
    }
    std::map<std::int64_t, Reading> seen;
};

// Runs a chart of `timeframe` (five minutes unless named) holding one bar at
// each of `opens`, on a symbol whose session is `symbol_session` (0900-1000
// unless named); `calendar`, when given, is installed as the symbol calendar;
// `separate_legs` names the session's comma-separated ranges separate sessions
// (the "session_legs" metadata).
std::map<std::int64_t, Reading> read(const std::vector<std::int64_t>& opens,
                                     const Sessions* calendar = nullptr,
                                     const char* timeframe = "5",
                                     const char* symbol_session = kSession,
                                     bool separate_legs = false) {
    std::vector<Bar> bars;
    double close = 4.0;
    for (const std::int64_t ts : opens) {
        Bar b{};
        b.timestamp = ts;
        b.open = close; b.high = close + 1.0; b.low = close - 1.0; b.close = close;
        b.volume = 1.0;
        bars.push_back(b);
        close += 1.0;
    }
    SlotHost host(symbol_session);
    if (separate_legs) host.set_syminfo_metadata("session_legs", 1.0);
    if (calendar != nullptr) CHECK(host.set_symbol_calendar(*calendar));
    host.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
    CHECK(host.last_error().empty());
    CHECK(host.seen.size() == opens.size());
    return host.seen;
}

const Reading* reading_at(const std::map<std::int64_t, Reading>& seen, std::int64_t bar) {
    const auto it = seen.find(bar);
    CHECK(it != seen.end());
    return it == seen.end() ? nullptr : &it->second;
}

// The six bars of the 09:00 hour's first seven slots: 09:10 holds none.
std::vector<std::int64_t> gapped_bars() {
    return {at(0, 9, 0), at(0, 9, 5), at(0, 9, 15), at(0, 9, 20), at(0, 9, 25), at(0, 9, 30)};
}

// Every bar's readings on gapped_bars(): the bar after 09:05 is the 09:10
// slot, and the bar before 09:15 the 09:05 bar the input holds.
void check_gapped(const std::map<std::int64_t, Reading>& seen) {
    struct Row {
        std::int64_t bar, next_open, next_close, second_open, prior_open;
    };
    const Row rows[] = {
        {at(0, 9, 0), at(0, 9, 5), at(0, 9, 10), at(0, 9, 10), na<std::int64_t>()},
        {at(0, 9, 5), at(0, 9, 10), at(0, 9, 15), at(0, 9, 15), at(0, 9, 0)},
        {at(0, 9, 15), at(0, 9, 20), at(0, 9, 25), at(0, 9, 25), at(0, 9, 5)},
        {at(0, 9, 20), at(0, 9, 25), at(0, 9, 30), at(0, 9, 30), at(0, 9, 15)},
        {at(0, 9, 25), at(0, 9, 30), at(0, 9, 35), at(0, 9, 35), at(0, 9, 20)},
        {at(0, 9, 30), at(0, 9, 35), at(0, 9, 40), at(0, 9, 40), at(0, 9, 25)},
    };
    for (const Row& row : rows) {
        const Reading* r = reading_at(seen, row.bar);
        if (r == nullptr) continue;
        expect("time(\"\", -1)", row.bar, r->next_open, row.next_open);
        expect("time_close(\"\", -1)", row.bar, r->next_close, row.next_close);
        expect("time(\"\", session, -1)", row.bar, r->session_open, row.next_open);
        expect("time_close(\"\", session, -1)", row.bar, r->session_close, row.next_close);
        expect("time(\"\", session, tz, -1)", row.bar, r->zone_open, row.next_open);
        expect("time_close(\"\", session, tz, -1)", row.bar, r->zone_close, row.next_close);
        expect("time(\"\", 0, -1)", row.bar, r->step_open, row.next_open);
        expect("time_close(\"\", 0, -1)", row.bar, r->step_close, row.next_close);
        expect("time(\"\", -2)", row.bar, r->second_open, row.second_open);
        expect("time(\"\", 1)", row.bar, r->prior_open, row.prior_open);
    }
}

void test_slot_between_two_bars() {
    scenario = "a slot between two bars, no calendar";
    check_gapped(read(gapped_bars()));
}

void test_calendar_control() {
    scenario = "the same bars, the session as the symbol calendar";
    const Sessions calendar = {{at(0, 9, 0), at(0, 10, 0)}};
    check_gapped(read(gapped_bars(), &calendar));
}

void test_whole_timeframe_bar_without_bars() {
    scenario = "a whole \"10\" bar without bars, no calendar";
    const auto seen = read({at(0, 9, 0), at(0, 9, 5), at(0, 9, 20), at(0, 9, 25)});
    struct Row {
        std::int64_t bar, ten_open, ten_close;
    };
    const Row rows[] = {
        {at(0, 9, 0), at(0, 9, 10), at(0, 9, 20)},
        {at(0, 9, 5), at(0, 9, 10), at(0, 9, 20)},
        {at(0, 9, 20), at(0, 9, 30), at(0, 9, 40)},
        {at(0, 9, 25), at(0, 9, 30), at(0, 9, 40)},
    };
    for (const Row& row : rows) {
        const Reading* r = reading_at(seen, row.bar);
        if (r == nullptr) continue;
        expect("time(\"10\", 0, -1)", row.bar, r->ten_open, row.ten_open);
        expect("time_close(\"10\", 0, -1)", row.bar, r->ten_close, row.ten_close);
    }
    // Both slots are read in turn: 09:10 after 09:05, then 09:15.
    if (const Reading* r = reading_at(seen, at(0, 9, 5))) {
        expect("time(\"\", -1)", at(0, 9, 5), r->next_open, at(0, 9, 10));
        expect("time(\"\", -2)", at(0, 9, 5), r->second_open, at(0, 9, 15));
    }
}

void test_next_session_day_stands() {
    scenario = "the input's next bar on another session day";
    const auto seen = read({at(0, 9, 0), at(0, 9, 5), at(1, 9, 0), at(1, 9, 5)});
    if (const Reading* r = reading_at(seen, at(0, 9, 5))) {
        expect("time(\"\", -1)", at(0, 9, 5), r->next_open, at(1, 9, 0));
        expect("time_close(\"\", -1)", at(0, 9, 5), r->next_close, at(1, 9, 5));
        expect("time(\"\", 0, -1)", at(0, 9, 5), r->step_open, at(1, 9, 0));
        expect("time(\"\", -2)", at(0, 9, 5), r->second_open, at(1, 9, 5));
        expect("time(\"10\", 0, -1)", at(0, 9, 5), r->ten_open, at(1, 9, 0));
        expect("time_close(\"10\", 0, -1)", at(0, 9, 5), r->ten_close, at(1, 9, 10));
    }
    if (const Reading* r = reading_at(seen, at(1, 9, 0)))
        expect("time(\"\", 1)", at(1, 9, 0), r->prior_open, at(0, 9, 5));
    // Past the input the session clock answers, as before.
    if (const Reading* r = reading_at(seen, at(1, 9, 5)))
        expect("time(\"\", -1)", at(1, 9, 5), r->next_open, at(1, 9, 10));
}

void test_slot_across_the_day_roll() {
    // No bar at 23:54-23:57, at 23:59 or at the next day's 00:00.
    const std::vector<std::int64_t> bars{at(0, 23, 53), at(0, 23, 58), at(1, 0, 1)};
    struct Row {
        std::int64_t bar, next_open;
    };
    const Row rows[] = {
        // Inside the day: the next minute, which holds no bar.
        {at(0, 23, 53), at(0, 23, 54)},
        // Across the roll: the day's last minute, which holds no bar.
        {at(0, 23, 58), at(0, 23, 59)},
        // The input's last bar: the session clock answers.
        {at(1, 0, 1), at(1, 0, 2)},
    };
    for (const char* session : {"", kAllDay, "0000-0000:1234567", "0000-2400:1234567"}) {
        scenario = session;
        const auto seen = read(bars, nullptr, "1", session);
        for (const Row& row : rows) {
            if (const Reading* r = reading_at(seen, row.bar))
                expect("time(\"\", -1)", row.bar, r->next_open, row.next_open);
        }
    }
    // A daily break, restricted weekdays or an implicit day list keeps the next print.
    for (const char* session : {"0001-0000:1234567", "0000-0000:23456", "0000-0000"}) {
        scenario = session;
        const auto seen = read(bars, nullptr, "1", session);
        if (const Reading* r = reading_at(seen, bars[1]))
            expect("time(\"\", -1)", bars[1], r->next_open, bars[2]);
    }
}

// One bar's readings on the chart's own timeframe, with no session argument:
// the bar after it and that bar's close, the second bar after it, and the bar
// before it.
struct ChartRow {
    std::int64_t bar, next_open, next_close, second_open, prior_open;
};

void check_chart_rows(const std::map<std::int64_t, Reading>& seen,
                      const std::vector<ChartRow>& rows) {
    for (const ChartRow& row : rows) {
        const Reading* r = reading_at(seen, row.bar);
        if (r == nullptr) continue;
        expect("time(\"\", -1)", row.bar, r->next_open, row.next_open);
        expect("time_close(\"\", -1)", row.bar, r->next_close, row.next_close);
        expect("time(\"\", 0, -1)", row.bar, r->step_open, row.next_open);
        expect("time_close(\"\", 0, -1)", row.bar, r->step_close, row.next_close);
        expect("time(\"\", -2)", row.bar, r->second_open, row.second_open);
        expect("time(\"\", 1)", row.bar, r->prior_open, row.prior_open);
    }
}

void test_overnight_break_stands() {
    scenario = "an overnight break: slots at the day's edges on both sides";
    // No bar at 09:50 or 09:55 before the break, nor at 09:00 after it. The
    // input's next bar stands on both counts, with no calendar to say that
    // the first day went on to its close or that the second opened on time.
    // Pinned rows: the same readings with and without the 24x7 rule.
    const auto seen = read({at(0, 9, 45), at(1, 9, 5)});
    check_chart_rows(seen, {
        {at(0, 9, 45), at(1, 9, 5), at(1, 9, 10), at(1, 9, 10), na<std::int64_t>()},
        {at(1, 9, 5), at(1, 9, 10), at(1, 9, 15), at(1, 9, 15), at(0, 9, 45)},
    });
}

// Two legs every day of the week, the first across midnight: 20:00-01:00,
// then 03:10-07:10. The second leg opens 130 minutes after the first closes,
// off the first leg's grid of 15-minute steps.
const char* const kTwoLegs = "2000-0100,0310-0710:1234567";

// A 15-minute chart on kTwoLegs. Wednesday's day (from Tuesday 20:00) at both
// legs' edges; Friday's day (from Thursday 20:00, Thursday's day closed) up to
// the bar reaching its early close; Monday's day, from Friday 20:00, with the
// first leg's last bar early on Saturday and the second leg on Monday.
std::vector<std::int64_t> two_leg_bars() {
    return {at(0, 20, 0), at(1, 0, 30), at(1, 0, 45), at(1, 3, 10), at(1, 3, 25),
            at(1, 6, 40), at(1, 6, 55),
            at(2, 20, 0), at(3, 0, 45), at(3, 3, 10), at(3, 4, 55),
            at(3, 20, 0), at(4, 0, 30), at(4, 0, 45), at(6, 3, 10), at(6, 3, 25),
            at(6, 6, 55)};
}

// The symbol calendar of two_leg_bars(): a day runs from its first leg's open
// the evening before to its second leg's close. Thursday's day is not held;
// Friday's closes early, at 05:10; Monday's opens on Friday evening.
Sessions two_leg_calendar() {
    return {{at(0, 20, 0), at(1, 7, 10)},
            {at(2, 20, 0), at(3, 5, 10)},
            {at(3, 20, 0), at(6, 7, 10)}};
}

void expect_flag(const char* what, std::int64_t bar, bool got, bool want) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::printf("  FAIL [%s] bar %s %s: host %d, expected %d\n", scenario, spell(bar).c_str(),
                what, got ? 1 : 0, want ? 1 : 0);
}

// The bar after each leg edge of two_leg_bars(), and the bar before a second
// leg's first bar. The input holds each of them, so the calendar and the
// input's next bar give one answer.
void check_two_leg_slots(const std::map<std::int64_t, Reading>& seen) {
    struct Row {
        std::int64_t bar, next_open, next_close;
    };
    const Row rows[] = {
        // A first leg's last bar: the second leg's open, past the break.
        {at(1, 0, 45), at(1, 3, 10), at(1, 3, 25)},
        // A second leg's first bar: the next step of that leg's own grid.
        {at(1, 3, 10), at(1, 3, 25), at(1, 3, 40)},
        // The last bar before the closed day: the next day's first open.
        {at(1, 6, 55), at(2, 20, 0), at(2, 20, 15)},
        // The bar reaching the early close: the next day's first open.
        {at(3, 4, 55), at(3, 20, 0), at(3, 20, 15)},
        // The last first-leg bar before the weekend: Monday's second leg.
        {at(4, 0, 45), at(6, 3, 10), at(6, 3, 25)},
    };
    for (const Row& row : rows) {
        const Reading* r = reading_at(seen, row.bar);
        if (r == nullptr) continue;
        expect("time(\"\", -1)", row.bar, r->next_open, row.next_open);
        expect("time_close(\"\", -1)", row.bar, r->next_close, row.next_close);
        expect("time(\"\", 0, -1)", row.bar, r->step_open, row.next_open);
        expect("time_close(\"\", 0, -1)", row.bar, r->step_close, row.next_close);
    }
    // A second leg's first bar steps back to the first leg's last bar, on the
    // same day and across the weekend.
    if (const Reading* r = reading_at(seen, at(1, 3, 10)))
        expect("time(\"\", 0, 1)", at(1, 3, 10), r->step_back_open, at(1, 0, 45));
    if (const Reading* r = reading_at(seen, at(6, 3, 10)))
        expect("time(\"\", 0, 1)", at(6, 3, 10), r->step_back_open, at(4, 0, 45));
}

void test_two_legs_next_bar() {
    scenario = "two legs with a break, no calendar";
    check_two_leg_slots(read(two_leg_bars(), nullptr, "15", kTwoLegs));
    scenario = "two legs with a break, the calendar's days";
    const Sessions calendar = two_leg_calendar();
    check_two_leg_slots(read(two_leg_bars(), &calendar, "15", kTwoLegs));
}

struct LastBarRow {
    std::int64_t bar;
    bool last;
};

void check_last_bars(const std::map<std::int64_t, Reading>& seen,
                     const std::vector<LastBarRow>& rows) {
    for (const LastBarRow& row : rows) {
        const Reading* r = reading_at(seen, row.bar);
        if (r == nullptr) continue;
        expect_flag("session.islastbar", row.bar, r->islastbar, row.last);
        expect_flag("session.islastbar_regular", row.bar, r->islastbar_regular, row.last);
    }
}

void test_two_legs_last_bars() {
    // The rows both runs share: a bar inside the first leg, both legs' last
    // bars of Wednesday's day, and the first leg's last bar before the weekend.
    const std::vector<LastBarRow> rows = {
        {at(1, 0, 30), false},
        {at(1, 0, 45), true},
        {at(1, 6, 55), true},
        {at(4, 0, 45), true},
    };
    scenario = "two legs as separate sessions, no calendar";
    check_last_bars(read(two_leg_bars(), nullptr, "15", kTwoLegs, true), rows);
    scenario = "two legs as separate sessions, the calendar's days";
    const Sessions calendar = two_leg_calendar();
    const auto seen = read(two_leg_bars(), &calendar, "15", kTwoLegs, true);
    check_last_bars(seen, rows);
    // The bar reaching Friday's early close ends its day.
    check_last_bars(seen, {{at(3, 4, 55), true}});
}

void test_calendar_keeps_last_bar() {
    // Flags per session day: the first leg's last bar early on Saturday is the
    // last bar the session gives (the next bar is on Monday's session day).
    // The calendar's day goes on to Monday's second leg; it does not clear it.
    const std::vector<LastBarRow> rows = {{at(4, 0, 45), true}};
    scenario = "flags per day, no calendar";
    check_last_bars(read(two_leg_bars(), nullptr, "15", kTwoLegs), rows);
    scenario = "flags per day, the calendar's days";
    const Sessions calendar = two_leg_calendar();
    check_last_bars(read(two_leg_bars(), &calendar, "15", kTwoLegs), rows);
}

void test_one_window_feed_stops_early() {
    // 0900-1000, five minutes. Tuesday holds the whole day. Wednesday's bars
    // stop at 09:20, well before its calendar day closes at 10:00, and the
    // next bar is Thursday's 09:00. On one window the calendar's day goes on
    // past Wednesday's 09:20, so that bar is no last bar; Tuesday's 09:55
    // reaches the day's close and is one.
    std::vector<std::int64_t> opens;
    for (int minute = 0; minute < 60; minute += 5) opens.push_back(at(0, 9, minute));
    for (int minute = 0; minute <= 20; minute += 5) opens.push_back(at(1, 9, minute));
    opens.push_back(at(2, 9, 0));
    opens.push_back(at(2, 9, 5));
    const Sessions calendar = {{at(0, 9, 0), at(0, 10, 0)},
                               {at(1, 9, 0), at(1, 10, 0)},
                               {at(2, 9, 0), at(2, 10, 0)}};
    scenario = "one window, the calendar's days: the input stops early";
    check_last_bars(read(opens, &calendar), {{at(0, 9, 55), true}, {at(1, 9, 20), false}});
}

void test_projected_predecessor() {
    scenario = "step back beyond the last retained bar";
    struct Projection : source::PineStrategyHost {
        std::int64_t prior = 0;
        std::int64_t next = 0;
        void on_source_bar(const Bar& bar) override {
            prior = pine_time_offset(bar.timestamp, -2, "", "", "", 1, false);
            next = pine_time_offset(bar.timestamp, -1, "", "", "", 0, false);
        }
    } host;
    host.set_syminfo_session(kSession);
    host.set_syminfo_timezone("UTC");
    const Bar bar{1, 1, 1, 1, 1, at(0, 9, 20)};
    host.run(&bar, 1, "5", "5");
    CHECK(host.last_error().empty() && host.next > bar.timestamp && host.prior == host.next);
}

void test_requested_day_bounds() {
    scenario = "requested day with a different zone and shorter dated session";
    struct Bounds : source::PineStrategyHost {
        bool matches = false;
        void on_source_bar(const Bar& bar) override {
            const auto t = bar.timestamp;
            const std::string zone = "Asia/Tokyo";
            const auto open = timeframe_time(t, "D", "", zone, "5", "UTC", kSession);
            const auto close = timeframe_time_close(t, "D", "", zone, "5", "UTC", kSession);
            matches = pine_time_offset(t, 0, "D", "", zone, 0, false) == open
                && pine_time_offset(t, 0, "D", "", zone, 0, true) == close;
        }
    } host;
    host.set_syminfo_session(kSession);
    host.set_syminfo_timezone("UTC");
    const Bar bar{1, 1, 1, 1, 1, at(0, 9, 20)};
    const bool installed = host.set_symbol_calendar({{at(0, 9, 15), at(0, 9, 45)}});
    host.run(&bar, 1, "5", "5");
    CHECK(installed && host.last_error().empty() && host.matches);
}

}  // namespace

int main() {
    std::printf("time() / time_close(): a session slot the input holds no bar for\n");
    test_slot_between_two_bars();
    test_calendar_control();
    test_whole_timeframe_bar_without_bars();
    test_next_session_day_stands();
    test_slot_across_the_day_roll();
    test_overnight_break_stands();
    test_two_legs_next_bar();
    test_two_legs_last_bars();
    test_calendar_keeps_last_bar();
    test_one_window_feed_stops_early();
    test_projected_predecessor();
    test_requested_day_bounds();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
