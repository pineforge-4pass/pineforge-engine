// Calendar-day partition of a two-leg session (#1472).
// Engine-only: no TradingView side.

#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;

constexpr std::int64_t kMinute = 60'000;
constexpr std::int64_t kDay = 1440 * kMinute;
constexpr std::int64_t kMonday = (4 + 3000 * 7) * kDay;

// Local time on a clock eight hours behind UTC, relative to a Monday.
constexpr std::int64_t at(int day, int hour, int minute = 0) {
    return kMonday + day * kDay + ((hour + 8) * 60 + minute) * kMinute;
}

constexpr Bar bar(std::int64_t open) { return {100, 100, 100, 100, 1, open}; }

constexpr auto kWeek = at(-1, 15);
constexpr auto kEvening = at(6, 15);
constexpr auto kReturn = at(10, 8, 45);
constexpr std::array<Bar, 7> kBars{
    bar(kWeek), bar(at(0, 8, 45)), bar(at(0, 9)), bar(kEvening),
    bar(at(6, 20)), bar(kReturn), bar(at(10, 9))};

void set_calendar(pineforge::source::PineStrategyHost& script) {
    // The evening closes on Sunday locally (Monday in UTC). The first day
    // after the closure opens on its day leg, with no evening bars before it.
    constexpr std::array<std::array<std::int64_t, 2>, 3> days{{
        {kWeek, at(0, 13, 45)}, {kEvening, at(6, 20, 15)}, {kReturn, at(10, 13, 45)}}};
    script.set_syminfo_metadata("symbol_calendar_days", static_cast<double>(days.size()));
    for (std::size_t i = 0; i < days.size(); ++i) {
        const auto index = std::to_string(i);
        script.set_syminfo_metadata("symbol_calendar_open:" + index, static_cast<double>(days[i][0]));
        script.set_syminfo_metadata("symbol_calendar_close:" + index, static_cast<double>(days[i][1]));
    }
}

class WeeklyOpen final : public pineforge::source::PineStrategyHost {
public:
    WeeklyOpen() {
        set_syminfo_session("1500-0500,0845-1345");
        set_syminfo_timezone("UTC-8");
    }

    void on_source_bar(const Bar& bar) override {
        opens.push_back(pineforge::pine_time(bar.timestamp, "W", "", "", script_tf_,
                                             syminfo_.timezone, syminfo_.session));
    }

    std::vector<std::int64_t> opens;
};

bool check_weekly_opens(bool calendar, bool daily,
                        const std::array<std::int64_t, kBars.size()>& expected) {
    WeeklyOpen script;
    if (calendar) set_calendar(script);
    if (daily) {
        constexpr std::array<Bar, 3> days{bar(kWeek), bar(kEvening), bar(at(10, 15))};
        if (!script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))) {
            std::printf("Could not set the daily feed: %s\n", script.last_error().c_str());
            return false;
        }
    }
    script.run(kBars.data(), static_cast<int>(kBars.size()), "15", "15");
    if (!script.last_error().empty() || script.opens.size() != expected.size()) {
        std::printf("Expected %zu chart readings, got %zu: %s\n",
                    expected.size(), script.opens.size(), script.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (script.opens[i] == expected[i]) continue;
        std::printf("Calendar %d, daily feed %d, bar %zu: weekly open %lld, expected %lld\n",
                    calendar, daily, i + 1, static_cast<long long>(script.opens[i]),
                    static_cast<long long>(expected[i]));
        return false;
    }
    return true;
}

}  // namespace

int main() {
    const bool calendar = check_weekly_opens(true, false,
        {kWeek, kWeek, kWeek, kWeek, kWeek, kReturn, kReturn});
    // The chart alone groups the evening and the following day leg. The
    // same grouping from native daily stamps takes precedence over the calendar.
    constexpr std::array<std::int64_t, kBars.size()> chart{
        kWeek, kWeek, kWeek, kEvening, kEvening, kEvening, kEvening};
    const bool no_calendar = check_weekly_opens(false, false, chart);
    const bool daily = check_weekly_opens(true, true, chart);
    return calendar && no_calendar && daily ? 0 : 1;
}
