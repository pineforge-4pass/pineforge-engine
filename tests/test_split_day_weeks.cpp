// Weeks and months over hours that have a day part and a night or evening part:
// which bars each of them holds, with which bar it comes and which interval is
// told with it, by the way the hours are written.
//
// Where the expected values come from:
//   - every interval: include/pineforge/native_calendar.hpp, "D/W/M intervals
//     include all its cycles.";
//   - the bars where the day part is written first and the night behind it: the
//     same header, "A window over midnight ends on its trading date, wherever it
//     stands in its entry". They are those of the hours with the night first.
//     expectation corrected: a week from Monday's day part to the end of Friday's
//     night, as in version 1.16.0, and a month so -> from the night in front of the
//     first day part to the last day part, because of that sentence;
//   - the bars where the night or the evening part is written first: the same
//     header, "Split by a comma and without a mask, the evening before each
//     trading date is in the session too: Friday's and Sunday's both belong to
//     Monday." Version 1.16.0 makes a day of its own of Friday's evening.
// A row names its source again where it has another one.
//
// The bars are numbered from 0. Bar n opens at 1000 + n, closes half a point
// higher and has the volume 1, so the open, the close and the volume of a week
// tell which bars it holds. The time a week or a month carries is not read here.

#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t kMinute = 60000;

// Days count from 1 January 2025, a Wednesday, which is 1. So 32 is 1 February,
// 0 is 31 December and -1 is 30 December. All times are UTC.
constexpr std::int64_t at(int day, int hour, int minute = 0) {
    return 1735689600000LL + ((day - 1) * 1440LL + hour * 60 + minute) * kMinute;
}

// A part of the hours in minutes from midnight of the trading date. Below 0 is
// the evening before, over 1440 the next morning.
struct Part {
    int from;
    int until;
};

struct Period {
    int first;                   // the number of its first bar
    int last;                    // and of its last one
    std::int64_t comes;          // the time of the bar with which it comes
    std::int64_t opens;          // its interval
    std::int64_t next_opens;
    std::int64_t trades_until;
    bool late = false;           // whether only the next one's first bar shows that it is over
};

struct PeriodSeries {
    const char* timeframe;
    std::vector<Period> periods;
};

enum class Input {
    Quarters,         // bars of a quarter of an hour
    QuartersStream,   // the same in a stream; the first week is the warmup
    QuartersToOwn,    // the same; the bars of the run itself are the series
    Days,             // bars of a day, at the opening of its first part
};

struct Row {
    const char* name;
    const char* hours;
    std::vector<Part> parts;
    int first_day;               // the first trading date
    int bars;                    // how many bars the run is given
    std::vector<PeriodSeries> series;
    Input input = Input::Quarters;
    const char* type = "futures";
    std::vector<int> closed{};   // trading dates without a bar
};

struct Handed {
    Bar bar;
    native_calendar::NativeInterval interval;
    std::int64_t comes;
    bool late;
};

struct Program final : NativeStrategyHost {
    bool own = false;
    std::vector<std::vector<Handed>> series;

    void on_native_bar(const Bar& bar, const NativeDecisionContext& now) override {
        if (own) series[0].push_back({bar, now.script_interval, 0, false});
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& now) override {
        series[now.subscription].push_back({bar, now.interval, now.delivered_at_ms,
                                            now.completion == NativeCompletionKind::LazyComplete});
    }
};

int failures = 0;

void check(bool held, const Row& row, const PeriodSeries& series, std::size_t number, const char* what) {
    if (held) return;
    ++failures;
    std::printf("FAIL: %s: a series of %s, number %zu: %s\n", row.name, series.timeframe, number, what);
}

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    const auto count = static_cast<std::size_t>(row.bars);
    for (int day = row.first_day; bars.size() < count; ++day) {
        const int weekday = (day + 1) % 7;   // 0 is Monday
        if (weekday > 4 || std::count(row.closed.begin(), row.closed.end(), day)) continue;
        for (const Part& part : row.parts) {
            // The evening before a Monday is Friday's.
            const int date = part.from < 0 && weekday == 0 ? day - 2 : day;
            for (int minute = part.from; minute < part.until && bars.size() < count; minute += 15) {
                const double open = 1000.0 + static_cast<double>(bars.size());
                bars.push_back(Bar{open, open + 1, open - 1, open + 0.5, 1, at(date, 0, minute)});
                if (row.input == Input::Days) break;
            }
            if (row.input == Input::Days) break;
        }
    }
    return bars;
}

