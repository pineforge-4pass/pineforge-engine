#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The list of all trading days has the trading on a day off in the day of the next one, and it "doesn't say when trading
// stops ahead of that day's close. Where such a stop cuts a chart bar short, the bar can come only with the next bar of
// the feed" (docs/pages/report-schema.md, live_run_can_part, day_off_ends_unseen). So the start of a live run names the
// first such date and the later one if, and only if, a chart bar comes late there. With hours of the later day's own
// none is late, and nothing is said. Every chart bar is that of a run over history.
//
// A night lies in front of each day part. The Wednesday off trades from 8:45 to 15:20, half an hour less than usual, for
// the Thursday. A chart of an hour has its last bar there from 14:45 on. The run knows the end of Thursday's own night no
// better. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 2, 5);
constexpr int day_off = 9, last_day = 18;  // a Wednesday, and a Friday
constexpr int evening = 990, morning = 361, opens = 525, closes = 950, stops = 920;

struct Play {
    const char *name, *chart;
    int from, at;                  // the live run begins on this day and at this minute of it
    bool off = true, own = false;  // the Wednesday is off, and the run has the Thursday's own hours as well
    const char* said = "";
};

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Stamp, double>> bars;

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1630F-0601U0845-1550:3456|1630F3-0601F2U0845-1550:2");
    }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override { bars.emplace_back(bar.timestamp, bar.close); }

    std::string said() {
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(this)));
        for (const auto& warning : told.items) {
            if (warning.at("code").text() != "live_run_can_part") continue;
            const auto& args = warning.at("args");
            const auto* const parting = args.find("day_off_ends_unseen");
            return parting && !args.at("hint").text().empty()
                ? parting->at("day_off").text() + " for " + parting->at("counts_for").text() : args.dump();
        }
        return "";
    }
};

bool check(const Play& play) {
    std::vector<Bar> rows;
    SessionDates days;
    const auto time = [](int day, int at) { return ((monday + day) * 1440 + at) * minute; };
    const auto part = [&](int day, int from, int until) {
        for (int at = from; at < until; at += 5) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, time(day, at)});
        }
    };
    for (int day = 0, before = -3; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        const bool off = play.off && day == day_off;
        part(before, evening, 1440 + morning);
        part(day, opens, off ? stops : closes);
        const int first = play.off && day == day_off + 1 ? before - 1 : before;
        if (!off) days.emplace_back(time(first, evening), time(day, closes));
        before = day;
    }
    const auto tell = [&](Script& script) {
        script.set_symbol_calendar(days);
        if (play.own) script.add_session_correction(20350215, "1630F2-0601FU0845F-1520FU1630F-0601U0845-1550");
    };
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << play.name << ", chart " << play.chart << "]: " << what << '\n';
        return false;
    };
    Script finished, live;
    tell(finished);
    tell(live);
    finished.run(rows.data(), static_cast<int>(rows.size()), "5", play.chart);
    std::size_t row = 0;
    while (rows[row].timestamp < time(play.from, play.at)) ++row;
    if (!live.stream_begin(rows.data(), static_cast<int>(row), "5", play.chart))
        return fail("the live run doesn't begin: " + live.last_error());
    const auto said = live.said();
    auto shown = live.bars.size();
    int late = 0;
    for (; row < rows.size(); ++row) {
        // Behind a gap in its rows the run wants to be told the time at which the next one opens.
        const auto now = rows[row].timestamp;
        const bool gap = now - rows[row - 1].timestamp > 5 * minute;
        if (!(gap ? live.stream_advance_time(now) : true) || !live.stream_push_bar(rows[row]))
            return fail("it stops at row " + std::to_string(row) + ": " + live.last_error());
        for (; shown < live.bars.size(); ++shown) {
            if (shown >= finished.bars.size() || live.bars[shown] != finished.bars[shown])
                return fail("chart bar " + std::to_string(shown) + " isn't that of the finished run");
            late += static_cast<std::size_t>(live.bars[shown].second) != row + 1;
        }
    }
    const std::string expected = play.said;
    if ((late != 0) == expected.empty()) return fail(std::to_string(late) + " chart bars come late");
    return said == expected || fail("the start says '" + said + "', not '" + expected + "'");
}
}  // namespace

int main() {
    constexpr const char* wednesday = "2035-02-14 for 2035-02-15";
    const std::vector<Play> plays{
        {"the list alone", "60", 7, opens, true, false, wednesday},
        {"begun on the day off", "60", day_off, 720, true, false, wednesday},
        {"begun as trading has stopped there", "60", day_off, stops, true, false, wednesday},
        {"begun on the Thursday", "60", day_off + 1, opens, true, false, wednesday},
        {"begun on the Friday", "60", day_off + 2, opens},
        {"the Thursday's own hours as well", "60", 7, opens, true, true},
        {"no day off", "60", 7, opens, false},
        {"each row is a chart bar", "5", 7, opens},
    };
    bool ok = true;
    for (const Play& play : plays) ok &= check(play);
    return ok ? 0 : 1;
}
