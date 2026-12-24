#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The last chart bar of a live run on trades. Quiet time makes no bar, but the run is
// told how late it is. A chart bar whose trading is over by then, by the hours and by the
// days that the run lists, is calculated at once, whether or not its last inputs had a
// trade. If the run is told no such time, its end does that. A chart bar that can still
// trade stays open. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// January 2001 in UTC: the 8th is a Monday.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// A trade, or without a price only the time that the run is told.
struct Event {
    Stamp time;
    double price = 0;
};

struct Row {
    const char* name;
    const char *hours, *input, *chart;
    std::vector<std::pair<Stamp, Stamp>> history;  // the first and the last bar of each day
    std::vector<Event> live;
    std::size_t before;  // the chart bars ahead of the last one that got a price
    bool over;           // whether that one is calculated, too, and what it holds
    Bar last{};
    std::vector<int> off{};             // listed days off
    std::pair<int, const char*> own{};  // a date that is listed with hours of its own
    bool finished_bars = false;         // each live price is a bar of its own, not a trade
    bool quiet_bars = false;            // quiet time makes bars, as only a program can ask for
    bool at_end = false;                // no time told says that it is over, so the end does it
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Bar> reads;

    explicit Script(const Row& row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
        for (const int date : row.off) add_session_holiday(date);
        if (row.own.second) add_session_correction(row.own.first, row.own.second);
    }

private:
    void on_source_bar(const Bar& bar) override { reads.push_back(bar); }
};

class Program final : public NativeStrategyHost {
public:
    std::vector<Bar> reads;

    explicit Program(const Row& row) {
        NativeRunSpec spec;
        spec.identity = {"live-end-after-quiet-time", 1};
        spec.input_tf = row.input;
        spec.script_tf = row.chart;
        spec.tickerid = "TEST:QUIET";
        spec.timezone = "UTC";
        spec.session = row.hours;
        for (const int date : row.off) spec.session_holidays.push_back(date);
        if (row.own.second) spec.session_corrections.emplace_back(row.own.first, row.own.second);
        spec.initial_capital = 10000;
        spec.point_value = 1;
        spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        spec.fee_value = 0;
        spec.quiet_interval_bars = row.quiet_bars;
        (void)configure_native(spec);
    }

private:
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        // The bar itself carries the time of its first input with a trade.
        reads.push_back(bar);
        reads.back().timestamp = context.script_bar_open_ms;
    }
};

// Whether the run took everything that comes before its end.
template <class Run>
bool play(Run& run, const Row& row) {
    const Stamp step = std::string(row.input) == "D" ? 1440 * minute : 30 * minute;
    std::vector<Bar> bars;
    for (const auto& [first, last] : row.history)
        for (auto time = first; time <= last; time += step) bars.push_back({100, 103, 98, 101, 10, time});
    if (!run.stream_begin(bars.data(), static_cast<int>(bars.size()), row.input, row.chart)) return false;
    std::uint64_t number = 0;
    for (const auto& [time, price] : row.live)
        if (!(row.finished_bars ? run.stream_push_bar({price, price, price, price, 1, time})
              : price > 0 ? run.stream_push_tick({time, ++number, price, 1}) : run.stream_advance_time(time)))
            return false;
    return true;
}

std::string text(const Bar& bar) {
    std::string out;
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += std::to_string(value) + ' ';
    return out + "at " + std::to_string(bar.timestamp);
}

template <class Run>
bool check(const char* kind, const Row& row, bool partial) {
    Run run(row);
    const bool played = play(run, row);
    const auto before = run.reads.size();
    const bool ended = played && run.stream_end(partial);
    const auto reads = run.reads;
    const std::string error = run.last_error();
    // The run ends once. Said again, it is refused and calculates nothing.
    const bool once = ended && !run.stream_end(partial) && run.reads.size() == reads.size();
    // expectation corrected: the last bar at the end -> with the time told, because "a chart's bar ends
    // when the time that the run has been told reaches the end of its trading"
    // (docs/pages/native-engine.md, "The end of a chart's bar in a live run").
    const auto whole = row.before + (row.over ? 1 : 0), ahead = row.at_end ? row.before : whole;
    if (once && before == ahead && reads.size() == whole
        && (!row.over || text(reads.back()) == text(row.last))) return true;
    std::cerr << "FAIL " << row.name << ", a " << kind << " ended with " << partial << ": expected " << ahead
              << " bars before the end and " << whole << " behind it, the last one "
              << (row.over ? text(row.last) : "as it is") << "; got " << before << " and " << reads.size() << ", "
              << (reads.empty() ? "none" : text(reads.back())) << (ended && !once ? ", ended twice" : "")
              << ", '" << error << "'\n";
    return false;
}

