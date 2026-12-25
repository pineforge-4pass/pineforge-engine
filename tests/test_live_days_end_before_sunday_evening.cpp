#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// "In a live run a chart's bar ends when the time that the run has been told reaches the end of its trading", and
// "a confirmed bar tells the time of its own end" (docs/pages/native-engine.md, "The end of a chart's bar in a live
// run"). So a chart bar of two or three days is calculated with the last row of its last day, also where that day is
// a Friday. Hours that a comma splits, such as 1900-0745,0830-1320, are open on Friday's evening and on Sunday's, and
// both count for Monday. A market trades on one of the two, and its rows show on which one. No bar waits for the
// other. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

// The 4th of February is a Monday and the 25th weekday of the year. From 1 January on the days are counted, so with
// it a bar of two days begins, and one of three. The history holds a weekend. In the live part a bar of two days ends
// with Friday, 15 February, and one of three days with Friday, 22 February.
constexpr Stamp first = on(2, 4), live_from = on(2, 13), last = on(3, 1);

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday;                            // the evening of Monday's night, else Friday's
};
constexpr Market markets[]{{"1900-0745,0830-1320", 1140, 1905, 510, 800, true},
                           {"1900-0745U0830-1320", 1140, 1905, 510, 800, true},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825, false}};

class Script final : public source::PineStrategyHost {
public:
    std::vector<double> rows;  // how many of them each bar of the chart holds

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    void on_source_bar(const Bar& bar) override { rows.push_back(bar.volume); }
};

// A time as the month, the date and the clock, such as 2-15/1300.
std::string when(Stamp time) {
    const auto date = native_calendar::native_civil_date(time / (1440 * minute));
    const auto of_day = time / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

bool check(const Market& market, int days) {
    std::vector<Bar> rows;           // of half an hour, each with the volume 1
    std::vector<std::size_t> ended;  // how many bars of the chart have ended with each of them
    std::size_t known = 0, bars = 0;
    int dates = 0;
    const auto part = [&](Stamp date, int from, int to) {
        for (int at = from; at < to; at += 30) {
            rows.push_back({100, 100, 100, 100, 1, (date * 1440 + at) * minute});
            ended.push_back(bars);
        }
    };
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 5) continue;
        if (date == live_from) known = rows.size();
        part(weekday(date) > 1 || market.sunday ? date - 1 : date - 3, market.evening, market.night_end);
        part(date, market.opens, market.closes);
        if (++dates % days == 0) ended.back() = ++bars;
    }
    const auto whole = static_cast<double>(rows.size()) / dates * days;

    const auto chart = std::to_string(days) + 'D';
    const auto name = std::string(market.hours) + ", chart " + chart;
    Script script(market);
    bool taken = script.stream_begin(rows.data(), static_cast<int>(known), "30", chart);
    for (auto row = known; taken; ++row) {
        if (script.rows.size() != ended[row - 1]) {
            std::cerr << "FAIL " << name << ", behind the row of " << when(rows[row - 1].timestamp) << ": expected "
                      << ended[row - 1] << " bars of the chart, got " << script.rows.size() << '\n';
            return false;
        }
        if (row == rows.size()) break;
        taken = script.stream_push_bar(rows[row]);
    }
    if (!taken || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected every row taken, got '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t bar = 0; bar < script.rows.size(); ++bar) {
        if (script.rows[bar] == whole) continue;
        std::cerr << "FAIL " << name << ", bar " << bar << ": expected " << whole << " rows in it, got "
                  << script.rows[bar] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const int days : {2, 3}) ok &= check(market, days);
    return ok ? 0 : 1;
}
