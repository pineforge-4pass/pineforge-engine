#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Trading on a day off opens the next trading date. docs/pages/timeframes.md: "Trading on any
// other date that is off belongs to the next trading date." That date opens with the first bar
// that a window of the hours holds by the clock, also on a weekday that the hours don't name. A
// bar outside of every window opens nothing, on a day off as on any other day. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// In January 2030, in UTC. Monday is the 7th.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2030, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * 60'000;
}

// A daily chart that the run makes from bars of an hour. The hours begin at night and name
// their days, so a Monday's night is Friday's evening. One Monday off trades on Sunday evening
// all the same, and Tuesday's bar opens there. The next Monday is off for good, and its Tuesday
// opens on Monday evening as ever. A Thursday off trades on its own evening.
struct Row {
    Stamp time;
    std::size_t day;  // which chart bar takes it
};
const std::vector<Row> trading{
    {at(3, 1500), 0}, {at(4, 845), 0},   // Friday
    {at(6, 1500), 1}, {at(6, 1600), 1},  // Monday the 7th, off, on Sunday evening
    {at(7, 1500), 1}, {at(8, 845), 1},   // Tuesday
    {at(10, 1500), 2},                   // Friday
    {at(14, 1500), 3}, {at(15, 945), 3}, // Tuesday behind Monday the 14th, off for good
    {at(16, 1500), 4},                   // Thursday the 17th, off, on its own evening
    {at(17, 1500), 4}, {at(18, 845), 4}, // Friday
    {at(24, 1500), 5}, {at(25, 845), 5}, {at(25, 1245), 5},  // Friday
};
constexpr int days_off[]{20300107, 20300114, 20300117};
// The opening and the close of every trading date, for a run that is given them all.
const std::vector<std::pair<Stamp, Stamp>> trading_days{
    {at(3, 1500), at(4, 1345)}, {at(6, 1500), at(8, 1345)}, {at(8, 1500), at(9, 1345)},
    {at(9, 1500), at(10, 1345)}, {at(10, 1500), at(11, 1345)}, {at(14, 1500), at(15, 1345)},
    {at(15, 1500), at(16, 1345)}, {at(16, 1500), at(18, 1345)}, {at(18, 1500), at(21, 1345)},
    {at(21, 1500), at(22, 1345)}, {at(22, 1500), at(23, 1345)}, {at(23, 1500), at(24, 1345)},
    {at(24, 1500), at(25, 1345)}, {at(25, 1500), at(28, 1345)},
};

const char* told(bool all_days) { return all_days ? "days off and all trading days" : "days off"; }

