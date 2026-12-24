#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

// What a script reads of its week and its month where the exchange's daily file
// (strategy_set_native_security_feed) ends with the chart or before it:
//
//   time("W")   time_close("W")   time_close("M")   timeframe.change("W")
//
// On a chart within the day a week and a month close where the next one opens. That goes for the last
// one, too, whose end no day on file shows. With a night apart from the day the next week opens on
// Friday's evening, and so does March here, since February ends on a Sunday. With bars_back the close is
// that of the earlier bar's week.
// "Trading on a day that is off counts for the next trading day" (docs/pages/timeframes.md). So a Friday
// that the run lists as off, and that trades all the same, opens the next week.
// The night in front of such a Friday does so, too, if the data hold it. Where they end ahead of it no row shows
// that it trades, and the next week opens on Friday's evening, as recorded on TradingView for a week behind days
// off without such a night. The file can go on behind the Friday then, with stamps that carry only the date.
// On a chart of days a week and a month end with their last trading day. The file shows which one that
// is. Behind the file only later rows could, and they come after the bar that asks. There the usual
// hours say it.
// So does time_close("D") with bars_back = -1 on the chart's last bar. With a night apart the next bar comes
// on Friday's evening, which trades for Monday: that day closes on Monday, and none does on the Saturday.
// The markets and their dates are made up. (A live run takes no bars of the exchange.)

namespace {
using namespace pineforge;
using Time = std::int64_t;

constexpr Time hour = 3'600'000, day = 24 * hour;

// A date of 2027 in days since 1970. 1 February is a Monday, and so is 1 March.
constexpr Time on(int month, int number) { return native_calendar::native_civil_days(2027, month, number); }
constexpr Time weekday(Time date) { return (date - on(2, 1)) % 7; }  // from Monday, 0
Time week_of(Time date) { return (date - on(2, 1)) / 7; }
Time month_of(Time date) { return native_calendar::native_civil_date(date).month; }
using Period = Time (*)(Time);

struct Row {
    const char* name;
    bool night;         // a night apart from the day, else the day alone
    Time file, chart;   // the last trading date of each
    bool days = false;  // a chart of days made of hourly rows, else one of hours
    Time off = 0;       // a Friday off
    bool told = false;  // the run lists it, and it trades all the same. Else it has no row
    bool dates = false;  // the file stamps its days at midnight, else at their opening
};
constexpr Row rows[]{
    {"the day alone, the file ends with the chart", false, on(2, 26), on(2, 26)},
    {"the day alone, the file ends a week before", false, on(2, 19), on(2, 26)},
    {"the day alone, the file ends inside the last week", false, on(2, 23), on(2, 26)},
    {"a night apart, the file ends with the chart", true, on(2, 26), on(2, 26)},
    {"a night apart, the file ends a week before", true, on(2, 19), on(2, 26)},
    {"a night apart, the file ends inside the last week", true, on(2, 23), on(2, 26)},
    {"the day alone, a listed Friday trades behind the file", false, on(2, 18), on(2, 22), false, on(2, 19), true},
    {"the day alone, a listed Friday trades in its last bar", false, on(2, 22), on(2, 22), false, on(2, 19), true},
    {"a night apart, a listed Friday trades behind the file", true, on(2, 18), on(2, 22), false, on(2, 19), true},
    {"a night apart, a listed Friday trades in its last bar", true, on(2, 22), on(2, 22), false, on(2, 19), true},
    {"a night apart, the data end ahead of a listed Friday", true, on(2, 18), on(2, 18), false, on(2, 19), true},
    {"the same, the file ends a week before", true, on(2, 11), on(2, 18), false, on(2, 19), true},
    {"the same, the file goes on behind it", true, on(2, 24), on(2, 18), false, on(2, 19), true, true},
    {"a chart of days, a Friday is off behind the file", false, on(2, 17), on(2, 22), true, on(2, 19)},
    {"a chart of days, a Friday is off in the file", false, on(2, 22), on(2, 22), true, on(2, 19)},
    {"a chart of days, the month's last Friday is off behind the file", false, on(2, 25), on(3, 1), true, on(2, 26)},
};

// A trading date and the hours that count for it: when each stretch begins and ends.
struct Day {
    Time date;
    std::vector<std::pair<Time, Time>> trades;
    Time opens() const { return trades.front().first; }
    Time closes() const { return trades.back().second; }
};

// From Monday, 8 February, on, and more of them than the chart has: up to the first of the next month. What trades
// on the day off behind the chart's last bar counts for nothing yet.
std::vector<Day> days_of(const Row& row) {
    std::vector<Day> days;
    std::vector<std::pair<Time, Time>> trades;
    for (Time date = on(2, 8); date <= row.chart + 40; ++date) {
        if (weekday(date) > 4 || (date == row.off && (!row.told || date > row.chart))) continue;
        if (row.night) {
            const Time evening = (date - (weekday(date) ? 1 : 3)) * day + 17 * hour;  // Monday's is Friday's
            trades.emplace_back(evening, evening + 8 * hour);
        }
        trades.emplace_back(date * day + 9 * hour, date * day + 15 * hour);
        if (date == row.off) continue;  // it counts for the next one
        days.push_back({date, trades});
        trades.clear();
    }
    return days;
}

struct Look {
    Time week, week_end, month_end, earlier_week_end, next_day_end, new_week;
};

struct Reader final : source::PineStrategyHost {
    std::vector<Look> looks;

    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto now = bar.timestamp;
        const auto close = [&](const char* timeframe) {
            return pine_time_close(now, timeframe, "", "", chart, zone, hours);
        };
        looks.push_back({pine_time(now, "W", "", "", chart, zone, hours), close("W"), close("M"),
                         pine_time_offset(now, 2, "W", "", "", 0, true),
                         pine_time_offset(now, -1, "D", "", "", 0, true),
                         !looks.empty() && tf_change(before_, now, "W", zone, hours)});
        before_ = now;
    }

private:
    Time before_ = 0;
};