NativeRunSpec spec_of(const Row& row) {
    NativeRunSpec spec;
    spec.identity = {"split-day-weeks", 1};
    spec.input_tf = row.input == Input::Days ? "D" : "15";
    spec.script_tf = row.input == Input::QuartersToOwn ? row.series[0].timeframe : spec.input_tf;
    spec.tickerid = "TEST:SPLIT";
    spec.type = row.type;
    spec.timezone = "UTC";
    spec.session = row.hours;
    spec.initial_capital = 100000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    if (row.input == Input::QuartersToOwn) return spec;
    for (const PeriodSeries& series : row.series) {
        NativeTimeframeSubscription subscription;
        subscription.tf = series.timeframe;
        spec.subscriptions.push_back(subscription);
    }
    return spec;
}

void play(const Row& row) {
    const std::vector<Bar> bars = bars_of(row);
    const NativeRunSpec spec = spec_of(row);
    Program program;
    program.own = row.input == Input::QuartersToOwn;
    program.series.resize(row.series.size());
    if (program.configure_native(spec).status != NativeSetupStatus::Applied) {
        ++failures;
        std::printf("FAIL: %s: not configured\n", row.name);
        return;
    }
    bool ran = true;
    if (row.input == Input::QuartersStream) {
        const auto known = static_cast<std::size_t>(row.series[0].periods[0].last) + 1;
        ran = program.stream_begin(bars.data(), static_cast<int>(known), spec.input_tf, spec.script_tf);
        for (std::size_t i = known; ran && i < bars.size(); ++i) ran = program.stream_push_bar(bars[i]);
        ran = ran && program.stream_end(false);
    } else {
        program.run(bars.data(), static_cast<int>(bars.size()));
    }
    if (!ran || program.native_state().kind != NativeLifecycleKind::Completed) {
        ++failures;
        std::printf("FAIL: %s: the run stopped: %s\n", row.name, program.last_error().c_str());
    }
    const auto calendar = native_calendar::parse_session(row.hours, "UTC");
    for (std::size_t s = 0; s < row.series.size(); ++s) {
        const PeriodSeries& series = row.series[s];
        const std::vector<Handed>& got = program.series[s];
        // The number the calendar gives a week or a month changes with it.
        const auto timeframe = native_calendar::parse_timeframe(series.timeframe);
        const auto number_of = [&](int bar) {
            return native_calendar::period_key(*calendar, *timeframe, bars[static_cast<std::size_t>(bar)].timestamp);
        };
        for (std::size_t i = 0; i < series.periods.size(); ++i) {
            const Period& want = series.periods[i];
            const auto own_number = number_of(want.first);
            check(own_number && own_number == number_of(want.last) && own_number != number_of(want.last + 1),
                  row, series, i + 1, "the calendar's number of it");
        }
        if (got.size() != series.periods.size()) {
            ++failures;
            std::printf("FAIL: %s: a series of %s: %zu handed out, expected %zu\n", row.name,
                        series.timeframe, got.size(), series.periods.size());
        }
        for (std::size_t i = 0; i < std::min(got.size(), series.periods.size()); ++i) {
            const Period& want = series.periods[i];
            const Handed& have = got[i];
            check(have.bar.open == 1000 + want.first, row, series, i + 1, "its first bar");
            check(have.bar.close == 1000.5 + want.last, row, series, i + 1, "its last bar");
            check(have.bar.volume == want.last - want.first + 1, row, series, i + 1, "how many bars it holds");
            check(have.interval.open_ms == want.opens, row, series, i + 1, "where its interval opens");
            check(have.interval.next_period_open_ms == want.next_opens, row, series, i + 1,
                  "where the next one opens");
            check(have.interval.last_traded_close_ms == want.trades_until, row, series, i + 1,
                  "until when it trades");
            if (program.own) continue;
            check(have.comes == want.comes && have.late == want.late, row, series, i + 1, "with which bar it comes");
        }
    }
}

// An aggregator without a run around it finds the end of a period itself.
void feed_alone(const Row& row, const PeriodSeries& series) {
    const std::vector<Bar> bars = bars_of(row);
    TimeframeAggregator aggregator(series.timeframe, "15", "UTC", row.hours);
    std::size_t number = 0;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        std::optional<std::int64_t> next;
        if (i + 1 < bars.size()) next = bars[i + 1].timestamp;
        const AggregatedBar out = aggregator.feed(bars[i], next);
        if (!out.is_complete || ++number > series.periods.size()) continue;
        const Period& want = series.periods[number - 1];
        check(out.bar.open == 1000 + want.first && out.bar.close == 1000.5 + want.last
                  && bars[i].timestamp == want.comes,
              row, series, number, "from an aggregator alone");
    }
    if (number == series.periods.size()) return;
    ++failures;
    std::printf("FAIL: %s: a series of %s from an aggregator alone: %zu handed out, expected %zu\n",
                row.name, series.timeframe, number, series.periods.size());
}

}  // namespace