struct Host final : source::PineStrategyHost {
    std::vector<Bar> bars;
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

bool check_nights(bool all_days) {
    std::vector<Bar> input, expected;
    for (const auto& row : trading) {
        const double price = 100 + static_cast<double>(input.size());
        input.push_back({price, price + 3, price - 2, price + 1, price, row.time});
        if (expected.size() == row.day) {
            expected.push_back(input.back());
            continue;
        }
        auto& day = expected.back();
        day.high = std::max(day.high, input.back().high);
        day.low = std::min(day.low, input.back().low);
        day.close = input.back().close;
        day.volume += input.back().volume;
    }

    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("1500-0500,0845-1345:23456");
    bool listed = !all_days || host.set_symbol_calendar(trading_days);
    for (const int date : days_off) listed = host.add_session_holiday(date) && listed;
    host.run(input.data(), static_cast<int>(input.size()), "60", "1D");
    if (!listed || host.last_run_status() || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED [nights, " << told(all_days) << "]: expected a run without an error, got '"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = host.bars.size() == expected.size();
    for (std::size_t i = 0; i < std::min(host.bars.size(), expected.size()) && ok; ++i) {
        const auto &got = host.bars[i], &want = expected[i];
        ok = got.timestamp == want.timestamp && got.open == want.open && got.high == want.high
            && got.low == want.low && got.close == want.close && got.volume == want.volume;
        if (!ok)
            std::cerr << "FAIL [nights, " << told(all_days) << "]: expected chart bar " << i << " to open at "
                      << want.timestamp << " with the volume " << want.volume << ", got " << got.timestamp
                      << " and " << got.volume << '\n';
    }
    if (host.bars.size() != expected.size())
        std::cerr << "FAIL [nights, " << told(all_days) << "]: expected " << expected.size() << " chart bars, got "
                  << host.bars.size() << '\n';
    return ok;
}

// A chart of half hours with bars from 08:00 to 17:00 around the hours 0930-1600.
// docs/pages/mtf.md: "A bar outside the hours belongs to no day: `time("D")` is na there, and the
// first bar inside them again begins the day that opened in between." Monday the 21st is off and
// trades all the same: Tuesday's day opens there at 09:30, and the week before ends there, since
// time_close is the next period's opening on such a chart. Wednesday the 23rd is off and has bars
// behind the close alone, so Thursday opens at its own 09:30. The list of all trading days has
// Tuesday from Monday on, by the same page "a trading day that begins on a holiday and ends on
// the next date". It holds the night in between, too, whose bars are left out there.
struct Reader final : source::PineStrategyHost {
    struct Look {
        Stamp open, day, week_end;
        bool new_day;
    };
    std::vector<Look> looks;
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto before = looks.empty() ? na<Stamp>() : looks.back().open;
        looks.push_back({bar.timestamp, pine_time(bar.timestamp, "D", "", "", chart, zone, hours),
                         pine_time_close(bar.timestamp, "W", "", "", chart, zone, hours),
                         tf_change(before, bar.timestamp, "D", zone, hours)});
    }
};

std::string text(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = (ms - at(1, 0)) / 60'000;
    const auto clock = std::to_string(10000 + minutes % 1440 / 60 * 100 + minutes % 60).substr(1);
    return "the " + std::to_string(minutes / 1440 + 1) + ". " + clock;
}

bool check_half_hours(bool all_days) {
    const auto opening = [](int date) { return at(date == 22 ? 21 : date, 930); };
    std::vector<Bar> input;
    std::vector<Reader::Look> expected;
    for (const int date : {18, 21, 22, 23, 24})
        for (int minutes = date == 23 ? 960 : 480; minutes < 1020; minutes += 30) {
            if (all_days && (date == 21 ? minutes >= 960 : date == 22 && minutes < 570)) continue;
            const auto open = at(date, minutes / 60 * 100 + minutes % 60);
            input.push_back({10, 10, 10, 10, 1, open});
            const auto day = opening(date);
            const bool inside = minutes >= 570 && minutes < 960;
            expected.push_back({open, inside ? day : na<Stamp>(), at(date == 18 ? 21 : 28, 930), inside && open == day});
        }

    Reader host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0930-1600");
    std::vector<std::pair<Stamp, Stamp>> all;
    for (const int date : {16, 17, 18, 22, 24, 25, 28}) all.emplace_back(opening(date), at(date, 1600));
    bool listed = !all_days || host.set_symbol_calendar(all);
    for (const int date : {20300121, 20300123}) listed = host.add_session_holiday(date) && listed;
    host.run(input.data(), static_cast<int>(input.size()), "30", "30");
    if (!listed || host.last_run_status() || !host.last_error().empty() || host.looks.size() != expected.size()) {
        std::cerr << "NOT COMPARED [half hours, " << told(all_days) << "]: expected " << expected.size()
                  << " bars without an error, got " << host.looks.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto &got = host.looks[i], &want = expected[i];
        // The end of the week is asked where a bar lies in a day.
        const bool same_end = is_na(want.day) || got.week_end == want.week_end;
        if (got.open == want.open && got.day == want.day && got.new_day == want.new_day && same_end) continue;
        std::cerr << "FAIL [half hours, " << told(all_days) << "]: at " << text(want.open) << " expected time(\"D\") "
                  << text(want.day) << ", timeframe.change(\"D\") " << want.new_day << " and time_close(\"W\") "
                  << (is_na(want.day) ? "not asked" : text(want.week_end)) << ", got " << text(got.day) << ", "
                  << got.new_day << " and " << text(got.week_end) << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool all_days : {false, true}) {
        ok &= check_nights(all_days);
        ok &= check_half_hours(all_days);
    }
    return ok ? 0 : 1;
}
