// time("W", session, bars_back) and time("M", session, bars_back) with a written
// session text such as 0930-1600, as recorded on TradingView: the text's own
// calendar counts and the symbol's holidays don't. The week of Tuesday
// 2 September 2025 (Monday was a holiday) begins on Monday 1 September 09:30,
// September on Monday 1 September 09:30, November on Saturday 1 November 09:30.
// Before the first opening of a new week or month the old one still answers: on
// Monday 1 December at 04:00 the week is Monday 24 November, the month Saturday
// 1 November. The value is never na, and bars_back 1 and 2 give the weeks and
// months before by the same calendar. Made-up prices; New York times.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr const char* zone = "America/New_York";

struct At { int month, day, hour = 9, minute = 30; };

std::int64_t stamp(const At& at) {
    const auto found = native_calendar::resolve_civil(zone, 2025, at.month, at.day, at.hour,
                                                      at.minute);
    return found ? found->epoch_ms : -1;
}

struct Chart final : source::PineStrategyHost {
    std::array<std::int64_t, 3> weeks{}, months{};  // as read on the last bar

    void on_source_bar(const Bar& bar) override {
        for (int back = 0; back < 3; ++back) {
            weeks[back] = pine_time_offset(bar.timestamp, back, "W", "0930-1600", "", 0, false);
            months[back] = pine_time_offset(bar.timestamp, back, "M", "0930-1600", "", 0, false);
        }
    }
};

struct Row {
    const char* name;
    std::array<At, 3> bars;
    std::array<At, 3> weeks, months;  // on the last bar, for bars_back 0, 1 and 2
};

const Row rows[] = {
    {"week that begins with a holiday",
     {{{8, 18}, {8, 25}, {9, 2}}},
     {{{9, 1}, {8, 25}, {8, 18}}},
     {{{9, 1}, {8, 1}, {8, 1}}}},
    {"month that begins with a holiday",
     {{{7, 1}, {8, 1}, {9, 2}}},
     {{{9, 1}, {7, 28}, {6, 30}}},
     {{{9, 1}, {8, 1}, {7, 1}}}},
    {"month that begins on a Saturday",
     {{{9, 2}, {10, 1}, {11, 3}}},
     {{{11, 3}, {9, 29}, {9, 1}}},
     {{{11, 1}, {10, 1}, {9, 1}}}},
    {"before the first opening",
     {{{10, 27}, {11, 24}, {12, 1, 4, 0}}},
     {{{11, 24}, {11, 24}, {10, 27}}},
     {{{11, 1}, {11, 1}, {10, 1}}}},
};

bool check(const Row& row) {
    Chart chart;
    chart.set_syminfo_timezone(zone);
    chart.set_syminfo_session("0930-1600:23456");
    const int filed = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&chart),
                                                           20250901);
    std::vector<Bar> bars;
    for (const At& at : row.bars) bars.push_back({50, 51, 49, 50, 1, stamp(at)});
    chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (filed != 0 || chart.last_run_status() != 0 || !chart.last_error().empty()) {
        std::printf("%s NOT COMPARED: holiday %d/0, status %d/0, error '%s'\n", row.name, filed,
                    chart.last_run_status(), chart.last_error().c_str());
        return false;
    }
    bool ok = true;
    for (int back = 0; back < 3; ++back) {
        const std::int64_t week = stamp(row.weeks[back]), month = stamp(row.months[back]);
        if (chart.weeks[back] == week && chart.months[back] == month) continue;
        std::printf("%s, bars_back %d: week %lld/%lld, month %lld/%lld\n", row.name, back,
                    static_cast<long long>(chart.weeks[back]), static_cast<long long>(week),
                    static_cast<long long>(chart.months[back]), static_cast<long long>(month));
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