int main() {
    const std::vector<Part> day_night{{525, 825}, {900, 1740}};                       // 8:45 to 13:45, 15:00 to 5:00
    const std::vector<Part> night_day{{-540, 300}, {525, 825}};
    const std::vector<Part> two_parts_night{{540, 690}, {810, 900}, {1260, 1590}};    // 9:00 to 11:30, 13:30 to 15:00, 21:00 to 2:30
    const std::vector<Part> night_two_parts{{-180, 150}, {540, 690}, {810, 900}};
    const std::vector<Part> day_evening{{540, 900}, {1140, 1380}};                    // 9:00 to 15:00, 19:00 to 23:00
    const std::vector<Part> evening_day{{-300, -60}, {540, 900}};

    // Four weeks and a Monday, 6 January to 3 February, from that first Monday's day
    // part on. So its week and its two weeks open on Sunday's evening, as in 1.16.0:
    // "opens on Friday's evening only if that has a bar, else on Sunday's"
    // (docs/pages/native-engine.md, "Session strings"). The groups of two weeks are
    // those of 1.16.0: 30 December and 13 January begin one.
    const std::vector<PeriodSeries> four_weeks{
        {"W", {{0, 323, at(10, 13, 30), at(5, 15), at(10, 15), at(10, 13, 45)},
               {324, 703, at(17, 13, 30), at(10, 15), at(17, 15), at(17, 13, 45)},
               {704, 1083, at(24, 13, 30), at(17, 15), at(24, 15), at(24, 13, 45)},
               {1084, 1463, at(31, 13, 30), at(24, 15), at(31, 15), at(31, 13, 45)}}},
        {"M", {{0, 1463, at(31, 13, 30), at(0, 15), at(31, 15), at(31, 13, 45)}}},
        {"2W", {{0, 323, at(10, 13, 30), at(-2, 15), at(10, 15), at(10, 13, 45)},
                {324, 1083, at(24, 13, 30), at(10, 15), at(24, 15), at(24, 13, 45)}}}};

    // Two weeks and a Monday, 20 January to 3 February, from the day part on as well.
    const std::vector<PeriodSeries> day_first{
        {"W", {{0, 323, at(24, 13, 30), at(19, 15), at(24, 15), at(24, 13, 45)},
               {324, 703, at(31, 13, 30), at(24, 15), at(31, 15), at(31, 13, 45)}}},
        {"M", {{0, 703, at(31, 13, 30), at(0, 15), at(31, 15), at(31, 13, 45)}}}};
    // Where the days are named, Sunday's evening is shut, and that week opens on Friday's.
    auto named_days = day_first;
    named_days[0].periods[0].opens = at(17, 15);

    // Two weeks and a Monday from bars of a day, each stamped where its night opens.
    const std::vector<PeriodSeries> from_days{
        {"W", {{0, 4, at(23, 15), at(17, 15), at(24, 15), at(24, 13, 45)},
               {5, 9, at(30, 15), at(24, 15), at(31, 15), at(31, 13, 45)}}},
        {"M", {{0, 9, at(30, 15), at(0, 15), at(31, 15), at(31, 13, 45)}}}};

    const std::vector<Row> rows{
        {"the day part first, four weeks", "0845-1345,1500-0500", day_night, 6, 1540, four_weeks},
        {"the same bars, the night part written first", "1500-0500,0845-1345", day_night, 6, 1540, four_weeks},
        // The second week has Friday's night and no Friday by day. Of such "a hole over its last slot" tells "the
        // next period's first input bar" (docs/pages/native-engine.md, "Delivery"). No bar of the evening before
        // the missing Monday, so the third week opens on Sunday's.
        {"begins on a Wednesday, a Friday and the Monday behind it are missing",
         "0845-1345,1500-0500", day_night, 8, 1236,
         {{"W", {{0, 171, at(10, 13, 30), at(5, 15), at(10, 15), at(10, 13, 45)},
                 {172, 531, at(21, 8, 45), at(10, 15), at(17, 15), at(17, 13, 45), true},
                 {532, 779, at(24, 13, 30), at(19, 15), at(24, 15), at(24, 13, 45)},
                 {780, 1159, at(31, 13, 30), at(24, 15), at(31, 15), at(31, 13, 45)}}},
          {"M", {{0, 1159, at(31, 13, 30), at(0, 15), at(31, 15), at(31, 13, 45)}}}},
         Input::Quarters, "futures", {17, 20}},

        {"the day part first", "0845-1345,1500-0500", day_night, 20, 836, day_first},
        {"the day part first, days behind the text", "0845-1345,1500-0500:23456", day_night, 20, 836, named_days},
        {"the day part first, a contract for difference", "0845-1345,1500-0500", day_night, 20, 836,
         day_first, Input::Quarters, "cfd"},
        // 1.16.0 stops this stream at the weekend: the same weeks as from a batch.
        {"the day part first, a stream", "0845-1345,1500-0500", day_night, 20, 836, day_first,
         Input::QuartersStream},
        // Friday's night opens on a named day and rolls to Monday: "a masked
        // nominal date rolls to the next allowed trading date".
        {"the night part first, days behind the text", "1500-0500,0845-1345:23456", night_day, 20, 836,
         {{"W", {{0, 379, at(24, 13, 30), at(17, 15), at(24, 15), at(24, 13, 45)},
                 {380, 759, at(31, 13, 30), at(24, 15), at(31, 15), at(31, 13, 45)}}},
          {"M", {{0, 759, at(31, 13, 30), at(0, 15), at(31, 15), at(31, 13, 45)}}}}},
        {"three parts, the night last", "0900-1130,1330-1500,2100-0230", two_parts_night, 20, 418,
         {{"W", {{0, 167, at(24, 14, 45), at(19, 21), at(24, 21), at(24, 15)},
                 {168, 357, at(31, 14, 45), at(24, 21), at(31, 21), at(31, 15)}}},
          {"M", {{0, 357, at(31, 14, 45), at(0, 21), at(31, 21), at(31, 15)}}}}},
        {"three parts, the night first", "2100-0230,0900-1130,1330-1500", night_two_parts, 20, 418,
         {{"W", {{0, 189, at(24, 14, 45), at(17, 21), at(24, 21), at(24, 15)},
                 {190, 379, at(31, 14, 45), at(24, 21), at(31, 21), at(31, 15)}}},
          {"M", {{0, 379, at(31, 14, 45), at(0, 21), at(31, 21), at(31, 15)}}}}},
        {"an evening part that ends before midnight, last", "0900-1500,1900-2300", day_evening, 20, 440,
         {{"W", {{0, 199, at(24, 22, 45), at(20, 9), at(27, 9), at(24, 23)},
                 {200, 399, at(31, 22, 45), at(27, 9), at(34, 9), at(31, 23)}}},
          {"M", {{0, 399, at(31, 22, 45), at(1, 9), at(32, 9), at(31, 23)}}}}},
        {"an evening part that ends before midnight, first", "1900-2300,0900-1500", evening_day, 20, 440,
         {{"W", {{0, 199, at(24, 14, 45), at(17, 19), at(24, 19), at(24, 15)},
                 {200, 399, at(31, 14, 45), at(24, 19), at(31, 19), at(31, 15)}}},
          {"M", {{0, 399, at(31, 14, 45), at(0, 19), at(31, 19), at(31, 15)}}}}},

        {"the day part first, the bars of the run are weeks", "0845-1345,1500-0500", day_night, 20, 836,
         {day_first[0]}, Input::QuartersToOwn},
        {"the day part first, the bars of the run are months", "0845-1345,1500-0500", day_night, 20, 836,
         {day_first[1]}, Input::QuartersToOwn},
        {"the day part first, from bars of a day", "0845-1345,1500-0500", night_day, 20, 11, from_days, Input::Days},
        {"the night part first, from bars of a day", "1500-0500,0845-1345", night_day, 20, 11, from_days, Input::Days},
    };
    for (const Row& row : rows) play(row);
    for (const Row* row : {&rows[0], &rows[1]})
        for (const PeriodSeries& series : row->series) feed_alone(*row, series);

    // The days stand once, "after the windows" (the same header). 1.16.0 refuses
    // them behind each part as well.
    Row refused = rows[3];
    refused.hours = "0845-1345:23456,1500-0500:23456";
    Program program;
    if (program.configure_native(spec_of(refused)).status == NativeSetupStatus::Applied) {
        ++failures;
        std::printf("FAIL: days behind each part are taken\n");
    }

    std::printf("weeks and months of a split day: %zu rows, %d failures\n", rows.size() + 1, failures);
    return failures == 0 ? 0 : 1;
}
