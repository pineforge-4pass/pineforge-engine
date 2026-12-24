#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// time("3D", timeframe_bars_back = 1) goes three trading days back from the bar's own one, and the answer is the
// counted period of three days that holds the day it comes to: its opening, or for time_close() the close of its last
// day. That is the period before, but for the days around New Year. The count begins anew with each year, so the last
// period of a year can be shorter, and then a step can go past it. As recorded on TradingView on the days of a share
// from November 2025 to February 2026: 2025 ends with a period of one day, and on Friday, 2 January, one step back
// names the period of 26 December. test_counted_days_on_a_chart_of_weeks has the same for weeks. On a chart within the
// day a step goes from period to period. Every weekday trades but the days off that the run lists. The prices are made
// up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int opens = 570, closes = 960;  // 09:30 and 16:00, in minutes
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int year_of(Stamp date) { return native_calendar::native_civil_date(date).year; }

// Those of the recorded share.
constexpr Stamp off[]{on(2025, 1, 1), on(2025, 1, 9), on(2025, 1, 20), on(2025, 2, 17), on(2025, 4, 18),
    on(2025, 5, 26), on(2025, 6, 19), on(2025, 7, 4), on(2025, 9, 1), on(2025, 11, 27), on(2025, 12, 25),
    on(2026, 1, 1), on(2026, 1, 19), on(2026, 2, 16)};
constexpr Stamp first_date = on(2025, 11, 10), last_date = on(2026, 2, 10);

bool trades(Stamp date) {
    return weekday(date) < 5 && std::find(std::begin(off), std::end(off), date) == std::end(off);
}
// The day that lies so many trading days on.
Stamp from(Stamp date, int steps) {
    for (const int one = steps < 0 ? -1 : 1; steps; steps -= one)
        do date += one;
        while (!trades(date));
    return date;
}
// The first day of the period of `days` that holds `date`, counted from the year's first one, and the one behind it.
std::pair<Stamp, Stamp> period(Stamp date, int days) {
    auto first = from(on(year_of(date), 1, 1) - 1, 1);
    while (true) {
        auto next = first;
        for (int day = 0; day < days && year_of(next) == year_of(date); ++day) next = from(next, 1);
        if (date < next) return {first, next};
        first = next;
    }
}
// The one that so many steps from `date` come to.
std::pair<Stamp, Stamp> stepped(Stamp date, int days, int steps, bool by_days) {
    if (by_days) return period(from(date, steps * days), days);
    auto held = period(date, days);
    for (; steps > 0; --steps) held = period(held.second, days);
    for (; steps < 0; ++steps) held = period(from(held.first, -1), days);
    return held;
}

struct Call {
    int days, bars_back, steps;
    bool close;
};
std::vector<Call> calls() {
    std::vector<Call> all;
    for (const int days : {2, 3, 4, 7}) {
        for (const int steps : {-20, -3, -2, -1, 0, 1, 2, 3, 20})
            for (const bool close : {false, true}) all.push_back({days, 0, steps, close});
        all.push_back({days, 1, 1, false});
    }
    return all;
}
std::string name_of(const Call& call) {
    return std::string(call.close ? "time_close(\"" : "time(\"") + std::to_string(call.days) + "D\", bars_back = "
        + std::to_string(call.bars_back) + ", timeframe_bars_back = " + std::to_string(call.steps) + ')';
}

struct Reader final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> reads;

    Reader() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        for (const auto date : off) {
            const auto day = native_calendar::native_civil_date(date);
            (void)add_session_holiday(static_cast<int>(day.year * 10000 + day.month * 100 + day.day));
        }
    }
    void on_source_bar(const Bar& bar) override {
        std::vector<Stamp> row;
        for (const auto& call : calls())
            row.push_back(pine_time_offset(bar.timestamp, call.bars_back, std::to_string(call.days) + 'D', "", "",
                                           call.steps, call.close));
        reads.push_back(std::move(row));
    }
};

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = ms / minute, of_day = minutes % 1440;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
        + std::to_string(of_day / 60) + ':' + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
}

// A chart of days or of 240 minutes, which has two bars a day.
bool check(bool daily, bool live) {
    const char* const timeframe = daily ? "1D" : "240";
    std::vector<Bar> rows;
    std::vector<Stamp> dates;
    for (auto date = first_date; date < last_date; ++date) {
        if (!trades(date)) continue;
        for (const int minutes : {opens, opens + 240}) {
            rows.push_back({100, 100, 100, 100, 1, at(date, minutes)});
            dates.push_back(date);
            if (daily) break;
        }
    }
    const std::string name = std::string("[a chart of ") + timeframe + (live ? ", live] " : "] ");
    Reader reader;
    if (live) {
        const int known = static_cast<int>(rows.size()) / 4;
        bool taken = reader.stream_begin(rows.data(), known, timeframe, timeframe);
        for (auto i = static_cast<std::size_t>(known); taken && i < rows.size(); ++i)
            taken = reader.stream_push_bar(rows[i]);
        if (taken) (void)reader.stream_end(false);
    } else {
        reader.run(rows.data(), static_cast<int>(rows.size()), timeframe, timeframe);
    }
    // A live run can still wait for the end of its last bar.
    if (!reader.last_error().empty() || reader.reads.size() > rows.size()
        || reader.reads.size() + (live ? 1 : 0) < rows.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    const auto asked = calls();
    int wrong = 0;
    for (std::size_t bar = 0; bar < reader.reads.size(); ++bar) {
        for (std::size_t i = 0; i < asked.size(); ++i) {
            const auto& call = asked[i];
            auto want = na<Stamp>();
            if (bar >= static_cast<std::size_t>(call.bars_back)) {
                const auto day = dates[bar - static_cast<std::size_t>(call.bars_back)];
                const auto [first, next] = stepped(day, call.days, -call.steps, daily);
                // On a chart shorter than a day a period closes where the next one opens.
                want = !call.close ? at(first, opens) : daily ? at(from(next, -1), closes) : at(next, opens);
            }
            const auto got = reader.reads[bar][i];
            if (got == want) continue;
            if (++wrong <= 12)
                std::cerr << "FAIL " << name << when(rows[bar].timestamp) << ", " << name_of(call) << ": expected "
                          << when(want) << ", got " << when(got) << '\n';
        }
    }
    if (wrong > 12) std::cerr << "FAIL " << name << wrong << " answers in all\n";
    return wrong == 0;
}

// What the recording shows on Friday, 2 January 2026, for "3D" and "4D": one and two steps back; and one step ahead on
// Monday, 29 December.
bool rule_is_the_recorded_one() {
    const auto step = [](Stamp date, int days, int steps) { return stepped(date, days, steps, true).first; };
    const auto friday = on(2026, 1, 2), monday = on(2025, 12, 29);
    if (step(friday, 3, -1) == on(2025, 12, 26) && step(friday, 3, -2) == on(2025, 12, 22)
        && step(friday, 4, -1) == on(2025, 12, 23) && step(friday, 4, -2) == on(2025, 12, 17)
        && step(monday, 3, 1) == friday && step(monday, 4, 1) == friday) return true;
    std::cerr << "FAIL the rule of this test isn't the recorded one\n";
    return false;
}
}  // namespace

int main() {
    bool ok = rule_is_the_recorded_one();
    for (const bool daily : {true, false})
        for (const bool live : {false, true}) ok = check(daily, live) && ok;
    return ok ? 0 : 1;
}
