#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A run lists a date as off, and the market trades on it all the same. That trading belongs to the
// next trading date (docs/pages/timeframes.md), so a daily chart has one bar for both, with the time
// of the day off. Where that next date is the last one of a requested bar of several days, the
// requested bar ends with this chart bar and not with the one behind it. It does so over history,
// also where the data end there, and live, in a request that is known before the run and in one
// that the script makes while it runs.
// The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Dates of 2030 in days since 1970. 1 January is a Tuesday. The data begin with it, and so does
// the count of the days that trade.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr bool weekend(Stamp date) { return (date + 3) % 7 > 4; }
constexpr Stamp opening(Stamp date) { return (date * 1440 + 570) * 60'000; }  // 9:30 to 16:00 UTC

constexpr std::array<const char*, 2> timeframes{"2D", "3D"};

enum Way { AllRows, EndsThere, LiveFromIt, LiveBehindIt };
constexpr const char* ways[]{"over history", "over data that end with it", "live from it on", "live behind it"};

struct Chart final : source::PineStrategyHost {
    using Values = std::array<double, 2 * timeframes.size()>;
    std::vector<Values> shown;  // the closes of the requested bars that were over, by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < timeframes.size(); ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) last_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto index = static_cast<std::uint64_t>(shown.size());
        for (std::size_t i = 0; i < timeframes.size(); ++i) {
            auto& cursor = cursors_[i];
            if (!cursor) cursor.emplace(make_runtime_security_cursor(timeframes[i], false, false, false, false));
            cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
                if (complete) last_[timeframes.size() + i] = requested.close;
            }, [] {});
        }
        shown.push_back(last_);
    }

private:
    Values last_{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, timeframes.size()> cursors_;
};

bool check(Stamp off, Way way) {
    // One bar for each date that trades. The one behind the day off has the time of that day.
    std::vector<Bar> bars;
    std::size_t joined = 0;
    for (auto date = on(1, 1); date <= on(2, 8); ++date) {
        if (weekend(date) || date == off) continue;
        const bool first_behind = date > off && bars.back().timestamp < opening(off);
        if (first_behind) joined = bars.size();
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, opening(first_behind ? off : date)});
    }
    if (way == EndsThere) bars.resize(joined + 1);
    const auto count = static_cast<int>(bars.size());
    const auto known = joined + (way == LiveBehindIt ? 1 : 0);

    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0930-1600");
    const auto date = native_calendar::native_civil_date(off);
    const auto number = static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
    bool played = chart.add_session_holiday(number);
    if (way == LiveFromIt || way == LiveBehindIt) {
        played = played && chart.stream_begin(bars.data(), static_cast<int>(known), "D", "D");
        for (auto i = known; played && i < bars.size(); ++i)
            played = chart.stream_advance_time(bars[i].timestamp) && chart.stream_push_bar(bars[i]);
        played = played && chart.stream_end(false);
    } else if (played) {
        chart.run(bars.data(), count, "D", "D");
    }
    const std::string name = std::to_string(number) + " off and traded, " + ways[way];
    if (!played || chart.last_run_status() || !chart.last_error().empty() || chart.shown.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << count << " chart bars without an error, got "
                  << chart.shown.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < chart.shown[0].size(); ++request) {
        const auto frame = request % timeframes.size(), days = frame + 2;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto over = (i + 1) / days * days;  // so many dates lie in requested bars that are over
            const double want = over ? bars[over - 1].close : 0, got = chart.shown[i][request];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", \"" << timeframes[frame] << '"'
                      << (request < timeframes.size() ? "" : " made during the run") << ": on chart bar " << i
                      << (i == joined ? ", the one of the day off," : "") << " expected " << want << ", got " << got
                      << '\n';
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (auto off = on(1, 7); off <= on(1, 25); ++off) {
        if (weekend(off)) continue;
        for (const Way way : {AllRows, EndsThere, LiveFromIt, LiveBehindIt}) ok &= check(off, way);
    }
    return ok ? 0 : 1;
}
