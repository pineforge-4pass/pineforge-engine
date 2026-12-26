#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A day off that the run was told can trade all the same. "They count for the next trading day, live and over history
// alike. But a run over history knows ahead that the date trades, and a live run took it for closed until then. So
// time_close() of several days, a week or a month that ends in front of the date has told a later end live than in a
// backtest" (bars_on_named_day_off in docs/pages/report-schema.md). The live run names that date with its first row, as
// soon as this one comes. With "the list of all trading days [...] a live run knows it ahead, too, and the warning
// doesn't come". Nor does it where such a day has no rows, or is no day off.
//
// The day is the Friday of the second week. The first week is the history, and the later ones come live, in rows of an
// hour. The hours have a night in front of the day. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 6, 4);  // day 0
constexpr int first_live_day = 7, day_off = 11, last_day = 18;
constexpr const char* hours = "1500-0500,0845-1345:23456";
constexpr int evening = 900, night_ends = 1740, morning = 525, close = 825;  // in minutes from midnight
constexpr Stamp at(int day, int minutes) { return ((monday + day) * 1440 + minutes) * minute; }

struct Scene {
    const char* name;
    bool named, listed, trades;
    bool parts;  // whether the live run tells another end of the week
};

struct Script final : source::PineStrategyHost {
    std::vector<Stamp> bars, weeks;

    explicit Script(const Scene& scene) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        if (scene.named) add_session_holiday(20350615);
        if (!scene.listed) return;
        // Each trading day opens on the evening of the one before it.
        SessionDates days;
        for (int day = 0, before = -3; day <= last_day + 7; ++day) {
            if (day % 7 > 4 || day == day_off) continue;
            days.emplace_back(at(before, evening), at(day, close));
            before = day;
        }
        set_symbol_calendar(days);
    }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        bars.push_back(bar.timestamp);
        weeks.push_back(pine_time_close(bar.timestamp, "W", "", "", session_timeframe(), syminfo_.timezone,
                                        syminfo_.session));
    }

    std::string said() {
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(this)));
        for (const auto& warning : told.items) {
            if (warning.at("code").text() != "bars_on_named_day_off") continue;
            const auto& args = warning.at("args");
            return args.at("day_off").text() + " from " + args.at("first_day").text() + ' '
                + args.at("first_time").text();
        }
        return "nothing";
    }
};

bool check(const Scene& scene) {
    std::vector<Bar> rows;
    std::size_t known = 0;
    const auto add = [&](int day, int from, int until) {
        for (int opens = from; opens < until; opens += 60) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at(day, opens)});
        }
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day == first_live_day) known = rows.size();
        if (day % 7 > 4) continue;
        if (day != day_off || scene.trades) add(day, morning, close);
        if (day + 1 != day_off || scene.trades) add(day, evening, night_ends);  // of the next trading day
    }
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.name << "]: " << what << '\n';
        return false;
    };
    Script finished(scene), live(scene);
    finished.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    bool played = finished.last_error().empty()
        && live.stream_begin(rows.data(), static_cast<int>(known), "60", "60");
    std::string said_early;
    const auto first = at(day_off - 1, evening);  // of its rows
    for (auto row = known; played && row < rows.size(); ++row) {
        if (rows[row].timestamp >= first && said_early.empty()) said_early = live.said();
        played = live.stream_push_bar(rows[row]);
    }
    if (!played) return fail("a run stops: " + finished.last_error() + live.last_error());
    if (finished.bars != live.bars) return fail("NOT COMPARED: other chart bars");

    const bool parts = finished.weeks != live.weeks;
    if (parts != scene.parts)
        return fail(parts ? "the live run tells another time_close(\"W\")"
                          : "the live run knows the end of the week by itself now, so nothing is left to say");
    const std::string expected = parts ? "2035-06-15 from 2035-06-14 15:00" : "nothing";
    if (said_early != "nothing" || live.said() != expected || finished.said() != "nothing")
        return fail("it says '" + said_early + "' ahead of that day, '" + live.said() + "' in the end and '"
                    + finished.said() + "' over history, expected '" + expected + "' in the end alone");
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : {Scene{"named, and it trades", true, false, true, true},
                               Scene{"named, without a row", true, false, false, false},
                               Scene{"not on the list of all trading days, and it trades", false, true, true, false},
                               Scene{"a trading day", false, false, true, false}}) ok &= check(scene);
    return ok ? 0 : 1;
}
