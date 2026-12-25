#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A file of daily bars can stamp them at midnight, hours before their session. The chart's bars then
// show that time, also where the run joins them from hourly rows and the exchange's own daily bars only
// stand beside these. `time("", 1)` is the time that the chart bar before showed, and `time("", -1)`
// the one of the next. A timeframe finer than the chart's steps by its own length and reads the chart
// bar that holds the time it reaches. As recorded on TradingView on daily bars, `time("60", "", 0, -1)`
// is so the bar itself and `time("60", "", 0, 1)` the one before. All of this holds on the last bar and
// in a live run, too. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day_length = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC
constexpr int opens = 570, closes = 960;     // 09:30 and 16:00, in minutes

// Four weeks without the second Monday, which is off and which nobody lists. The data end on a Wednesday.
constexpr bool has_bar(int day) { return day % 7 < 5 && day != 7 && day < 24; }
constexpr Stamp at(int day, int minutes) { return monday + day * day_length + minutes * minute; }
constexpr Stamp date_of(Stamp stamp) { return (stamp - monday) / day_length; }

enum Way {
    joined,     // from hourly rows, with the exchange's daily bars beside them
    own,        // the chart's own bars
    handed_in,  // the chart's own bars beside hourly rows
    live,       // the chart's own bars, those of the last two weeks one after the other
};
constexpr const char* way_names[]{"joined beside the exchange's days", "its own bars", "its own bars beside rows",
                                  "its own bars, live"};

struct Answer {
    Stamp shown;                                        // `time`
    Stamp close, before, before_that, close_before, next;  // time_close and the steps by `bars_back`
    Stamp finer_itself, finer_before;                   // timeframe_bars_back of -1 and 1 with "60"
};

struct Reader final : source::PineStrategyHost {
    std::vector<Answer> reads;

    Reader() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
    }
    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        const auto step = [&](int bars_back, bool close) {
            return pine_time_offset(now, bars_back, "", "", "", 0, close);
        };
        reads.push_back({now, step(0, true), step(1, false), step(2, false), step(1, true), step(-1, false),
                         pine_time_offset(now, 0, "60", "", "", -1, false),
                         pine_time_offset(now, 0, "60", "", "", 1, false)});
    }
};

std::string text(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto day = date_of(ms), minutes = (ms - at(static_cast<int>(day), 0)) / minute;
    return "day " + std::to_string(day) + ' ' + std::to_string(minutes / 60) + ':'
        + (minutes % 60 < 10 ? "0" : "") + std::to_string(minutes % 60);
}

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

