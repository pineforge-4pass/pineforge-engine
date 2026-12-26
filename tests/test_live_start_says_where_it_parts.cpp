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

// A live run that can part from a backtest over the same bars, by what its start shows, "appears once at the start of a
// live run, ahead of its first live input" in the warning live_run_can_part, with "an object for each such case, under
// its name" (docs/pages/report-schema.md).
//
// hours_go_on_unseen: "the hours go on for a while behind a close, such as 0845-1345E0845-1346, and no bar of the
// history opens there. If the feed sends one, the first one comes too late for the chart bar that has ended at the
// close". So each run here is played over history and live with the same rows. The start names the first such close and
// the end of the hours behind it if, and only if, the live run then has another chart bar than the backtest. Once the
// two agree there, this case is mended, and its line in the warning and these scenes can go.
//
// The rows are of one minute, each with its number for a price. The history is a week, and the week behind it comes
// live. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 2, 5);
constexpr int first_live_day = 7, last_day = 11;

struct Play {
    const char *name, *hours, *chart;
    std::vector<std::pair<int, int>> parts;  // of a day, in minutes from its midnight
    std::vector<int> late;                   // the rows behind the closes, live
    std::vector<int> known;                  // those of them that the history has, too
    const char* said;                        // of the start: the close and the end of the hours, or nothing
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;

    explicit Script(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override { security_eval_states_.clear(); }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }

    std::string said() {
        std::string out;
        const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(this)));
        for (const auto& warning : told.items) {
            if (warning.at("code").text() != "live_run_can_part") continue;
            const auto& args = warning.at("args");
            const auto* const parting = args.find("hours_go_on_unseen");
            out += parting && !args.at("hint").text().empty()
                ? parting->at("close").text() + " to " + parting->at("until").text() : args.dump();
        }
        return out;
    }
};

bool check(const Play& play) {
    std::vector<Bar> rows;
    std::size_t known = 0;
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4) continue;
        std::vector<int> opens;
        for (const auto& [from, until] : play.parts)
            for (int at = from; at < until; ++at) opens.push_back(at);
        const auto& late = day < first_live_day ? play.known : play.late;
        opens.insert(opens.end(), late.begin(), late.end());
        std::sort(opens.begin(), opens.end());
        for (const int at : opens) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, ((monday + day) * 1440 + at) * minute});
        }
        if (day < first_live_day) known = rows.size();
    }
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << play.name << ", " << play.hours << ", chart " << play.chart << "]: " << what << '\n';
        return false;
    };
    Script finished(play.hours), live(play.hours);
    finished.run(rows.data(), static_cast<int>(rows.size()), "1", play.chart);
    if (!live.stream_begin(rows.data(), static_cast<int>(known), "1", play.chart))
        return fail("the live run doesn't begin: " + live.last_error());
    const auto said = live.said();
    bool played = finished.last_error().empty();
    for (auto row = known; played && row < rows.size(); ++row) played = live.stream_push_bar(rows[row]);
    if (!played || !live.stream_end(false)) return fail("a run stops: " + finished.last_error() + live.last_error());

    // The newest chart bar of a live run can still wait for its end.
    std::size_t other = 0;
    while (other + 1 < finished.bars.size() && other < live.bars.size()
           && finished.bars[other].timestamp == live.bars[other].timestamp
           && finished.bars[other].close == live.bars[other].close) ++other;
    const bool parts = other + 1 < finished.bars.size();
    const std::string expected = play.said;
    if (parts == expected.empty())
        return fail(parts ? "chart bar " + std::to_string(other) + " is another one live, and nothing should be"
                          : std::string("the live run follows its backtest, so this line can go"));
    return said == expected || fail("the start says '" + said + "', not '" + expected + "'");
}
}  // namespace

int main() {
    const std::vector<std::pair<int, int>> day{{525, 825}}, with_noon{{570, 720}, {780, 960}};
    const std::vector<Play> plays{
        {"no row behind the close is known", "0845-1345E0845-1346", "15", day, {825}, {}, "13:45 to 13:46"},
        {"the history has such rows", "0845-1345E0845-1346", "15", day, {825}, {825}, ""},
        {"the hours end with the close", "0845-1345", "15", day, {}, {}, ""},
        {"an auction behind the last close", "0930-1200,1300-1600E1300-1611", "30", with_noon, {960, 968}, {},
         "16:00 to 16:11"},
        {"one at noon that nobody knows", "0930-1200E0930-1205,1300-1600E1300-1611", "30", with_noon, {720, 960},
         {960}, "12:00 to 12:05"},
    };
    bool ok = true;
    for (const Play& play : plays) ok &= check(play);
    return ok ? 0 : 1;
}
