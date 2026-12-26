#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A feed can stamp its daily bars inside the session that the run is told: at 18:00 beside 1700-1700, as where somebody
// writes these hours for everything that trades round the clock. "Each bar is the one of the trading day that its stamp
// names, as in a backtest" (docs/pages/streaming.md), and a chart bar or a requested bar of several days opens with the
// stamp of its first row. The hours alone would open it an hour or more beside that. So a live run has the bars of its
// backtest: the same rows, and the same time, also in a bar that begins right behind a day off which the run was told.
// The dates and the prices are made up, and so are the hours: each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr Stamp first = native_calendar::native_civil_days(2035, 1, 1);  // a Monday
constexpr int weeks = 12, known = 32;
constexpr Stamp wednesday = first + 58;  // 28 February. Bars of two and of three days begin with the day behind it

// `stamp`: when each row is stamped, in hours from the midnight in UTC that begins its date. `closed`: whether nothing
// trades there, so that the day opens behind it.
struct Scene {
    const char* hours;
    int stamp;
    bool closed = false;
};
constexpr Scene scenes[]{{"1700-1700", -6},          // an hour behind the opening
                         {"1700-1700:23456", -6},
                         {"1700-1700", -5},          // two hours
                         {"1700-1600", -6},          // with a pause of an hour
                         {"1800-1700", -7, true},    // an hour ahead of the opening
                         {"0930-1600", 10},          // half an hour behind it
                         {"0000-0000:23456", 1},
                         {"1500-0500,0845-1345:23456", 9}};  // inside the part by day

constexpr const char* asked[]{"2D", "3D"};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> bars;
    std::array<std::vector<Bar>, std::size(asked)> requested;

    Script(const char* hours, bool day_off) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        if (day_off) add_session_holiday(20350228);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; script_tf_ == "1D" && i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) requested[static_cast<std::size_t>(id)].push_back(bar);
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

std::string told(const Bar& bar) {
    return "rows " + std::to_string(static_cast<int>(bar.open)) + " to " + std::to_string(static_cast<int>(bar.close))
        + " at " + std::to_string((bar.timestamp - first * day_ms) / hour) + " h";
}

// Whether the live bars are those of the finished run, and each opens with the stamp of its first row, unless nothing
// trades there. A live run has no bar yet that still goes on when the rows end.
bool same(const std::vector<Bar>& finished, const std::vector<Bar>& live, const std::vector<Bar>& rows, bool closed,
          const std::string& name) {
    bool ok = live.size() <= finished.size() && finished.size() <= live.size() + 1;
    if (!ok) std::cerr << "FAIL " << name << ": " << live.size() << " bars, finished " << finished.size() << '\n';
    for (std::size_t i = 0; ok && i < live.size(); ++i) {
        const Bar &want = finished[i], &is = live[i];
        const auto stamp = rows[static_cast<std::size_t>(want.open) - 1].timestamp;
        ok = is.timestamp == want.timestamp && is.open == want.open && is.close == want.close;
        if (ok && (closed || want.timestamp == stamp)) continue;
        std::cerr << "FAIL " << name << ", bar " << i << ": " << told(is) << ", finished " << told(want)
                  << ", its first row at " << (stamp - first * day_ms) / hour << " h\n";
        ok = false;
    }
    return ok;
}

bool play(const Scene& scene, const std::string& chart, bool day_off) {
    std::vector<Bar> rows;
    for (Stamp date = first; date < first + 7 * weeks; ++date) {
        if ((date - first) % 7 > 4 || (day_off && date == wednesday)) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, date * day_ms + scene.stamp * hour});
    }
    Script finished(scene.hours, day_off), live(scene.hours, day_off);
    finished.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    bool goes = live.stream_begin(rows.data(), known, "1D", chart);
    for (std::size_t row = known; goes && row < rows.size(); ++row) goes = live.stream_push_bar(rows[row]);
    const auto name = std::string(scene.hours) + ", rows at " + std::to_string(scene.stamp) + " h, chart " + chart
        + (day_off ? ", a day off" : "");
    if (!goes || !finished.last_error().empty()) {
        std::cerr << "FAIL " << name << ": " << (goes ? finished.last_error() : live.last_error()) << '\n';
        return false;
    }
    (void)live.stream_end(false);
    bool ok = same(finished.bars, live.bars, rows, scene.closed, name);
    for (std::size_t i = 0; i < std::size(asked); ++i)
        ok = same(finished.requested[i], live.requested[i], rows, scene.closed, name + ", request " + asked[i]) && ok;
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const char* const chart : {"1D", "2D", "3D", "5D"})
            for (const bool day_off : {false, true}) ok = play(scene, chart, day_off) && ok;
    return ok ? 0 : 1;
}
