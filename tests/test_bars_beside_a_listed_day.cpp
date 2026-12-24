#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// time with a bar offset reads the symbol's hours where the run holds no bar: ahead of
// its last one, and in a live run for each bar after those it began with but the two last.
// A day that the run lists as off has no bar there, and a short day only those of its own
// hours. With a night apart from its day the market of these rows trades the night in front of
// the day off, and none on the evening of the day off. The run's bars show that, and so does the
// list of all trading days. A run that is told of the day by its date alone goes by the usual
// hours until such a bar comes: the next date opens on the evening right before it, as recorded on
// TradingView for a market without that night. The dates, hours and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, half_hour = 30 * minute;

// Dates of July 2031 as day numbers. The 14th is a Monday.
constexpr Stamp on(int day) { return native_calendar::native_civil_days(2031, 7, day); }
constexpr Stamp at(int day, int hhmm) { return (on(day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute; }

// From Monday to Friday, times in UTC. The special day is Friday, the 18th.
struct Row {
    const char* name;
    const char* hours;
    int opens, closes;  // in minutes from midnight of the trading date
    int friday_closes;  // the same for the special day; 0 where it has no bars
    const char* friday_hours;  // its own hours; empty where it is listed as off
    Stamp last, next;   // the bars beside the hours that do not trade
    int night_opens = 0, night_closes = 0;  // from midnight of the trading date before
    Stamp week = 0;                         // where the week of `next` opens, for the rows that ask
    Stamp unseen = 0;  // the bar behind `last`, and its week, as long as no bar shows that this night trades
};

const std::vector<Row> rows{
    {"a day off", "0930-1600", 570, 960, 0, "", at(17, 1530), at(21, 930)},
    {"a day off that begins in the evening", "1700-1600", -420, 960, 0, "", at(17, 1530), at(20, 1700)},
    {"a short day", "0930-1600", 570, 960, 780, "0930-1300", at(18, 1230), at(21, 930)},
    // With a night apart. Commit 75761b9a had the first and the last of these as they are here. In the second it
    // named the day off itself, at 08:45 on the 18th, and back in a live run its evening, at 04:30 on the 19th.
    // The week opens with that night as well. Where no bar shows the night, the first one's expectation is
    // corrected: 15:00 on the 17th -> 15:00 on the 18th, because the recording has the evening of the day off.
    {"a day off behind its night", "1500-0500,0845-1345", 525, 825, 0, "", at(17, 1315), at(17, 1500), 900, 1740,
     at(17, 1500), at(18, 1500)},
    {"the evening of a day off", "1500-0500,0845-1345", 525, 825, 0, "", at(18, 430), at(21, 845), 900, 1740},
    {"a day off that trades", "1500-0500,0845-1345", 525, 825, 825, "", at(18, 1315), at(18, 1500), 900, 1740},
};

// The exchange's own daily bars can go on where the run's bars end. Each has the time of its date at midnight.
enum Way { AllBars, UpToTheLast, DailyBarsGoOn, Live };
constexpr const char* way_names[]{"all bars at once", "the run ends before the closed hours",
                                  "the run ends there and the exchange's daily bars go on", "live"};

class Reader final : public source::PineStrategyHost {
public:
    Stamp ahead = 0, back = 0, week = 0;

    explicit Reader(const Row& row) : row_(row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp == row_.last) {
            ahead = pine_time_offset(bar.timestamp, -1, "", "", "", 0, false);
            week = pine_time_offset(bar.timestamp, -1, "W", "", "", 0, false);
        }
        // Asked one bar later: a live run knows the bar right before the one at work.
        if (before_ == row_.next) back = pine_time_offset(bar.timestamp, 2, "", "", "", 0, false);
        before_ = bar.timestamp;
    }

    const Row& row_;
    Stamp before_ = 0;
};

// Half hours from Tuesday to the next Monday, as the market trades them.
std::vector<Bar> bars_of(const Row& row, SessionDates& days) {
    std::vector<Bar> bars;
    const auto trade = [&](int day, int opens, int closes) {
        for (auto time = (on(day) * 1440 + opens) * minute; time < (on(day) * 1440 + closes) * minute;
             time += half_hour) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, time});
        }
    };
    int before = 14;
    for (const int day : {15, 16, 17, 18, 21}) {
        const int closes = day == 18 ? row.friday_closes : row.closes;
        if (!closes) continue;
        const auto first = bars.size();
        trade(before, row.night_opens, row.night_closes);
        trade(day, row.opens, closes);
        days.emplace_back(bars[first].timestamp, (on(day) * 1440 + closes) * minute);
        before = day;
    }
    return bars;
}

bool check(const Row& row, Way way, bool one_by_one) {
    SessionDates days;
    auto bars = bars_of(row, days);
    const bool ends_there = way == UpToTheLast || way == DailyBarsGoOn;
    if (ends_there)
        while (bars.back().timestamp > row.last) bars.pop_back();

    Reader host(row);
    bool ok = one_by_one ? host.set_symbol_calendar(days)
        : *row.friday_hours ? host.add_session_correction(20310718, row.friday_hours)
                            : host.add_session_holiday(20310718);
    if (way == DailyBarsGoOn) {
        std::vector<Bar> daily;
        for (const int day : {15, 16, 17, 18, 21, 22})
            if (day != 18 || row.friday_closes) daily.push_back({100, 100, 100, 100, 1, at(day, 0)});
        ok = ok && host.set_native_security_feed("1D", daily.data(), static_cast<int>(daily.size()));
    }
    if (way == Live) {
        // Tuesday's bars begin the run.
        std::size_t next = 0;
        while (bars[next].timestamp < at(15, 1600)) ++next;
        ok = ok && host.stream_begin(bars.data(), static_cast<int>(next), "30", "30");
        for (; ok && next < bars.size(); ++next) {
            // Behind a date that only the list leaves out the time has to say that nothing is missing.
            if (one_by_one) ok = host.stream_advance_time(bars[next].timestamp);
            ok = ok && host.stream_push_bar(bars[next]);
        }
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
        ok = ok && !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << row.name << " [" << row.hours << "; " << way_names[way]
                         << (one_by_one ? "; all trading days listed" : "; told by its date") << "]: ";
    };
    if (!ok || !host.last_error().empty() || !host.ahead) {
        say("NOT COMPARED") << "expected a run without an error that reaches the bar of " << row.last << ", got '"
                            << host.last_error() << "'\n";
        return false;
    }
    const bool unseen = row.unseen && way != AllBars && !one_by_one;
    const Stamp next = unseen ? row.unseen : row.next, week = unseen ? row.unseen : row.week;
    if (host.ahead != next) {
        say("FAIL") << "the bar behind expected " << next << ", got " << host.ahead << '\n';
        ok = false;
    }
    // The exchange's daily bars say by their own stamps where their weeks open.
    if (week && way != DailyBarsGoOn && host.week != week) {
        say("FAIL") << "the week of the bar behind expected to open at " << week << ", got " << host.week << '\n';
        ok = false;
    }
    if (!ends_there && host.back != row.last) {
        say("FAIL") << "the bar before expected " << row.last << ", got " << host.back << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const auto way : {AllBars, UpToTheLast, DailyBarsGoOn, Live})
            for (const bool one_by_one : {false, true}) ok &= check(row, way, one_by_one);
    return ok ? 0 : 1;
}