bool check(const Row& row) {
    const auto days = days_of(row);
    std::vector<Bar> input, file;
    std::vector<std::size_t> day_at;  // the trading day of each chart bar
    for (std::size_t d = 0; days[d].date <= std::max(row.chart, row.file); ++d) {
        const double price = 100 + static_cast<double>(d);
        for (const auto& [from, until] : days[d].trades) {
            if (days[d].date > row.chart) break;
            for (auto at = from; at < until; at += hour) {
                input.push_back({price, price, price, price, 1, at});
                if (!row.days || at == days[d].opens()) day_at.push_back(d);
            }
        }
        if (days[d].date > row.file) continue;
        file.push_back({price, price, price, price, 1, row.dates ? days[d].date * day : days[d].opens()});
    }

    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(row.night ? "1700-0100,0900-1500" : "0900-1500");
    reader.set_syminfo_type(row.night ? "futures" : "stock");
    const auto off = native_calendar::native_civil_date(row.off);
    const bool ready = reader.set_native_security_feed("1D", file.data(), static_cast<int>(file.size()))
        && (!row.told || reader.add_session_holiday(static_cast<int>(off.year * 10000 + off.month * 100 + off.day)));
    if (ready) reader.run(input.data(), static_cast<int>(input.size()), "60", row.days ? "1D" : "60");
    const auto& looks = reader.looks;
    if (!ready || !reader.last_error().empty() || looks.size() != day_at.size()) {
        std::cerr << "NOT COMPARED " << row.name << ": expected " << day_at.size()
                  << " chart bars without an error, got " << looks.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }

    // Where the week or the month of a day opens, and where it ends.
    const auto opening = [&](std::size_t d, Period period) {
        while (d > 0 && period(days[d - 1].date) == period(days[d].date)) --d;
        return days[d].opens();
    };
    const auto end = [&](std::size_t d, Period period) {
        const auto own = period(days[d].date);
        auto next = d;
        while (period(days[next].date) == own) ++next;
        if (!row.days) return days[next].opens();
        if (days[next].date <= row.file) return days[next - 1].closes();
        auto last = days[d].date;
        for (auto date = last; period(date) == own; ++date)
            if (weekday(date) < 5) last = date;
        return last * day + 15 * hour;
    };
    bool ok = true;
    const auto compare = [&](const char* what, const auto& got, const auto& want) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t i = 0; i < day_at.size(); ++i)
            if (got(i) != want(i) && !wrong++) first = i;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL " << row.name << ", " << what << " on " << wrong << " of " << day_at.size()
                  << " chart bars, first bar " << first << ": expected " << want(first) << ", got " << got(first)
                  << '\n';
    };
    using Index = std::size_t;
    compare("time(\"W\")", [&](Index i) { return looks[i].week; },
            [&](Index i) { return opening(day_at[i], week_of); });
    compare("time_close(\"W\")", [&](Index i) { return looks[i].week_end; },
            [&](Index i) { return end(day_at[i], week_of); });
    compare("time_close(\"M\")", [&](Index i) { return looks[i].month_end; },
            [&](Index i) { return end(day_at[i], month_of); });
    compare("time_close(\"W\") two bars back", [&](Index i) { return i < 2 ? 0 : looks[i].earlier_week_end; },
            [&](Index i) { return i < 2 ? 0 : end(day_at[i - 2], week_of); });
    compare("time_close(\"D\") one bar ahead", [&](Index i) { return looks[i].next_day_end; },
            [&](Index i) { return days[i + 1 < day_at.size() ? day_at[i + 1] : day_at[i] + 1].closes(); });
    compare("timeframe.change(\"W\")", [&](Index i) { return looks[i].new_week; },
            [&](Index i) -> Time { return i > 0 && opening(day_at[i], week_of) != opening(day_at[i - 1], week_of); });
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok = check(row) && ok;
    return ok ? 0 : 1;
}
