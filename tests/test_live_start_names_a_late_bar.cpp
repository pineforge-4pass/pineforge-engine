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

// A live chart of several days, made of bars of days: if one of its bars ends with the trading day in front of a day
// off, it can come only with the next row of the feed. "The run names the first such day off at its start, in the warning
// live_run_can_part. Tell the run the time a few minutes behind the usual close of each day off, and the bar comes ahead
// of the next trading day" (docs/pages/streaming.md). In the warning it is several_days_wait_for_the_next_row.
//
// Each run here is played over history and live with the same rows. The start names a day off if, and only if, a chart
// bar of the live run then comes with a row behind its own last one, and it is the day off behind that row. With the
// time told no bar comes late. Once none does without it either this case is mended, and its line in the warning and
// these scenes can go.
//
// Several days are counted from 1 January. In 2035 it is a Monday, and the days off are the only holidays. So Friday, 9
// February, is trading day 30: a bar of two days and one of three end with it. A row has its number for a price. The
// hours, the dates and the prices are made up.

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

struct Play {
    const char* name;
    const Hours& hours;
    const char* chart;
    std::vector<int> off;
    bool named, listed;  // how the run is told the days off: one by one, or by the list of all trading days
    int live_from;
    const char* said;  // the day off that the start names, or nothing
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

bool check(const Play& play) {
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << play.name << ", " << play.hours.text << ", chart " << play.chart << "]: " << what << '\n';
        return false;
    };
    std::vector<Bar> rows;
    std::vector<int> dates;
    SessionDates::Values list;
    std::size_t known = 0;
    for (int date = 0; date <= last_day; ++date) {
        if (date % 7 > 4 || std::count(play.off.begin(), play.off.end(), date)) continue;
        const auto [from, until] = date % 7 ? play.hours.usual : play.hours.monday;
        const auto at = [&](int minutes) { return ((january + date) * day + minutes) * minute; };
        const auto price = static_cast<double>(rows.size() + 1);
        if (date < play.live_from) known = rows.size() + 1;
        rows.push_back({price, price, price, price, 1, at(from)});
        dates.push_back(date);
        list.emplace_back(at(from), at(until));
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

    // The time is told five minutes behind the usual close of each day off ahead of the next row.
    const auto pass_days_off = [&](Script& run, std::size_t next) {
        bool goes = true;
        for (int date = dates[next - 1] + 1; goes && date < dates[next]; ++date) {
            const auto [from, until] = date % 7 ? play.hours.usual : play.hours.monday;
            if (date % 7 <= 4) goes = run.stream_advance_time(((january + date) * day + until + 5) * minute);
        }
        return goes;
    };
    // The row behind which the first late chart bar comes, by its number. 0: each bar comes with its own last row.
    const auto first_late = [&](Script& run, bool with_time) -> std::size_t {
        run.rows = known;
        bool goes = run.stream_begin(rows.data(), static_cast<int>(known), "1D", play.chart);
        for (auto row = known; goes && row < rows.size(); ++row) {
            if (with_time) goes = pass_days_off(run, row);
            run.rows = row + 1;
            goes = goes && run.stream_push_bar(rows[row]);
        }
        std::size_t late = 0;
        for (std::size_t bar = 0; bar < run.bars.size() && bar < finished.bars.size(); ++bar) {
            const auto& [its, came] = run.bars[bar];
            const Bar& want = finished.bars[bar].first;
            if (its.timestamp != want.timestamp || its.close != want.close) return rows.size() + 1;
            // The bars of the history come all at once.
            if (!late && came > known && came > its.close) late = static_cast<std::size_t>(its.close);
        }
        return goes && run.bars.size() + 1 >= finished.bars.size() ? late : rows.size() + 1;
    };
    const auto late = first_late(live, false), with_time = first_late(told, true);
    if (late > rows.size() || with_time > rows.size())
        return fail("a live run stops or has other chart bars: " + live.last_error() + told.last_error());
    if (with_time) return fail("with the time told the bar up to row " + std::to_string(with_time) + " is late");

    const std::string expected = play.said, said = live.said(play.chart);
    auto behind = late ? dates[late - 1] + 1 : 0;
    while (behind % 7 > 4) ++behind;
    if ((late ? dashed(behind) : "") != expected)
        return fail(late ? "the bar in front of " + dashed(behind) + " comes late, and nothing or another one should"
                         : "no chart bar comes late, so this line can go");
    return said == expected || fail("the start says '" + said + "', not '" + expected + "'");
}
}  // namespace

int main() {
    constexpr int monday = on_feb(12), friday = on_feb(9), begin = on_feb(5);
    const std::vector<Play> plays{
        {"a bar of two days ends in front of a Monday off", on_friday, "2D", {monday}, true, false, begin, "2035-02-12"},
        {"a bar of three days does", on_friday, "3D", {monday}, true, false, begin, "2035-02-12"},
        {"hours by weekday", by_entries, "2D", {monday}, true, false, begin, "2035-02-12"},
        {"the night on Sunday's evening", on_sunday, "2D", {monday}, true, false, begin, "2035-02-12"},
        {"the history ends with that bar", on_friday, "2D", {monday}, true, false, on_feb(13), "2035-02-12"},
        {"two days off, the first one inside a bar", on_friday, "2D", {friday, on_feb(15)}, true, false, begin,
         "2035-02-15"},
        {"a day off inside a bar", on_friday, "2D", {friday}, true, false, begin, ""},
        {"the day off lies in the history", on_friday, "2D", {14}, true, false, begin, ""},
        {"hours in one part", one_part, "2D", {monday}, true, false, begin, ""},
        {"the list of all trading days", on_friday, "2D", {monday}, false, true, begin, ""},
        {"that list, and the day off by its name", on_friday, "2D", {monday}, true, true, begin, ""},
        {"a chart of weeks", on_friday, "1W", {friday}, true, false, begin, ""},
    };
    bool ok = true;
    for (const Play& play : plays) ok &= check(play);
    return ok ? 0 : 1;
}
