#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/bar_of_date.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A run opens the exchange's daily file once, finds out how it stamps its bars, and lends it to whoever asks which bar
// holds a date (src/bar_of_date.hpp). Here a script asks for the 24th and the 25th of a month. The 24th is a Wednesday
// off that trades up to noon, and nobody has told the run of it. So the exchange has one bar for both dates, or the
// file has lost one of the two. Where a stamp doesn't say which it is, the prices do. Days that another place's
// midnight cuts have no bar for a date. The hours, the dates and the prices are made up: the rows of an hour count from
// 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char zone[] = "America/New_York";  // five hours behind UTC in all of January
constexpr char hours[] = "1800-1700:23456";
constexpr Stamp hour = 3'600'000;
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);  // the 1st is a Monday
constexpr int first_day = 8, day_off = 24, last_day = 31;
constexpr Stamp at(int day, int clock) { return ((before_january + day) * 24 + clock + 5) * hour; }
constexpr bool weekday(int day) { return day % 7 >= 1 && day % 7 <= 5; }

struct Day {
    int date;
    std::vector<Bar> rows;
};
const std::vector<Day>& market() {
    static const auto days = [] {
        std::vector<Day> made;
        double number = 0;
        for (int day = first_day; day <= last_day; ++day) {
            if (!weekday(day)) continue;
            made.push_back({day, {}});
            const int until = day == day_off ? 36 : 41;
            for (int clock = 18; clock < until; ++clock) {
                ++number;
                made.back().rows.push_back({number, number, number, number, 1.0 + clock % 5, at(day - 1, clock)});
            }
        }
        return made;
    }();
    return days;
}
std::vector<Bar> rows_of_the_run() {
    std::vector<Bar> rows;
    for (const auto& day : market()) rows.insert(rows.end(), day.rows.begin(), day.rows.end());
    return rows;
}

enum class Stamps { openings, dates, dates_by_utc, closes, closes_in_front };
enum class Holds { both, first_alone, second_alone };  // the bar of the 24th and the 25th

// The daily bars. Of the two dates it has one bar, at the opening of the 24th or, with `at_second`, of the 25th.
std::vector<Bar> file(Stamps stamps, Holds holds, bool at_second = false) {
    std::vector<Bar> bars;
    const auto& days = market();
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto& day = days[i];
        std::vector<Bar> rows = day.rows;
        if (day.date == day_off) continue;
        auto opens = rows.front().timestamp;
        if (day.date == day_off + 1) {
            const auto& off = days[i - 1].rows;
            if (holds == Holds::both) rows.insert(rows.begin(), off.begin(), off.end());
            if (holds == Holds::first_alone) rows = off;
            if (!at_second) opens = off.front().timestamp;
        }
        const auto stamp = stamps == Stamps::openings ? opens
            : stamps == Stamps::dates ? at(day.date, 0)
            : stamps == Stamps::dates_by_utc ? (before_january + day.date) * 24 * hour
            : stamps == Stamps::closes ? at(day.date, 17)
            : bars.empty() ? at(first_day - 3, 17) : at(days[i - (days[i - 1].date == day_off ? 2 : 1)].date, 17);
        Bar bar = rows.front();
        for (const auto& row : rows) bar.volume += row.volume;
        bar.volume -= rows.front().volume;
        bar.high = bar.close = rows.back().close;
        bar.timestamp = stamp;
        bars.push_back(bar);
    }
    return bars;
}
// The same rows from noon to noon.
std::vector<Bar> file_cut_at_noon() {
    std::vector<Bar> bars;
    for (const auto& row : rows_of_the_run()) {
        const auto from = at(0, 12) + (row.timestamp - at(0, 12)) / (24 * hour) * 24 * hour;
        if (bars.empty() || bars.back().timestamp != from) {
            bars.push_back(row);
            bars.back().timestamp = from;
            continue;
        }
        bars.back().high = bars.back().close = row.close;
        bars.back().volume += row.volume;
    }
    return bars;
}

using Answer = std::optional<internal::BarOfDate>;

class Script final : public source::PineStrategyHost {
public:
    std::vector<Answer> answers;  // for the 23rd up to the 26th, on the last bar

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }

private:
    void on_source_bar(const Bar&) override {
        answers.clear();
        for (int day = day_off - 1; day <= day_off + 2; ++day) {
            const auto date = before_january + day;
            const auto made = [&] {
                const internal::TradingCalendarScope usual(nullptr, nullptr, nullptr);
                return std::pair(internal::trading_day_of(date, zone, hours).value(),
                                 internal::trading_day_before(date, zone, hours).value().closes);
            }();
            answers.push_back(internal::bar_of_date(made.first, made.second, true, zone, hours));
        }
    }
};

std::string text(const Answer& answer) {
    return !answer ? "none" : std::to_string(answer->bar) + (answer->opens_here ? " opens" : "");
}
bool check(const std::string& name, const std::vector<Bar>& rows, const char* chart, const std::vector<Bar>& days,
           const std::vector<const char*>& right) {
    Script script;
    const bool taken = days.empty()
        || script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), chart, chart);
    if (!taken || !script.last_error().empty() || script.answers.size() != right.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected answers for " << right.size() << " dates, got "
                  << script.answers.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < right.size(); ++i) {
        if (text(script.answers[i]) == right[i]) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "], the " << day_off - 1 + static_cast<int>(i) << "th: expected " << right[i]
                  << ", got " << text(script.answers[i]) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const auto rows = rows_of_the_run();
    using S = Stamps;
    using H = Holds;
    // Twelve weekdays from the 8th on: the 23rd is bar 11, the bar of the two dates 12, and the 26th 13.
    bool ok = check("stamped with their dates", rows, "60", file(S::dates, H::both), {"11", "12", "12", "13"});
    ok &= check("stamped with their dates by UTC", rows, "60", file(S::dates_by_utc, H::both),
                {"11", "12", "12", "13"});
    ok &= check("stamped where they end", rows, "60", file(S::closes, H::both), {"11", "12", "12", "13"});
    ok &= check("stamped at the close in front", rows, "60", file(S::closes_in_front, H::both),
                {"11", "12", "12", "13"});
    ok &= check("stamped where they open, one bar for both", rows, "60", file(S::openings, H::both),
                {"11 opens", "12 opens", "12", "13 opens"});
    ok &= check("stamped where they open, the bar of the 25th is lost", rows, "60",
                file(S::openings, H::first_alone), {"11 opens", "12 opens", "none", "13 opens"});
    ok &= check("stamped where they open, the bar of the 24th is lost", rows, "60",
                file(S::openings, H::second_alone, true), {"11 opens", "none", "12 opens", "13 opens"});
    ok &= check("stamped at the opening of the 25th, and it holds both", rows, "60",
                file(S::openings, H::both, true), {"11 opens", "12", "12 opens", "13 opens"});
    ok &= check("cut at noon", rows, "60", file_cut_at_noon(), {"none", "none", "none", "none"});
    ok &= check("no file", rows, "60", {}, {"none", "none", "none", "none"});
    const auto days = file(S::dates, H::both), at_openings = file(S::openings, H::both);
    ok &= check("a chart of such days", days, "1D", {}, {"11", "12", "12", "13"});
    // The dates are asked first, whichever of the two files has them.
    ok &= check("a chart of days with their dates, and the exchange's at their openings", days, "1D", at_openings,
                {"11", "12", "12", "13"});
    return ok ? 0 : 1;
}
