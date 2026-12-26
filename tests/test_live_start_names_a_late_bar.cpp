#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A live chart of several days or weeks, made of bars of days: when does each of its bars come beside a day off? In time,
// but for one that ends with the first day behind the day off, "if the feed stamps that day with the evening of the last
// day that traded" (docs/pages/streaming.md). The run names the first such day off at its start, in the warning
// live_run_can_part, there as several_days_wait_for_the_next_row. "Behind each bar of the feed tell the run the time a few
// minutes after the close of its day, ahead of its evening", and no bar is late, and none is refused.
//
// Each run here is played over history and live with the same rows, once for each way in which a feed can stamp the days: with
// the evening of the last day that traded, as exchanges do, with the evening of the date before, and with midnight. Once no
// bar is late without the time either this case is mended, and its line in the warning can go.
//
// Several days are counted from 1 January. In 2035 it is a Monday, and the days off are the only holidays. So Friday, 9
// February, is trading day 30. A row has its number for a price. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int day = 1440;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);
constexpr int on_feb(int date) { return 30 + date; }  // in days from 1 January
constexpr int last_day = on_feb(23);

struct Hours {
    const char* text;
    std::pair<int, int> usual, monday;  // from when to when a trading day lasts, in minutes from its own midnight
};
// The night in front of a Monday lies on Friday's evening, or on Sunday's.
const Hours one_part{"0930-1600:23456", {570, 960}, {570, 960}};
const Hours on_friday{"1500-0500,0845-1345:23456", {-540, 825}, {-3 * day + 900, 825}};
const Hours by_entries{"1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", {-540, 825}, {-3 * day + 900, 825}};
const Hours on_sunday{"1900F-0745,0830-1320:23456", {-300, 800}, {-300, 800}};

enum class Feed { last_evening, own_evening, midnight };

struct Play {
    const char* name;
    const Hours& hours;
    const char* chart;
    std::vector<int> off;
    bool named, listed;  // how the run is told the days off: one by one, or by the list of all trading days
    int live_from;
    const char* said;  // the day off in front of the last day of the first bar that is late from an exchange's feed, or nothing
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Bar, std::size_t>> bars;  // each chart bar, and with how many rows it came
    std::size_t rows = 0;

    explicit Script(const Hours& hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override { bars.emplace_back(bar, rows); }

    std::string said(const char* chart) {
        std::string out;
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(this)));
        for (const auto& warning : told.items) {
            if (warning.at("code").text() != "live_run_can_part") continue;
            const auto& args = warning.at("args");
            const auto* const late = args.find("several_days_wait_for_the_next_row");
            out += late && late->at("timeframe").text() == chart && !args.at("hint").text().empty()
                ? late->at("day_off").text() : args.dump();
        }
        return out;
    }
};

int written(int date) {
    const auto civil = native_calendar::native_civil_date(january + date);
    return static_cast<int>(civil.year) * 10000 + civil.month * 100 + civil.day;
}
std::string dashed(int date) {
    const auto digits = std::to_string(written(date));
    return digits.substr(0, 4) + '-' + digits.substr(4, 2) + '-' + digits.substr(6);
}

