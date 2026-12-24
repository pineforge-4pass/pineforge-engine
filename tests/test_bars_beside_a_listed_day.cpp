#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// time with a bar offset reads the symbol's hours where the run holds no bar: ahead of
// its last one, and in a live run for each bar after those it began with but the two last.
// A day that the run lists as off has no bar there, and a short day only those of its own
// hours. The dates, hours and prices are made up.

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
    int friday_closes;  // the same for the special day; 0 where it is off
    const char* friday_hours;
    Stamp last, next;   // the bars beside the hours that do not trade
};

const std::vector<Row> rows{
    {"a day off", "0930-1600", 570, 960, 0, "", at(17, 1530), at(21, 930)},
    {"a day off that begins in the evening", "1700-1600", -420, 960, 0, "", at(17, 1530), at(20, 1700)},
    {"a short day", "0930-1600", 570, 960, 780, "0930-1300", at(18, 1230), at(21, 930)},
};

enum Way { AllBars, UpToTheLast, Live };
constexpr const char* way_names[]{"all bars at once", "the run ends before the closed hours", "live"};

class Reader final : public source::PineStrategyHost {
public:
    Stamp ahead = 0, back = 0;

    explicit Reader(const Row& row) : row_(row) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp == row_.last) ahead = pine_time_offset(bar.timestamp, -1, "", "", "", 0, false);
        // Asked one bar later: a live run knows the bar right before the one at work.
        if (before_ == row_.next) back = pine_time_offset(bar.timestamp, 2, "", "", "", 0, false);
        before_ = bar.timestamp;
    }

    const Row& row_;
    Stamp before_ = 0;
};

// Half hours from Tuesday to the next Monday, as the market trades them.
std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    for (const int day : {15, 16, 17, 18, 21}) {
        const int closes = day == 18 ? row.friday_closes : row.closes;
        if (!closes) continue;
        for (auto time = (on(day) * 1440 + row.opens) * minute; time < (on(day) * 1440 + closes) * minute;
             time += half_hour) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, time});
        }
    }
    return bars;
}

bool check(const Row& row, Way way) {
    auto bars = bars_of(row);
    if (way == UpToTheLast)
        while (bars.back().timestamp > row.last) bars.pop_back();

    Reader host(row);
    bool ok = row.friday_closes ? host.add_session_correction(20310718, row.friday_hours)
                                : host.add_session_holiday(20310718);
    if (way == Live) {
        // Tuesday's bars begin the run.
        std::size_t next = 0;
        while (bars[next].timestamp < at(15, 1600)) ++next;
        ok = ok && host.stream_begin(bars.data(), static_cast<int>(next), "30", "30");
        for (; ok && next < bars.size(); ++next) ok = host.stream_push_bar(bars[next]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
        ok = ok && !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << row.name << " [" << row.hours << "; " << way_names[way] << "]: ";
    };
    if (!ok || !host.last_error().empty() || !host.ahead) {
        say("NOT COMPARED") << "expected a run without an error that reaches the bar of " << row.last << ", got '"
                            << host.last_error() << "'\n";
        return false;
    }
    if (host.ahead != row.next) {
        say("FAIL") << "the bar behind expected " << row.next << ", got " << host.ahead << '\n';
        ok = false;
    }
    if (way != UpToTheLast && host.back != row.last) {
        say("FAIL") << "the bar before expected " << row.last << ", got " << host.back << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const auto way : {AllBars, UpToTheLast, Live}) ok &= check(row, way);
    return ok ? 0 : 1;
}