constexpr char by_day[] = "0930-1600", from_evening[] = "1800-1700", evening_and_day[] = "1800-0200,0930-1600";

// Monday whole, and Tuesday until 11:00.
const std::vector<std::pair<Stamp, Stamp>> morning{{at(8, 930), at(8, 1530)}, {at(9, 930), at(9, 1030)}};
const std::vector<std::pair<Stamp, Stamp>> night{{at(7, 1800), at(8, 1630)}, {at(8, 1800), at(9, 1030)}};
// Monday's evening is the one of Friday.
const std::vector<std::pair<Stamp, Stamp>> split{{at(5, 1800), at(6, 130)}, {at(8, 930), at(8, 1530)},
                                                 {at(8, 1800), at(9, 130)}, {at(9, 930), at(9, 1030)}};

// Tuesday's last trade before a quiet hour comes at 15:10.
std::vector<Event> tuesday(const std::vector<Event>& then) {
    std::vector<Event> all{{at(9, 1105), 110}, {at(9, 1240), 90}, {at(9, 1420), 95}, {at(9, 1510), 105}};
    all.insert(all.end(), then.begin(), then.end());
    return all;
}

const std::vector<Row> rows{
    {"a day", by_day, "30", "D", morning, tuesday({{at(9, 1530)}, {at(9, 1600)}}),
     1, true, {100, 110, 90, 105, 34, at(9, 930)}},
    {"the last four hours", by_day, "30", "240", morning, tuesday({{at(9, 1530)}, {at(9, 1600)}}),
     3, true, {95, 105, 95, 105, 2, at(9, 1330)}},
    {"a day from the evening on", from_evening, "30", "D", night, tuesday({{at(9, 1600)}, {at(9, 1700)}}),
     1, true, {100, 110, 90, 105, 344, at(8, 1800)}},
    {"the last four hours, trading through the night", from_evening, "30", "240", night,
     tuesday({{at(9, 1600)}, {at(9, 1700)}}), 11, true, {95, 105, 95, 105, 2, at(9, 1400)}},
    {"a day without a live trade", by_day, "30", "D", {{at(8, 930), at(8, 1530)}, {at(9, 930), at(9, 1430)}},
     {{at(9, 1530)}, {at(9, 1600)}}, 1, true, {100, 103, 98, 101, 110, at(9, 930)}},
    {"a listed short day", by_day, "30", "D", morning,
     {{at(9, 1105), 110}, {at(9, 1140), 90}, {at(9, 1230)}, {at(9, 1300)}},
     1, true, {100, 110, 90, 90, 32, at(9, 930)}, {}, {20010109, "0930-1300"}},
    {"a week that ends with days off", by_day, "30", "W", morning, tuesday({{at(9, 1530)}, {at(9, 1600)}}),
     0, true, {100, 110, 90, 105, 164, at(8, 930)}, {20010110, 20010111, 20010112}},
    // Without a comma the evening is part of the day off. docs/pages/timeframes.md:
    // "Trading on any other date that is off belongs to the next trading date".
    {"a week that ends with days off and their evenings", from_evening, "30", "W", night,
     tuesday({{at(9, 1645), 101}, {at(9, 1700)}}), 0, true, {100, 110, 90, 101, 805, at(7, 1800)},
     {20010110, 20010111, 20010112}},
    {"a day that is its own input", by_day, "D", "D", {{at(8, 930), at(8, 930)}},
     tuesday({{at(9, 1530)}, {at(9, 1600)}}), 1, true, {110, 110, 90, 105, 4, at(9, 930)}},
    {"a trade at the close, and its time", by_day, "30", "D", morning,
     tuesday({{at(9, 1540), 104}, {at(9, 1600), 107}, {at(9, 1600)}}), 1, true, {100, 110, 90, 107, 36, at(9, 930)}},
    // The header at stream_end: "A trailing script bar whose session has closed by the
    // calendar is completed, as a batch run completes it at its end".
    {"a trade at the close", by_day, "30", "240", morning, tuesday({{at(9, 1540), 104}, {at(9, 1600), 107}}),
     3, true, {95, 107, 95, 107, 4, at(9, 1330)}, {}, {}, false, false, true},
    {"finished bars until the close of a listed short day", by_day, "30", "D", morning,
     {{at(9, 1100), 100}, {at(9, 1130), 100}, {at(9, 1200), 100}, {at(9, 1230), 100}},
     1, true, {100, 103, 98, 100, 34, at(9, 930)}, {}, {20010109, "0930-1300"}, true},

    {"a trade in the last minute", by_day, "30", "D", morning, tuesday({{at(9, 1559), 106}, {at(9, 1600)}}),
     1, true, {100, 110, 90, 106, 35, at(9, 930)}},
    {"a trade after the close", by_day, "30", "D", morning,
     tuesday({{at(9, 1559), 106}, {at(9, 1600)}, {at(9, 1610), 120}}), 1, true, {100, 110, 90, 106, 35, at(9, 930)}},
    {"a day that isn't over", by_day, "30", "D", morning, tuesday({{at(9, 1530)}}), 1, false},
    // An evening that a comma splits from a day off can still trade, but not in this week.
    // expectation corrected: the week stays open -> it is over with Tuesday's close, because "Hours with
    // a night open on the evening before their date" and "Trading on any other date that is off belongs
    // to the next trading date" (docs/pages/timeframes.md, "Holidays and dates with hours of their own"):
    // the next date that trades is Monday's.
    {"a week before days off, up to an evening", evening_and_day, "30", "W", split,
     tuesday({{at(9, 1545), 101}, {at(9, 1600)}}), 0, true, {100, 110, 90, 101, 485, at(5, 1800)},
     {20010110, 20010111, 20010112}},
    {"a feed that merely stops", by_day, "30", "D", morning, tuesday({}), 1, false},
    {"a day that is its own input and isn't over", by_day, "D", "D", {{at(8, 930), at(8, 930)}},
     tuesday({{at(9, 1530)}}), 1, false},
    {"a feed that merely stops, a chart of half hours", by_day, "30", "30", morning, tuesday({}), 19, false},
    {"the next day's first trade, days around the clock", "24x7", "D", "D", {{at(8, 0), at(8, 0)}},
     {{at(9, 1105), 110}, {at(10, 5), 90}}, 2, false},
    {"a trade at the close, a chart of half hours", by_day, "30", "30", morning,
     tuesday({{at(9, 1559), 106}, {at(9, 1600), 107}}), 21, false},
    {"finished bars until 15:00", by_day, "30", "D", morning,
     {{at(9, 1100), 100}, {at(9, 1130), 100}, {at(9, 1200), 100}, {at(9, 1230), 100},
      {at(9, 1300), 100}, {at(9, 1330), 100}, {at(9, 1400), 100}, {at(9, 1430), 100}},
     1, false, {}, {}, {}, true},
    // docs/pages/native-engine.md: "The bar is flat at the last price, with zero volume." The one
    // at 13:30 opens the four hours at 90.
    {"the last four hours, quiet time makes bars", by_day, "30", "240", morning,
     tuesday({{at(9, 1530)}, {at(9, 1600)}}), 3, true, {90, 105, 90, 105, 2, at(9, 1330)}, {}, {}, false, true},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const bool partial : {false, true}) {
            // An open bar is calculated where the caller asks for it.
            if (partial && !row.over) continue;
            if (!row.quiet_bars) ok &= check<Script>("script", row, partial);
            ok &= check<Program>("program", row, partial);
        }
    return ok ? 0 : 1;
}