bool check(const std::string& chart, int stamp, Way way) {
    const bool weekly = chart == "1W";
    std::vector<Bar> rows, days, bars;
    std::vector<int> dates;  // the first one of each chart bar
    std::size_t known = 0;
    for (int day = 0; day < 24; ++day) {
        if (!has_bar(day)) continue;
        for (int time = opens; time < closes; time += 60) rows.push_back({100, 100, 100, 100, 1, at(day, time)});
        days.push_back({100, 100, 100, 100, 1, at(day, stamp)});
        if (weekly && !dates.empty() && dates.back() / 7 == day / 7) continue;
        // The run joins the last week only if the data reach its end.
        if (weekly && way == joined && day / 7 == 3) continue;
        dates.push_back(day);
        bars.push_back(days.back());
        if (day < 14) known = bars.size();
    }
    const std::string name = "[" + chart + " stamped at " + (stamp ? "the opening" : "midnight") + ", " + way_names[way] + "]";
    Reader reader;
    bool ok = true;
    if (way == joined) ok = reader.set_native_security_feed("D", days.data(), count(days));
    if (way == handed_in) ok = reader.set_chart_bars(bars.data(), count(bars));
    if (ok && way == live) {
        ok = reader.stream_begin(bars.data(), static_cast<int>(known), chart, chart);
        for (auto i = known; ok && i < bars.size(); ++i) ok = reader.stream_push_bar(bars[i]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        const auto& input = way == own ? bars : rows;
        reader.run(input.data(), count(input), way == own ? chart : "60", chart);
    }
    if (!ok || !reader.last_error().empty() || reader.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    const auto same = [&](std::size_t bar, const char* what, Stamp want, Stamp got) {
        if (want == got) return;
        ok = false;
        std::cerr << "FAIL " << name << " bar of day " << dates[bar] << ", " << what << ": expected " << text(want)
                  << ", got " << text(got) << '\n';
    };
    const auto& reads = reader.reads;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& got = reads[i];
        const auto none = na<Stamp>();
        // The exchange's days don't stamp a week that the run joins. It opens on Monday, by the hours.
        same(i, "time", weekly && way == joined ? at(dates[i] / 7 * 7, opens) : bars[i].timestamp, got.shown);
        same(i, "time_close", at(weekly ? dates[i] / 7 * 7 + 4 : dates[i], closes), got.close);
        same(i, "time(\"\", 1)", i ? reads[i - 1].shown : none, got.before);
        // Behind its warmup a live run knows the bar at work and the one before it, and the hours name others.
        const bool kept = way != live || i < known + 2;
        same(i, "time(\"\", 2)", i < 2 ? none : kept ? reads[i - 2].shown : at(dates[i - 2], opens), got.before_that);
        same(i, "time_close(\"\", 1)", i ? reads[i - 1].close : none, got.close_before);
        // Behind the last bar at hand the hours name the next one.
        const bool at_hand = i + 1 < (way == live ? known : bars.size());
        const int due = weekly ? dates[i] / 7 * 7 + 7 : dates[i] + (dates[i] % 7 == 4 ? 3 : 1);
        same(i, "time(\"\", -1)", at_hand ? reads[i + 1].shown : at(due, opens), got.next);
        same(i, "time(\"60\", \"\", 0, -1)", got.shown, got.finer_itself);
        if (i) same(i, "time(\"60\", \"\", 0, 1)", reads[i - 1].shown, got.finer_before);
    }
    return ok;
}

// The exchange's days can also stand on the evening before, end ahead of the data or go on behind them.
// Ahead of the last bar at hand each known day shows its stamp, too, and the others open by the hours. So do
// those in front of the data, also where the list of all days begins with these. A day that opens on that
// evening, ahead of its stamp, shows its opening: its first row comes then. Two such days begin with the stamp
// itself and show that. All steps from two back to two ahead, by both counts at once, whether the run knows no
// list of days, the days off or all. Here a Thursday is off beside the Monday.
struct Hours {
    const char* text;
    int opens, closes;
};
constexpr Hours by_day{"0930-1600:23456", opens, closes}, by_night{"1700-1600:23456", 1020 - 1440, closes};
enum Told { nothing, days_off, all_days };
constexpr const char* told_names[]{"no list", "the days off listed", "all days listed"};
constexpr const char* step_timeframes[]{"", "60", "2D"};

struct Stepper final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> reads;

    explicit Stepper(const Hours& hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }
    void on_source_bar(const Bar& bar) override {
        std::vector<Stamp> row{bar.timestamp};
        for (const char* timeframe : step_timeframes)
            for (const bool close : {false, true})
                for (int back = -2; back <= 2; ++back)
                    for (int longer = -2; longer <= 2; ++longer)
                        row.push_back(pine_time_offset(bar.timestamp, back, timeframe, "", "", longer, close));
        reads.push_back(std::move(row));
    }
};

