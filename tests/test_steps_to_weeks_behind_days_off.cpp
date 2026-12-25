#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// In hours with a night in front of the day, that night can lie days ahead of its date: behind days off the next date
// opens with the evening in front of them. A list of all trading days says so, and the week or the month that begins
// with the date opens there, too. A run that joins such a bar from daily ones shows the opening by its hours as `time`,
// Friday's evening for a Monday. But time("W") names the list's opening on that bar, and so does a step to it: from the
// bar behind it by `bars_back` or by `timeframe_bars_back`, also of a timeframe shorter than the chart's, and from the
// bar in front of it. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int evening = 900, closes = 825;  // 15:00 and 13:45, in minutes of a date
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// The exchange's clock is eight hours ahead of UTC.
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) { return native_calendar::native_civil_date(date).month; }

// From a Monday on, up to a Friday that ends its week and its month, so the last chart bar is whole. The week of
// 31 March opens behind three days off, and so does June behind two.
constexpr Stamp first_date = on(3, 3), last_date = on(8, 29);
constexpr Stamp off[]{on(3, 26), on(3, 27), on(3, 28), on(5, 29), on(5, 30)};
bool trades(Stamp date) {
    return weekday(date) < 5 && std::find(std::begin(off), std::end(off), date) == std::end(off);
}
Stamp opening(Stamp date) {
    auto before = date - 1;
    while (!trades(before)) --before;
    return at(before, evening);
}

struct Look {
    Stamp itself, before, step, shorter, next, close_before;
};

struct Reader final : source::PineStrategyHost {
    const std::string longer;  // the chart's timeframe
    std::vector<Look> looks;

    explicit Reader(std::string timeframe) : longer(std::move(timeframe)) {
        set_syminfo_type("futures");
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session("1500-0500,0845-1345");
    }
    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        looks.push_back({pine_time(now, longer, "", "", session_timeframe(), syminfo_.timezone, syminfo_.session),
                         pine_time_offset(now, 1, "", "", "", 0, false),
                         pine_time_offset(now, 0, longer, "", "", 1, false),
                         pine_time_offset(now, 0, "60", "", "", 1, false),
                         pine_time_offset(now, 0, longer, "", "", -1, false),
                         pine_time_offset(now, 1, "", "", "", 0, true)});
    }
};

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto minutes = ms / 60'000 + 480, of_day = minutes % 1440;
    const auto date = native_calendar::native_civil_date(minutes / 1440);
    return std::to_string(date.day) + '.' + std::to_string(date.month) + ". " + std::to_string(of_day / 60) + ':'
        + (of_day % 60 < 10 ? "0" : "") + std::to_string(of_day % 60);
}

bool check(const std::string& timeframe) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list, bars;  // the days that trade; the first and the last date of each bar
    for (auto date = first_date; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const auto price = static_cast<double>(rows.size() + 100);
        rows.push_back({price, price, price, price, 1, at(date, 0)});
        list.emplace_back(opening(date), at(date, closes));
        const auto period = [&](Stamp of) { return timeframe == "1W" ? (of + 3) / 7 : Stamp{month_of(of)}; };
        if (bars.empty() || period(date) != period(bars.back().first)) bars.emplace_back(date, date);
        bars.back().second = date;
    }
    const std::string name = "[a chart of " + timeframe + "] ";
    Reader reader(timeframe);
    if (reader.set_symbol_calendar(list)) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", timeframe);
    if (!reader.last_error().empty() || reader.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars.size() << " bars without an error, got "
                  << reader.looks.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < reader.looks.size(); ++bar) {
        const auto& look = reader.looks[bar];
        const auto compare = [&](const char* what, Stamp want, Stamp got) {
            if (want == got) return;
            ok = false;
            std::cerr << "FAIL " << name << "on the bar of " << when(at(bars[bar].first, 0)) << ' ' << what
                      << ": expected " << when(want) << ", got " << when(got) << '\n';
        };
        compare("time() of the chart's timeframe", opening(bars[bar].first), look.itself);
        if (bar > 0) {
            const auto [first, last] = bars[bar - 1];
            compare("time(\"\", bars_back = 1)", opening(first), look.before);
            compare("time(), one of the chart's timeframe back", opening(first), look.step);
            compare("time(\"60\"), one back", opening(first), look.shorter);
            compare("time_close(\"\", bars_back = 1)", at(last, closes), look.close_before);
        }
        // Behind the data the hours and the list say it, and this list ends with them.
        if (bar + 1 < bars.size())
            compare("time(), one of the chart's timeframe ahead", opening(bars[bar + 1].first), look.next);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* timeframe : {"1W", "1M"}) ok = check(timeframe) && ok;
    return ok ? 0 : 1;
}
