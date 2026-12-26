// The calendar's answer for a whole stretch of bars is its answer for each of them.
//
// interval_stretch (src/native_calendar_memo.hpp) answers once for bars that
// follow each other at one length, and the next bar is the last one plus that
// length. The reference is the memo-free interval_containing, which knows no
// stretch: both are asked for every bar of the year 2025, and all five times
// must agree. The sessions run around the clock, have a hole over noon, run
// over midnight, pause, end early on some days, and stand in zones that change
// their clock, also in the middle of a night. The bars are of 1, 5, 15, 45, 60
// and 240 minutes, a day, a week and a month, over inputs of the same length
// and over one-minute inputs. Hours with a night beside the day, and dates with
// hours of their own among them, are asked for eight weeks: there a day, a week
// and a month at both ends of every hour.
//
// How often a run asks its calendar follows from the days and their parts, not
// from the bars: the numbers are worked out by hand, and twice the bars a day
// ask no oftener. So it is where a bar of the chart opens at another time than
// the hours have it.
//
// Source-free: this TU links the generic kernel alone.

#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>

#include "../src/native_calendar_memo.hpp"
#include "../src/native_execution_consumer.hpp"
#include "../src/timezone.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {

struct NativeExecutionConsumerProbe {
    static std::uint64_t interval_resolutions(const BacktestEngine& host) {
        return NativeExecutionConsumer::bound(host).calendar_memo_.interval_resolutions();
    }
    static std::uint64_t past_the_clock(const BacktestEngine& host) {
        return NativeExecutionConsumer::bound(host).clock_.asked;
    }
};

}  // inline namespace engine_script_run_v23
}  // namespace pineforge

