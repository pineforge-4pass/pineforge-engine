#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// "An exchange that joins a holiday with the next trading date, as many do for futures, has one bar for both"
// (docs/pages/timeframes.md). A run knows the holiday by its date, or by the list of all trading days, which has one
// day for the two dates. A live run on the exchange's daily bars takes this bar and those behind it, for "a confirmed
// bar is missing only where the session and the run's lists of days off, of short days and of all trading days have
// one" (docs/pages/streaming.md). The bars can be stamped at their opening. "A daily bar stamped at midnight, by the
// exchange's clock or in UTC, is the bar of that date" (the same page). So it is on a chart of these days, and on one
// of two days, of three or of a week that the run joins from them. Each bar of the chart has the date of its last day.
// Where a trading day is really missing, the run still stops. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Dates = std::vector<Stamp>;  // in days from 1970

constexpr Stamp hour = 3'600'000, day_length = 24 * hour;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// Thursday the 27th of November is off, and Friday's bar holds both dates.
constexpr Stamp day_off = on(11, 27), friday = on(11, 28), wednesday = on(11, 26);

// From a Monday on, with 218 weekdays of the year ahead of it. The live bars begin two weeks later.
constexpr std::size_t weekdays_before = 218, known = 10;
Dates dates_until(Stamp last) {
    Dates dates;
    for (auto date = on(11, 3); date <= last; ++date)
        if ((date + 3) % 7 < 5 && date != day_off) dates.push_back(date);
    return dates;
}

// Both trade at the same time: from 23:00 to 22:00 in UTC, and on this Friday until 18:15.
struct Market {
    const char *hours, *zone;
    int behind;  // UTC, in hours
};
constexpr Market markets[]{{"1800-1700", "America/New_York", 5}, {"1700-1600", "America/Chicago", 6}};
constexpr Stamp opens(Stamp date) { return (date == friday ? day_off : date) * day_length - hour; }
constexpr Stamp closes(Stamp date) { return date * day_length + (date == friday ? 18 * hour + hour / 4 : 22 * hour); }

enum Stamped { AtTheOpening, AtMidnightUtc, AtMidnight };
constexpr const char* stamp_names[]{"at the opening", "at midnight in UTC", "at midnight"};
enum Told { DayOff, AllDays, Both };
constexpr const char* told_names[]{"told the day off", "told all trading days", "told both"};

struct Scene {
    const Market& market;
    std::string chart;
    Stamped stamped;
    Told told;

    std::string name() const {
        return std::string(market.hours) + ", a chart of " + chart + ", rows " + stamp_names[stamped] + ", "
            + told_names[told];
    }
    std::vector<Bar> rows(const Dates& dates) const {
        std::vector<Bar> rows;
        for (const Stamp date : dates)
            rows.push_back({100, 100, 100, 100, 1, stamped == AtTheOpening ? opens(date)
                : date * day_length + (stamped == AtMidnight ? market.behind * hour : 0)});
        return rows;
    }
};

struct Script final : source::PineStrategyHost {
    Dates bars;  // the date of each bar of the chart
    void on_source_bar(const Bar& bar) override {
        bars.push_back(pine_time_tradingday_calendar(bar.timestamp) / day_length);
    }
    // How many of these rows a live run takes. It has the first ones from the beginning.
    std::size_t takes(const Scene& scene, const std::vector<Bar>& rows) {
        set_syminfo_type("futures");
        set_syminfo_timezone(scene.market.zone);
        set_syminfo_session(scene.market.hours);
        bool ready = scene.told == AllDays || add_session_holiday(20311127);
        std::vector<SessionDates::value_type> days;
        for (const Stamp date : dates_until(on(12, 12))) days.emplace_back(opens(date), closes(date));
        if (scene.told != DayOff) ready = set_symbol_calendar(days) && ready;
        if (!ready || !stream_begin(rows.data(), static_cast<int>(known), "1D", scene.chart)) return 0;
        auto taken = known;
        while (taken < rows.size() && stream_push_bar(rows[taken])) ++taken;
        return taken;
    }
};

// The number of the chart's bar that holds the date at `place`. Weeks begin on Mondays, and days count from the year's
// first weekday.
Stamp bar_of(const std::string& chart, const Dates& dates, std::size_t place) {
    if (chart == "1W") return (dates[place] + 3) / 7;
    return static_cast<Stamp>((weekdays_before + place) / static_cast<std::size_t>(chart[0] - '0'));
}

std::string text(const Dates& dates) {
    std::string all;
    for (const Stamp date : dates) {
        const auto civil = native_calendar::native_civil_date(date);
        all += ' ' + std::to_string(civil.month) + '/' + std::to_string(civil.day);
    }
    return all;
}

bool goes_on(const Scene& scene) {
    // The last date has no row here. It says which bars are over with the row before it.
    auto dates = dates_until(on(12, 3));
    Dates expected;
    for (std::size_t i = 0; i + 1 < dates.size(); ++i)
        if (bar_of(scene.chart, dates, i) != bar_of(scene.chart, dates, i + 1)) expected.push_back(dates[i]);
    // A bar that opened before the first row is none of a chart of several days (docs/pages/streaming.md).
    if (weekdays_before % static_cast<std::size_t>(scene.chart[0] - '0') != 0) expected.erase(expected.begin());
    dates.pop_back();

    const auto rows = scene.rows(dates);
    Script script;
    const auto taken = script.takes(scene, rows);
    if (taken == rows.size() && script.bars == expected) return true;
    std::cerr << "FAIL " << scene.name() << ": expected the bars of" << text(expected) << ", got" << text(script.bars);
    if (taken < rows.size())
        std::cerr << ", and no row of" << text({dates[taken]}) << " is taken: '" << script.last_error() << '\'';
    std::cerr << '\n';
    return false;
}

// The run stops at the row behind the day that is missing.
bool stops(const Scene& scene, Stamp missing) {
    auto dates = dates_until(on(12, 2));
    dates.erase(std::find(dates.begin(), dates.end(), missing));
    const auto behind = static_cast<std::size_t>(std::upper_bound(dates.begin(), dates.end(), missing) - dates.begin());
    Script script;
    const auto taken = script.takes(scene, scene.rows(dates));
    if (taken == behind && script.last_error().find("the first missing bar opens at") != std::string::npos) return true;
    std::cerr << "FAIL " << scene.name() << ", without" << text({missing}) << ": expected the rows ahead of"
              << text({dates[behind]}) << " and a missing bar behind them, got " << taken << " of " << dates.size()
              << " rows, '" << script.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped stamped : {AtTheOpening, AtMidnightUtc, AtMidnight})
            for (const Told told : {DayOff, AllDays, Both}) {
                for (const char* const chart : {"1D", "2D", "3D", "1W"})
                    ok &= goes_on({market, chart, stamped, told});
                for (const Stamp missing : {wednesday, friday}) ok &= stops({market, "1D", stamped, told}, missing);
            }
    return ok ? 0 : 1;
}