bool check_all_steps(const Hours& hours, int stamp, int file_ends, Told told) {
    constexpr int before = -14, last_date = 16, ahead = 35;
    std::vector<Bar> rows, file;
    std::vector<int> dates;
    std::vector<std::pair<Stamp, Stamp>> days, listed;
    std::vector<Stamp> shown;
    std::size_t front = 0, bars = 0;  // the days in front of the data, and those with rows
    for (int day = before; day < ahead; ++day) {
        if ((day - before) % 7 > 4 || day == 7 || day == 10) continue;
        dates.push_back(day);
        days.emplace_back(at(day, hours.opens), at(day, hours.closes));
        const bool filed = day >= 0 && day <= file_ends;
        const int begins = day == 3 || day == 9 ? std::max(hours.opens, stamp) : hours.opens;
        shown.push_back(at(day, filed && stamp < hours.opens ? stamp : begins));
        if (filed) file.push_back({100, 100, 100, 100, 1, at(day, stamp)});
        if (day < 0) {
            ++front;
            continue;
        }
        listed.push_back(days.back());
        if (day > last_date) continue;
        ++bars;
        for (int time = begins; time < hours.closes; time += 60)
            rows.push_back({100, 100, 100, 100, 1, at(day, time)});
    }
    const std::string name = std::string("[") + hours.text + ", stamped "
        + (stamp ? "the evening before" : "at midnight") + ", the exchange's days up to " + std::to_string(file_ends)
        + ", " + told_names[told] + "]";
    Stepper reader(hours);
    bool ok = reader.set_native_security_feed("D", file.data(), count(file));
    if (told == days_off) ok = ok && reader.add_session_holiday(20250113) && reader.add_session_holiday(20250116);
    if (told == all_days) ok = ok && reader.set_symbol_calendar(listed);
    if (ok) reader.run(rows.data(), count(rows), "60", "1D");
    if (!ok || !reader.last_error().empty() || reader.reads.size() != bars) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < bars; ++i) {
        const auto& row = reader.reads[i];
        auto got = row.begin();
        const auto same = [&](const std::string& what, Stamp want, Stamp value) {
            if (want == value) return;
            ok = false;
            std::cerr << "FAIL " << name << " bar of day " << dates[front + i] << ", " << what << ": expected "
                      << text(want) << ", got " << text(value) << '\n';
        };
        same("time", shown[front + i], *got++);
        for (const std::string timeframe : step_timeframes)
            for (const bool close : {false, true})
                for (int back = -2; back <= 2; ++back)
                    for (int longer = -2; longer <= 2; ++longer) {
                        const auto place = got - row.begin();
                        const Stamp value = *got++;
                        const int from = static_cast<int>(i) - back;  // the chart's steps: na in front of the first bar
                        auto want = na<Stamp>();
                        if (from >= 0 && !timeframe.empty() && (timeframe == "2D" || !longer)) {
                            // What it was on the bar that the chart's steps reach. Two days, whose count
                            // has tests of its own, give that with steps of theirs, too.
                            if (from >= static_cast<int>(bars)) continue;
                            const auto& then = reader.reads[static_cast<std::size_t>(from)];
                            want = then[static_cast<std::size_t>(place - 5 * back)];
                        } else if (from >= 0) {
                            const auto start = front + static_cast<std::size_t>(from);
                            auto day = static_cast<std::ptrdiff_t>(start) - longer;
                            if (!timeframe.empty()) {
                                const Stamp reached = shown[start] - longer * 60 * minute;
                                day = std::upper_bound(shown.begin(), shown.end(), reached) - shown.begin() - 1;
                            }
                            const auto k = static_cast<std::size_t>(day);
                            want = close ? days[k].second : shown[k];
                        }
                        same(std::string(close ? "time_close(\"" : "time(\"") + timeframe + "\", "
                                 + std::to_string(back) + ", " + std::to_string(longer) + ')', want, value);
                    }
    }
    return ok;
}

// Where a Friday is off, the week behind it opens on that Friday's evening as long as no bar shows Thursday's night,
// and a step ahead of the data says so. Hours go on from there by their own length and stay in that week. Days are
// counted, and the answer is the one that they come to.
struct WeekStepper final : source::PineStrategyHost {
    std::vector<Stamp> last;

    WeekStepper() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-0100,0900-1500");
    }
    void on_source_bar(const Bar& bar) override {
        const auto step = [&](const char* timeframe, int longer, bool close) {
            return pine_time_offset(bar.timestamp, -1, timeframe, "", "", longer, close);
        };
        last = {step("", 0, false), step("", 0, true), step("60", -2, false), step("D", -2, false),
                step("D", -2, true)};
    }
};