bool check(const Play& play, Feed feed) {
    static const char* const feeds[]{"the last day's evening", "its own evening", "midnight"};
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << play.name << ", " << play.hours.text << ", chart " << play.chart << ", stamped with "
                  << feeds[static_cast<int>(feed)] << "]: " << what << '\n';
        return false;
    };
    std::vector<Bar> rows;
    std::vector<int> dates;
    SessionDates::Values list;
    std::size_t known = 0;
    const auto at = [](int date, int minutes) { return ((january + date) * day + minutes) * minute; };
    const auto part = [&](int date) { return date % 7 ? play.hours.usual : play.hours.monday; };
    for (int date = 0; date <= last_day; ++date) {
        if (date % 7 > 4 || std::count(play.off.begin(), play.off.end(), date)) continue;
        const bool behind_last = feed == Feed::last_evening && !dates.empty();
        const auto opens = behind_last ? at(dates.back() + 1, play.hours.usual.first) : at(date, part(date).first);
        const auto price = static_cast<double>(rows.size() + 1);
        if (date < play.live_from) known = rows.size() + 1;
        rows.push_back({price, price, price, price, 1, feed == Feed::midnight ? at(date, 0) : opens});
        dates.push_back(date);
        list.emplace_back(opens, at(date, part(date).second));
    }
    const auto tell = [&](Script& run) {
        bool taken = !play.listed || run.set_symbol_calendar(list);
        for (const int date : play.off) taken = taken && (!play.named || run.add_session_holiday(written(date)));
        return taken;
    };
    Script finished(play.hours), live(play.hours), told(play.hours);
    if (!tell(finished) || !tell(live) || !tell(told)) return fail("the days off are not taken");
    finished.run(rows.data(), static_cast<int>(rows.size()), "1D", play.chart);
    if (!finished.last_error().empty()) return fail("the finished run stops: " + finished.last_error());

    // The last row of the first chart bar that comes late, by its number, and 0 if each one comes with its own last row.
    // `with_time`: behind each row the run is told the time, five minutes after the close of that day. It takes none
    // for the last day of its history, so that one's bar doesn't count then.
    const auto first_late = [&](Script& run, bool with_time) -> std::size_t {
        run.rows = known;
        bool goes = run.stream_begin(rows.data(), static_cast<int>(known), "1D", play.chart);
        for (auto row = known; goes && row < rows.size(); ++row) {
            run.rows = row + 1;
            goes = run.stream_push_bar(rows[row]);
            if (goes && with_time) goes = run.stream_advance_time(at(dates[row], part(dates[row]).second + 5));
        }
        std::size_t late = 0;
        for (std::size_t bar = 0; bar < run.bars.size() && bar < finished.bars.size(); ++bar) {
            const auto& [its, came] = run.bars[bar];
            const Bar& want = finished.bars[bar].first;
            if (its.timestamp != want.timestamp || its.close != want.close) return rows.size() + 1;
            // The bars of the history come all at once.
            const bool counts = came > known && !(with_time && its.close <= static_cast<double>(known));
            if (!late && counts && came > its.close) late = static_cast<std::size_t>(its.close);
        }
        return goes && run.bars.size() + 1 >= finished.bars.size() ? late : rows.size() + 1;
    };
    const auto late = first_late(live, false), with_time = first_late(told, true);
    if (late > rows.size() || with_time > rows.size())
        return fail("a live run stops or has other chart bars: " + live.last_error() + told.last_error());
    if (with_time) return fail("with the time told the bar up to " + dashed(dates[with_time - 1]) + " is late");

    int off = late ? dates[late - 1] - 1 : -1;  // the day off ahead of the last day of that bar
    while (off % 7 > 4) --off;
    const std::string expected = feed == Feed::last_evening ? play.said : "";
    if ((late ? dashed(off) : "") != expected)
        return fail(late ? "the bar up to " + dashed(dates[late - 1]) + " is late, and nothing or another one should be"
                         : "no bar is late, so this line can go");
    // With the own evening a feed looks like an exchange's until a day off comes. Then the line is about others.
    const auto said = live.said(play.chart);
    return feed == Feed::own_evening || said == expected
        || fail("the start says '" + said + "', not '" + expected + "'");
}
}  // namespace

int main() {
    constexpr int monday = on_feb(12), wednesday = on_feb(7), thursday = on_feb(8), friday = on_feb(9);
    constexpr int begin = on_feb(5);
    const std::vector<Play> plays{
        {"a bar of two days ends in front of a Monday off", on_friday, "2D", {monday}, true, false, begin, ""},
        {"a bar of three days does", on_friday, "3D", {monday}, true, false, begin, ""},
        {"a bar of five days does", on_friday, "5D", {monday}, true, false, begin, ""},
        {"hours by weekday, in front of a Monday off", by_entries, "2D", {monday}, true, false, begin, ""},
        {"the night on Sunday's evening", on_sunday, "2D", {monday}, true, false, begin, ""},
        {"the history ends in front of the day off", on_friday, "2D", {monday}, true, false, on_feb(13), ""},
        {"a bar of two days ends with the first day behind a day off", on_friday, "2D", {wednesday}, true, false, begin,
         "2035-02-07"},
        {"a bar of three days ends with the Monday behind a Friday off", on_friday, "3D", {friday}, true, false, begin,
         "2035-02-09"},
        {"hours by weekday, behind a day off", by_entries, "2D", {wednesday}, true, false, begin, "2035-02-07"},
        {"a week ends with the first day behind a day off", on_friday, "1W", {thursday}, true, false, begin,
         "2035-02-08"},
        {"the list of all trading days", on_friday, "2D", {wednesday}, false, true, begin, "2035-02-07"},
        {"that list, and the day off by its name", on_friday, "2D", {wednesday}, true, true, begin, "2035-02-07"},
        {"two days off, and a bar ends behind the second one", on_friday, "2D", {on_feb(6), on_feb(14)}, true, false,
         begin, "2035-02-14"},
        {"the history ends with the first day behind the day off", on_friday, "2D", {wednesday}, true, false, friday,
         "2035-02-07"},
        {"the day off lies in the history", on_friday, "2D", {14}, true, false, begin, ""},
        {"hours in one part", one_part, "2D", {wednesday}, true, false, begin, ""},
        {"the night on Sunday's evening, behind a day off", on_sunday, "2D", {wednesday}, true, false, begin, ""},
    };
    bool ok = true;
    for (const Play& play : plays)
        for (const Feed feed : {Feed::last_evening, Feed::own_evening, Feed::midnight}) {
            // A day opens right behind the last one that traded only where a Monday's night is on Friday's evening.
            const bool behind_last = play.hours.monday.first < -day;
            if (behind_last || feed != Feed::last_evening) ok &= check(play, feed);
        }
    return ok ? 0 : 1;
}
