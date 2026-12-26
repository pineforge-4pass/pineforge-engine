#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A live run refuses a bar that opens ahead of its newest one, or beside the openings of its feed's bars. The refusal
// names that bar and says where the others open. A closing print can lie there, too: "A closing print has to fit the
// feed's own bars" (docs/pages/streaming.md). Then the refusal says so.
//
// The bars last an hour, and the hours have a break at noon. The history ends with the bar of 11:30. The date is made
// up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp at(int hhmm) {
    return (native_calendar::native_civil_days(2035, 2, 5) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}
Bar bar_at(int hhmm) { return {1, 1, 1, 1, 1, at(hhmm)}; }

struct Script final : source::PineStrategyHost {
    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1200,1300-1600");
    }
    void on_source_bar(const Bar&) override {}
};

struct Scene {
    int told;  // the time that the feed tells ahead of its next bar, or 0
    int opens;
    const char* words;
};
const std::vector<Scene> scenes{
    {0, 1200, ": it opens at 2035-02-05 12:00 (UTC), and the feed's bars open at 2035-02-05 11:30 (UTC) and at "
              "2035-02-05 13:00 (UTC) there. A closing print has to fit the feed's own bars: leave it out, or send "
              "shorter bars"},
    {0, 1310, ": it opens at 2035-02-05 13:10 (UTC), and the feed's bars open at 2035-02-05 13:00 (UTC) and at "
              "2035-02-05 14:00 (UTC) there"},
    {0, 1030, ": it opens at 2035-02-05 10:30 (UTC), ahead of the run's newest bar, which opened at 2035-02-05 11:30 "
              "(UTC)"},
    {1400, 1300, ": the run is at a later time already, by a bar or a time that it was told"},
};
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) {
        const std::vector<Bar> history{bar_at(930), bar_at(1030), bar_at(1130)};
        Script live;
        const bool begun = live.stream_begin(history.data(), static_cast<int>(history.size()), "60", "60")
            && (!scene.told || live.stream_advance_time(at(scene.told)));
        const bool taken = begun && live.stream_push_bar(bar_at(scene.opens));
        const std::string all = "native confirmed bar timestamp is out of order or off the input grid";
        const auto want = all + scene.words;
        if (begun && !taken && live.last_error() == want) continue;
        std::cerr << "FAIL a bar at " << scene.opens << (scene.told ? ", behind a told time" : "") << ": expected '"
                  << want << "', got '" << (taken ? "a bar that is taken" : live.last_error()) << "'\n";
        ok = false;
    }
    return ok ? 0 : 1;
}