bool check_week_behind_a_friday_off() {
    std::vector<Bar> rows;
    for (const int day : {0, 1, 2, 3, 4, 7, 8, 9, 10}) {
        const int evening = day - (day % 7 ? 1 : 3);  // Friday's night is Monday's
        for (int time = 17 * 60; time < 25 * 60; time += 60) rows.push_back({100, 100, 100, 100, 1, at(evening, time)});
        for (int time = 9 * 60; time < 15 * 60; time += 60) rows.push_back({100, 100, 100, 100, 1, at(day, time)});
    }
    std::vector<Bar> weeks;
    for (const int monday_of : {0, 7, 14}) weeks.push_back({100, 100, 100, 100, 1, at(monday_of, 0)});
    WeekStepper reader;
    bool ok = reader.set_native_security_feed("W", weeks.data(), count(weeks)) && reader.add_session_holiday(20250117);
    if (ok) reader.run(rows.data(), count(rows), "60", "1W");
    if (!ok || !reader.last_error().empty() || reader.last.empty()) {
        std::cerr << "NOT COMPARED [the week behind a Friday off]: '" << reader.last_error() << "'\n";
        return false;
    }
    // expectation corrected: Thursday's evening -> Friday's, because no bar shows the night in front of the day off
    // (docs/pages/timeframes.md, "on the evening right before its own date"), as recorded on TradingView.
    const Stamp opened = at(11, 17 * 60), closed = at(18, 15 * 60);
    // expectation corrected: two steps of "D" stay in the week -> they name its Wednesday, because days are counted on
    // a chart of weeks as on any other (docs/pages/timeframes.md), as recorded on TradingView.
    const Stamp third_opened = at(15, 17 * 60), third_closed = at(16, 15 * 60);
    const std::vector<Stamp> want{opened, closed, opened, third_opened, third_closed};
    constexpr const char* names[]{"time(\"\", -1)", "time_close(\"\", -1)", "time(\"60\", -1, -2)",
                                  "time(\"D\", -1, -2)", "time_close(\"D\", -1, -2)"};
    for (std::size_t i = 0; i < want.size(); ++i) {
        if (reader.last[i] == want[i]) continue;
        ok = false;
        std::cerr << "FAIL [the week behind a Friday off] " << names[i] << ": expected " << text(want[i]) << ", got "
                  << text(reader.last[i]) << '\n';
    }
    return ok;
}

// A list of all trading days can open a day later than the hours do. The bar that the run joins for it counts from
// the hours all the same, and the run says so. A step to that day names the opening that the list has, also a step
// by a shorter timeframe.
struct DayStep {
    int bars_back;
    const char* timeframe;
    int longer;
    int days;  // so many days on from the bar's own one
};
constexpr DayStep day_steps[]{{-1, "", 0, 1}, {-2, "", 0, 2}, {0, "D", -1, 1}, {0, "D", -2, 2},
                              {0, "D", 1, -1}, {0, "D", 2, -2}, {0, "60", 1, -1}};

struct DayStepper final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> reads;

    explicit DayStepper(const Hours& hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }
    void on_source_bar(const Bar& bar) override {
        std::vector<Stamp> row;
        for (const auto& step : day_steps)
            for (const bool close : {false, true})
                row.push_back(pine_time_offset(bar.timestamp, step.bars_back, step.timeframe, "", "",
                                               step.longer, close));
        reads.push_back(std::move(row));
    }
};

bool check_day_that_a_list_opens_late(const Hours& hours) {
    constexpr int late_day = 9;  // a Wednesday, an hour and a half later than the hours
    std::vector<Bar> rows;
    std::vector<int> dates;
    std::vector<std::pair<Stamp, Stamp>> days;
    for (int day = 0; day < 19; ++day) {
        if (day % 7 > 4) continue;
        const int begins = hours.opens + (day == late_day ? 90 : 0);
        dates.push_back(day);
        days.emplace_back(at(day, begins), at(day, hours.closes));
        for (int time = begins; time < hours.closes; time += 30) rows.push_back({100, 100, 100, 100, 1, at(day, time)});
    }
    const std::string name = std::string("[") + hours.text + ", a day that the list opens late]";
    DayStepper reader(hours);
    const bool taken = reader.set_symbol_calendar(days);
    if (taken) reader.run(rows.data(), count(rows), "30", "1D");
    if (!taken || !reader.last_error().empty() || reader.reads.size() != days.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << days.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < days.size(); ++i) {
        auto value = reader.reads[i].begin();
        for (const auto& step : day_steps)
            for (const bool close : {false, true}) {
                const Stamp got = *value++;
                const auto to = static_cast<std::ptrdiff_t>(i) + step.days;
                if (to < 0 || to >= static_cast<std::ptrdiff_t>(days.size())) continue;
                const auto& day = days[static_cast<std::size_t>(to)];
                const Stamp want = close ? day.second : day.first;
                if (got == want) continue;
                ok = false;
                std::cerr << "FAIL " << name << " bar of day " << dates[i] << ", " << (close ? "time_close" : "time")
                          << "(\"" << step.timeframe << "\", " << step.bars_back << ", " << step.longer
                          << "): expected " << text(want) << ", got " << text(got) << '\n';
            }
    }
    return ok;
}

