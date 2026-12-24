#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// On a chart of weeks time("3D", timeframe_bars_back = 1) names no week. As recorded on TradingView on the weeks of a
// share over 54 years, a step goes three trading days from the bar's own one, and the answer is the counted period of
// three days that holds the day it comes to: its opening, or for time_close() the close of its last day. The count
// begins anew with each year. These are the weeks around Monday, 1 January 1973, in which that chart counts each
// weekday. 1972 ends with a period of two days, and one step back from that Monday leaves it out: it names the period
// of 25 December. From period to period it would be the one of the 28th. A step of one day goes from trading day to
// trading day as well: time("1D", timeframe_bars_back = 1) is recorded as the Friday in front of the week's Monday,
// not as the opening of the week before. The prices and the day off are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int opens = 570, closes = 960;  // 09:30 and 16:00, in minutes
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

constexpr Stamp first_week = on(1972, 12, 4), last_week = on(1973, 1, 29), new_year = on(1973, 1, 1);
constexpr Stamp none = -1, monday_off = on(1973, 1, 15);

struct Calendar {
    Stamp off;  // a day off that the run lists, or `none`

    bool trades(Stamp date) const { return weekday(date) < 5 && date != off; }
    // The day that lies so many trading days on.
    Stamp from(Stamp date, int steps) const {
        for (const int one = steps < 0 ? -1 : 1; steps; steps -= one)
            do date += one;
            while (!trades(date));
        return date;
    }
    // The first and the last day of the period of `days` that holds `date`, counted from the year's first one.
    std::pair<Stamp, Stamp> period(Stamp date, int days) const {
        const auto year = [](Stamp day) { return native_calendar::native_civil_date(day).year; };
        auto first = from(on(year(date), 1, 1) - 1, 1);
        while (true) {
            auto last = first;
            for (int day = 1; day < days && year(from(last, 1)) == year(date); ++day) last = from(last, 1);
            if (date <= last) return {first, last};
            first = from(last, 1);
        }
    }
};

struct Call {
    int days, bars_back, steps;
    bool close;
};
std::vector<Call> calls() {
    std::vector<Call> all;
    for (const int days : {1, 2, 3, 4}) {
        for (int steps = -2; steps <= 2; ++steps)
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

enum Way { own, joined, live };
constexpr const char* ways[]{"its own bars", "joined from bars of days", "its own bars, live"};

bool check(const Calendar& calendar, Way way) {
    std::vector<Bar> rows;
    std::vector<Stamp> weeks;  // the first day of each chart bar
    for (auto date = first_week; date < last_week + 7; ++date) {
        if (!calendar.trades(date)) continue;
        const bool begins = weeks.empty() || (weeks.back() + 3) / 7 != (date + 3) / 7;
        if (begins) weeks.push_back(date);
        if (begins || way == joined) rows.push_back({100, 100, 100, 100, 1, at(date, opens)});
    }
    const auto name = std::string("[") + ways[way] + (calendar.off == none ? "]" : ", with a Monday off]");
    Reader reader;
    bool ok = calendar.off == none || reader.add_session_holiday(19730115);
    if (ok && way == live) {
        ok = reader.stream_begin(rows.data(), 5, "1W", "1W");
        for (std::size_t i = 5; ok && i < rows.size(); ++i) ok = reader.stream_push_bar(rows[i]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(rows.data(), static_cast<int>(rows.size()), way == joined ? "1D" : "1W", "1W");
    }
    if (!ok || !reader.last_error().empty() || reader.reads.size() != weeks.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << weeks.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    const auto asked = calls();
    for (std::size_t bar = 0; bar < weeks.size(); ++bar) {
        for (std::size_t i = 0; i < asked.size(); ++i) {
            const auto& call = asked[i];
            auto want = na<Stamp>();
            if (bar >= static_cast<std::size_t>(call.bars_back)) {
                const auto day = weeks[bar - static_cast<std::size_t>(call.bars_back)];
                const auto [first, last] = calendar.period(calendar.from(day, -call.steps * call.days), call.days);
                want = call.close ? at(last, closes) : at(first, opens);
            }
            const auto got = reader.reads[bar][i];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL " << name << " week of " << when(at(weeks[bar], opens)) << ", " << name_of(call)
                      << ": expected " << when(want) << ", got " << when(got) << '\n';
        }
    }
    return ok;
}

// What the recording shows on the bar of 1 January 1973 for "3D": one step back, its close, and two steps back.
bool rule_is_the_recorded_one() {
    const Calendar plain{none};
    const auto one = plain.period(plain.from(new_year, -3), 3), two = plain.period(plain.from(new_year, -6), 3);
    if (one.first == on(1972, 12, 25) && one.second == on(1972, 12, 27) && two.first == on(1972, 12, 20)) return true;
    std::cerr << "FAIL the rule of this test isn't the recorded one\n";
    return false;
}
}  // namespace

int main() {
    bool ok = rule_is_the_recorded_one();
    for (const Way way : {own, joined, live})
        for (const auto off : {none, monday_off}) ok &= check({off}, way);
    return ok ? 0 : 1;
}