namespace {
using namespace pineforge::native_calendar;

int failures = 0;
std::string scenario;

#define CHECK(condition) do {                                                  \
    if (!(condition) && ++failures <= 20)                                      \
        std::fprintf(stderr, "FAIL [%s] %s:%d %s\n", scenario.c_str(),        \
                     __FILE__, __LINE__, #condition);                          \
} while (0)

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;
constexpr std::int64_t kFrom = 1735689600000LL;  // 2025-01-01 00:00 UTC
constexpr std::int64_t kTo = kFrom + 365 * kDay;

Timeframe tf(const char* text) {
    const auto parsed = parse_timeframe(text);
    CHECK(parsed.has_value());
    return parsed.value_or(Timeframe{});
}

SessionCalendar calendar(const char* session, const char* zone) {
    const auto parsed = parse_session(session, zone, as_written);
    CHECK(parsed.has_value());
    return parsed.value_or(SessionCalendar{});
}

bool same(const NativeInterval& a, const NativeInterval& b) {
    return a.open_ms == b.open_ms && a.eligible_open_ms == b.eligible_open_ms
        && a.last_traded_close_ms == b.last_traded_close_ms
        && a.next_period_open_ms == b.next_period_open_ms
        && a.next_input_open_ms == b.next_input_open_ms;
}

struct Walk {
    long long bars = 0;
    long long stretches = 0;
    std::uint64_t resolutions = 0;
};

// Every bar of the year, or of a part of it, one after the other, with the
// stretch in hand: a new one only where the last one doesn't hold the bar.
Walk walk_year(const SessionCalendar& cal, const char* script_text, const char* input_text,
               std::int64_t from = kFrom, std::int64_t to = kTo) {
    const Timeframe script = tf(script_text);
    const Timeframe input = tf(input_text);
    scenario = cal.timezone() + " '" + cal.literal() + "' " + script_text + " over " + input_text;
    Walk out;
    SessionDayMemo memo;
    std::optional<IntervalStretch> held;
    for (std::int64_t ms = from; ms < to;) {
        if (!held || !held->holds(ms)) {
            held = interval_stretch(cal, script, input, ms, memo);
            ++out.stretches;
        }
        const auto one = interval_containing(cal, script, input, ms);
        CHECK(one.has_value() && held.has_value());
        if (!one || !held) break;
        const bool open_alike = same(held->at(ms), *one);
        // The bar's last traded instant is the same bar.
        const std::int64_t late = one->last_traded_close_ms - 1;
        const bool late_alike = !held->holds(late) || (script_text == input_text && out.bars % 16 != 0)
            || same(held->at(late), interval_containing(cal, script, input, late).value_or(NativeInterval{}));
        CHECK(open_alike);
        CHECK(late_alike);
        if (!open_alike || !late_alike) {
            std::fprintf(stderr, "  at %lld\n", static_cast<long long>(ms));
            break;
        }
        CHECK(one->next_input_open_ms > ms);
        if (one->next_input_open_ms <= ms) break;
        ms = one->next_input_open_ms;
        ++out.bars;
    }
    out.resolutions = memo.interval_resolutions();
    return out;
}

struct Hours {
    const char* session;
    const char* zone;
    // The most stretches a day needs for bars of any fixed length: one for
    // the bars alike and one for the last bar, for each part of the day.
    int a_day;
};

const std::vector<Hours> kHours = {
    {"24x7", "UTC", 1},
    {"24x7", "America/New_York", 2},
    {"0900-1130,1230-1500", "Asia/Tokyo", 4},
    {"1800-1700", "America/New_York", 2},
    {"2100-0230S0900-1015S1030-1130S1330-1500", "Asia/Shanghai", 12},
    {"0930-1600#20251128/0930-1300#20251129/0930-1600", "America/New_York", 3},
    {"0930-1600:2356|0930-1300:4", "America/New_York", 3},
    {"2200-0600U0700-2100:1234567", "Europe/London", 6},
};

void every_bar_of_a_year() {
    const char* const fixed[] = {"1", "5", "15", "45", "60", "240"};
    for (const Hours& hours : kHours) {
        const SessionCalendar cal = calendar(hours.session, hours.zone);
        long long finest = 0;
        for (const char* length : fixed) {
            const Walk own = walk_year(cal, length, length);
            std::printf("%-60s %8lld bars %6lld stretches %6llu questions\n", scenario.c_str(),
                        own.bars, own.stretches, static_cast<unsigned long long>(own.resolutions));
            CHECK(own.bars > 365);
            CHECK(own.stretches <= 366LL * hours.a_day);
            CHECK(own.resolutions == static_cast<std::uint64_t>(own.stretches));
            // Five times the bars a day ask no oftener.
            if (std::string(length) == "1") finest = own.stretches;
            if (std::string(length) == "5") CHECK(finest <= own.stretches);
            if (std::string(length) != "1") (void)walk_year(cal, length, "1");
        }
        for (const char* length : {"D", "W", "M"}) {
            CHECK(walk_year(cal, length, length).bars >= 12);
            CHECK(walk_year(cal, length, "1").bars >= 12);
        }
    }
}

// A night beside a day. It counts for the next date that trades, also over a weekend
// and with the day first in the text, and some dates have hours of their own.
const std::vector<Hours> kNights = {
    {"0900-1500,2100-0230", "Asia/Tokyo", 4},
    {"1500-0500,0845-1345", "Asia/Tokyo", 4},
    {"2000-0400,0600-1700:234567", "America/New_York", 4},
    {"1900-0745U0830-1315#20251110/2000-0745U0830-1315", "Asia/Tokyo", 6},
    {"1800F-0300U1000-1400:3456|1800F3-0300F2U1000-1400:2", "UTC", 6},
    // A day without its night, a night with a short day, a night alone.
    {"1500-0500,0845-1345#20251106/0845-1200#20251107/1500-0500,0845-1200"
     "#20251110/1500-0500,0845-1345#20251113/1500-0230#20251114/1500-0500,0845-1345",
     "Asia/Tokyo", 4},
};

// Both ways at both ends of every hour, in the hours and outside them. A day, a
// week or a month is one answer up to the end of the trading day.
void every_hour(const SessionCalendar& cal, const char* script_text, const char* input_text,
                std::int64_t from, std::int64_t to) {
    const Timeframe script = tf(script_text);
    const Timeframe input = tf(input_text);
    scenario = cal.timezone() + " '" + cal.literal() + "' every hour, " + script_text + " over "
        + input_text;
    SessionDayMemo memo;
    std::optional<IntervalStretch> held;
    long long stretches = 0;
    long long bars = 0;
    std::int64_t last_open = 0;
    for (std::int64_t hour = from; hour < to; hour += kHour) {
        for (const std::int64_t ms : {hour - 1, hour}) {
            if (!held || !held->holds(ms)) {
                held = interval_stretch(cal, script, input, ms, memo);
                ++stretches;
            }
            const auto one = interval_containing(cal, script, input, ms);
            const bool alike = one && held && same(held->at(ms), *one);
            CHECK(alike);
            if (!alike) {
                std::fprintf(stderr, "  at %lld\n", static_cast<long long>(ms));
                return;
            }
            if (one->open_ms != last_open) ++bars;
            last_open = one->open_ms;
        }
    }
    // One for each trading day, those at the two ends and one where the clock changes.
    CHECK(stretches <= (to - from) / kDay + 3);
    CHECK(bars >= 3);
}

void nights_beside_a_day() {
    // From Monday 2025-10-20 on. October and November end on a weekend, and the
    // clock of New York goes back in the night of November 2.
    constexpr std::int64_t from = kFrom + 292 * kDay;
    constexpr std::int64_t to = from + 56 * kDay;
    for (const Hours& hours : kNights) {
        const SessionCalendar cal = calendar(hours.session, hours.zone);
        for (const char* length : {"5", "45", "240"}) {
            const Walk own = walk_year(cal, length, length, from, to);
            CHECK(own.bars > 56);
            CHECK(own.stretches <= 57LL * hours.a_day);
            (void)walk_year(cal, length, "1", from, to);
        }
        for (const char* length : {"D", "W", "M"}) {
            every_hour(cal, length, length, from, to);
            every_hour(cal, length, "1", from, to);
        }
    }
}

// Worked out by hand.
void a_stretch_in_numbers() {
    scenario = "in numbers";
    SessionDayMemo memo;
    // Around the clock in UTC a day is one stretch, whatever the length.
    const SessionCalendar round = calendar("24x7", "UTC");
    for (const char* length : {"1", "5", "240"}) {
        const auto day = interval_stretch(round, tf(length), tf(length), kFrom, memo);
        CHECK(day && day->from_ms == kFrom && day->through_ms == kFrom + kDay - 1);
        CHECK(day && day->length_ms == tf(length).count() * kMinute);
    }
    // 09:30 to 16:00 in hours: six bars alike, and the half hour at the end stands alone.
    const SessionCalendar shares = calendar("0930-1600", "America/New_York");
    const std::int64_t open = 1741613400000LL;  // 2025-03-10 09:30 in New York
    SessionDayMemo other;
    auto hours = interval_stretch(shares, tf("60"), tf("60"), open, other);
    CHECK(hours && hours->length_ms == kHour && hours->through_ms == open + 6 * kHour - 1);
    CHECK(hours && same(hours->at(open + 5 * kHour),
                        {open + 5 * kHour, open + 5 * kHour, open + 6 * kHour, open + 6 * kHour,
                         open + 6 * kHour}));
    CHECK(hours && same(hours->at(open + 90 * kMinute),
                        {open + kHour, open + kHour, open + 2 * kHour, open + 2 * kHour,
                         open + 2 * kHour}));
    const auto end = interval_stretch(shares, tf("60"), tf("60"), open + 6 * kHour, other);
    CHECK(end && end->length_ms == 0 && end->from_ms == open + 6 * kHour);
    CHECK(end && end->interval.last_traded_close_ms == open + 390 * kMinute
          && end->interval.next_input_open_ms == open + kDay);
}

// A zone that no certificate covers is asked for every instant, as before.
void a_rule_zone_has_no_stretch() {
    scenario = "rule zone";
    const SessionCalendar cal = calendar("24x7", "EST5EDT,M3.2.0,M11.1.0");
    SessionDayMemo memo;
    for (int i = 0; i < 100; ++i) {
        const std::int64_t ms = kFrom + i * kMinute;
        const auto one = interval_stretch(cal, tf("5"), tf("5"), ms, memo);
        CHECK(one && one->from_ms == ms && one->through_ms == ms && one->length_ms == 0);
    }
    CHECK(memo.interval_resolutions() == 100);
}

struct Listener final : pineforge::NativeStrategyHost {
    long long bars = 0;
    void on_native_bar(const pineforge::Bar&, const pineforge::NativeDecisionContext&) override {
        ++bars;
    }
};

pineforge::NativeRunSpec spec_of(const char* session, const char* input, const char* chart) {
    pineforge::NativeRunSpec spec;
    spec.identity = {"interval-stretch", 1};
    spec.input_tf = input;
    spec.script_tf = chart;
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "stock";
    spec.currency = "USD";
    spec.timezone = "UTC";
    spec.session = session;
    spec.initial_capital = 100000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = pineforge::NativeFeeKind::CashPerExecution;
    spec.fee_value = 0.0;
    return spec;
}

struct Run {
    const char* session;
    const char* length;
    int bars;
    std::uint64_t questions;
    std::uint64_t past_the_clock;
};

void a_run_asks_once_a_stretch() {
    const Run runs[] = {
        // Around the clock a day is one stretch: 10,000 minutes touch 7 days, 40,000 touch 28.
        // The run's clock holds the stretch of its input and that of its script bar. The first
        // bar asks for both. The last one of a day looks at the next day, which are two more, and
        // comes back for its own; the next bar goes on again. The script's stretch before the
        // last is kept, so coming and going costs one question each: 2 + 6 * 4 and 2 + 27 * 4.
        {"24x7", "1", 10'000, 7, 26},
        {"24x7", "30S", 20'000, 7, 26},
        {"24x7", "1", 40'000, 28, 110},
        {"24x7", "30S", 80'000, 28, 110},
        // Ten days from 09:30 to 16:00. The last bar of each stands alone: a break follows it,
        // and it asks for its input and its script bar too: 2 + 9 * 4 + 10 * 2.
        {"0930-1600", "1", 3'900, 20, 58},
        {"0930-1600", "30S", 7'800, 20, 58},
        {"0930-1600", "60", 70, 20, 58},
    };
    for (const Run& run : runs) {
        const SessionCalendar cal = calendar(run.session, "UTC");
        const Timeframe length = tf(run.length);
        scenario = std::string("a run, '") + run.session + "' " + run.length;
        std::vector<pineforge::Bar> bars;
        auto at = interval_containing(cal, length, kFrom + 9 * kHour + 30 * kMinute);
        std::int64_t open = std::string(run.session) == "24x7" ? kFrom : at ? at->open_ms : kFrom;
        while (static_cast<int>(bars.size()) < run.bars) {
            bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, open});
            at = interval_containing(cal, length, open);
            CHECK(at && at->next_input_open_ms > open);
            if (!at || at->next_input_open_ms <= open) return;
            open = at->next_input_open_ms;
        }
        Listener host;
        CHECK(host.configure_native(spec_of(run.session, run.length, run.length)).status
              == pineforge::NativeSetupStatus::Applied);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(host.last_error().empty());
        CHECK(host.bars == run.bars);
        const auto questions = pineforge::NativeExecutionConsumerProbe::interval_resolutions(host);
        const auto past = pineforge::NativeExecutionConsumerProbe::past_the_clock(host);
        std::printf("%-30s %6d bars %4llu questions, %4llu past the clock\n", scenario.c_str(),
                    run.bars, static_cast<unsigned long long>(questions),
                    static_cast<unsigned long long>(past));
        CHECK(questions == run.questions);
        CHECK(past == run.past_the_clock);
    }
}

// A run joins its chart from inputs of a minute and then from inputs of half a minute. A week whose
// Monday is off opens on Tuesday, and the exchange can stamp its days in the break ahead of their
// opening. Either way the inputs around such an opening stay in their stretch.
struct Joined {
    const char *name, *session, *chart;
    std::int64_t first;  // the opening of Monday, the 6th of January 2025
    bool monday_off;     // the 13th
    bool stamped;        // daily bars of the exchange, an hour ahead of the opening
    int bars;            // of the chart, up to Friday, the 24th
};

void a_moved_opening_asks_no_oftener() {
    constexpr std::int64_t morning = kFrom + 5 * kDay + 9 * kHour + 30 * kMinute;
    constexpr std::int64_t evening = kFrom + 4 * kDay + 18 * kHour;
    constexpr std::int64_t until = kFrom + 23 * kDay + 17 * kHour;
    const Joined runs[] = {{"weeks of whole days", "0930-1600:23456", "1W", morning, false, false, 3},
                           {"a week that opens on Tuesday", "0930-1600:23456", "1W", morning, true, false, 3},
                           {"days as the hours have them", "1800-1700:23456", "1D", evening, false, false, 15},
                           {"days stamped in the break", "1800-1700:23456", "1D", evening, false, true, 15}};
    for (const Joined& run : runs) {
        scenario = run.name;
        std::uint64_t questions[2]{}, past[2]{};
        for (const bool halves : {false, true}) {
            const char* const input = halves ? "30S" : "1";
            const SessionCalendar cal = calendar(run.session, "UTC");
            std::vector<pineforge::Bar> bars, days;
            for (std::int64_t open = run.first; open < until;) {
                if (!run.monday_off || open / kDay != kFrom / kDay + 12)
                    bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, open});
                if (run.stamped && open % kDay == 18 * kHour)
                    days.push_back({100.0, 101.0, 99.0, 100.0, 1.0, open - kHour});
                const auto at = interval_containing(cal, tf(input), open);
                CHECK(at && at->next_input_open_ms > open);
                if (!at || at->next_input_open_ms <= open) return;
                open = at->next_input_open_ms;
            }
            auto spec = spec_of(run.session, input, run.chart);
            if (run.monday_off) spec.session_holidays = {20250113};
            Listener host;
            CHECK(host.configure_native(spec).status == pineforge::NativeSetupStatus::Applied);
            CHECK(days.empty() || host.set_native_security_feed("D", days.data(), static_cast<int>(days.size())));
            host.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(host.last_error().empty());
            CHECK(host.bars == run.bars);
            questions[halves] = pineforge::NativeExecutionConsumerProbe::interval_resolutions(host);
            past[halves] = pineforge::NativeExecutionConsumerProbe::past_the_clock(host);
            std::printf("%-30s %6zu inputs %4llu questions, %4llu past the clock\n", scenario.c_str(),
                        bars.size(), static_cast<unsigned long long>(questions[halves]),
                        static_cast<unsigned long long>(past[halves]));
        }
        CHECK(questions[0] == questions[1]);
        CHECK(past[0] == past[1]);
    }
}

}  // namespace

int main() {
    a_stretch_in_numbers();
    a_rule_zone_has_no_stretch();
    a_run_asks_once_a_stretch();
    a_moved_opening_asks_no_oftener();
    // As in a run, the zone stays set between the questions.
    const pineforge::tz_util::ZoneRestoreScope as_in_a_run;
    every_bar_of_a_year();
    nights_beside_a_day();
    if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
