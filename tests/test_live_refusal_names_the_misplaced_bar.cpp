#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A live run refuses a bar that opens ahead of its newest one, or beside the openings of the bars by its hours. The
// refusal names that bar and says where the ones around it open. A closing print can lie there, too: "A closing print has
// to fit the feed's own bars" (docs/pages/streaming.md). Then the refusal says so. A feed can also count its bars from
// the full hour ahead of the opening. The hours for these are told, and with them the bar is taken.
//
// The bars last an hour, and the hours have a break at noon. The date is made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp at(int hhmm) {
    return (native_calendar::native_civil_days(2035, 2, 5) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}
Bar bar_at(int hhmm) { return {1, 1, 1, 1, 1, at(hhmm)}; }

struct Script final : source::PineStrategyHost {
    Script(const std::string& hours, int prints) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        if (prints) set_syminfo_metadata("closing_prints", prints);
    }
    void on_source_bar(const Bar&) override {}
};

struct Scene {
    std::vector<int> history;
    int prints;  // the value of closing_prints: 0 none, 2 in front of a break as well
    int told;    // the time that the feed tells ahead of its next bar, or 0
    int opens;
    const char* words;
    const char* hours = nullptr;  // that the words tell
};
const std::vector<int> morning{930, 1030, 1130};
const std::vector<Scene> scenes{
    {morning, 0, 0, 1200, ": it opens at 2035-02-05 12:00 (UTC), and by the run's hours the bars around it open at "
                          "2035-02-05 11:30 (UTC) and at 2035-02-05 13:00 (UTC). A closing print has to fit the feed's "
                          "own bars: leave it out, or send shorter bars"},
    {morning, 2, 0, 1200, ": it opens at 2035-02-05 12:00 (UTC), and by the run's hours the bars around it open at "
                          "2035-02-05 11:30 (UTC) and at 2035-02-05 13:00 (UTC). A closing print has to fit the feed's "
                          "own bars: leave it out, and the setting closing_prints as well, or send shorter bars"},
    {morning, 0, 0, 1310, ": it opens at 2035-02-05 13:10 (UTC), and by the run's hours the bars around it open at "
                          "2035-02-05 13:00 (UTC) and at 2035-02-05 14:00 (UTC)"},
    {morning, 0, 0, 1030, ": it opens at 2035-02-05 10:30 (UTC), ahead of the run's newest bar, which opened at "
                          "2035-02-05 11:30 (UTC)"},
    {morning, 0, 1400, 1300, ": the run is at a later time already, by a bar or a time that it was told"},
    {{930}, 0, 0, 1000, ": it opens at 2035-02-05 10:00 (UTC), and by the run's hours the bars around it open at "
                        "2035-02-05 09:30 (UTC) and at 2035-02-05 10:30 (UTC). If all of the feed's bars open so, write "
                        "the hours as 0930-1200A0900U1300-1600, which count them from the full hour",
     "0930-1200A0900U1300-1600"},
};
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) {
        std::vector<Bar> history;
        for (const int opens : scene.history) history.push_back(bar_at(opens));
        const auto begins = [&](Script& live) {
            return live.stream_begin(history.data(), static_cast<int>(history.size()), "60", "60");
        };
        Script live("0930-1200,1300-1600", scene.prints);
        const bool begun = begins(live) && (!scene.told || live.stream_advance_time(at(scene.told)));
        const bool taken = begun && live.stream_push_bar(bar_at(scene.opens));
        const std::string all = "native confirmed bar timestamp is out of order or off the input grid";
        const auto want = all + scene.words;
        if (!begun || taken || live.last_error() != want) {
            std::cerr << "FAIL a bar at " << scene.opens << (scene.told ? ", behind a told time" : "")
                      << (scene.prints ? ", with closing_prints" : "") << ": expected '" << want << "', got '"
                      << (taken ? "a bar that is taken" : live.last_error()) << "'\n";
            ok = false;
        }
        if (!scene.hours) continue;
        Script other(scene.hours, scene.prints);
        if (begins(other) && other.stream_push_bar(bar_at(scene.opens))) continue;
        std::cerr << "FAIL a bar at " << scene.opens << " on the hours " << scene.hours << ": " << other.last_error()
                  << '\n';
        ok = false;
    }
    return ok ? 0 : 1;
}