// On a chart within the day such a step reads the last chart bar that opens by its instant. An hour that the
// data lack is none, unless the run lists a day off: then it has its place by the hours. One that lacks only
// its first row opens at its hour all the same. Behind the data the hours say which bar that is, also where a
// step ends exactly at an opening.
constexpr int five_minute_steps[]{-13, -12, -2, -1, 1, 2, 12, 13};
struct Behind {
    int bars, five_minutes;
    Stamp opens;
};
constexpr Behind behind_the_data[]{{-1, -12, at(3, 600)}, {-2, 12, at(3, 540)}, {-1, 12, at(2, 840)}};

struct HourStepper final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> reads;
    std::vector<Stamp> behind;

    HourStepper() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500");
    }
    void on_source_bar(const Bar& bar) override {
        std::vector<Stamp> row{bar.timestamp};
        for (const int back : five_minute_steps)
            for (const bool close : {false, true})
                row.push_back(pine_time_offset(bar.timestamp, 0, "5", "", "", back, close));
        reads.push_back(std::move(row));
        behind.clear();
        for (const auto& step : behind_the_data)
            for (const bool close : {false, true})
                behind.push_back(pine_time_offset(bar.timestamp, step.bars, "5", "", "", step.five_minutes, close));
    }
};

bool check_missing_hour(const char* input, int step, bool told) {
    std::vector<Bar> rows;
    std::vector<Stamp> bars;
    for (int day = 0; day < 3; ++day)
        for (int hour = 9; hour < 15; ++hour) {
            const bool missing = day == 1 && hour == 11;
            if (told || !missing) bars.push_back(at(day, hour * 60));
            const int first = day == 1 && hour == 13 && step < 60 ? step : 0;
            for (int time = hour * 60 + first; !missing && time < (hour + 1) * 60; time += step)
                rows.push_back({100, 100, 100, 100, 1, at(day, time)});
        }
    const std::string name = std::string("[an hour missing, rows of ") + input + (told ? ", a day off listed]" : "]");
    HourStepper reader;
    bool ok = !told || reader.add_session_holiday(20250110);
    if (ok) reader.run(rows.data(), count(rows), input, "60");
    if (!ok || !reader.last_error().empty() || reader.reads.size() != 17) {
        std::cerr << "NOT COMPARED " << name << ": " << reader.reads.size() << " bars, '" << reader.last_error()
                  << "'\n";
        return false;
    }
    for (const auto& row : reader.reads) {
        auto value = row.begin();
        const Stamp open = *value++;
        for (const int back : five_minute_steps) {
            const auto next = std::upper_bound(bars.begin(), bars.end(), open - back * 5 * minute);
            for (const bool close : {false, true}) {
                const Stamp got = *value++;
                if (next == bars.begin()) continue;  // ahead of the data
                const Stamp want = *std::prev(next) + (close ? 60 * minute : 0);
                if (got == want) continue;
                ok = false;
                std::cerr << "FAIL " << name << ' ' << (close ? "time_close" : "time") << "(\"5\", 0, " << back
                          << ") on " << text(open) << ": expected " << text(want) << ", got " << text(got) << '\n';
            }
        }
    }
    // From the last bar of the data on.
    auto value = reader.behind.begin();
    for (const auto& step : behind_the_data)
        for (const bool close : {false, true}) {
            const Stamp want = step.opens + (close ? 60 * minute : 0), got = *value++;
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL " << name << ' ' << (close ? "time_close" : "time") << "(\"5\", " << step.bars << ", "
                      << step.five_minutes << ") behind the data: expected " << text(want) << ", got " << text(got)
                      << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = check_week_behind_a_friday_off();
    for (const bool told : {false, true}) {
        ok &= check_missing_hour("60", 60, told);
        ok &= check_missing_hour("30", 30, told);
    }
    for (const char* chart : {"1D", "1W"})
        for (const int stamp : {opens, 0})
            for (const Way way : {joined, own, handed_in, live}) ok &= check(chart, stamp, way);
    for (const auto* hours : {&by_day, &by_night}) ok &= check_day_that_a_list_opens_late(*hours);
    for (const auto* hours : {&by_day, &by_night})
        for (const int stamp : {0, -60})
            for (const int file_ends : {11, 23})
                for (const Told told : {nothing, days_off, all_days})
                    ok &= check_all_steps(*hours, stamp, file_ends, told);
    return ok ? 0 : 1;
}
