#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The week and the month of a bar are those of its trading date. On hours with a night and a day
// part, a night belongs to the day part behind it, on whatever date that trades. The run's list
// comes before that: a date that it lists with its evening alone is a trading day of its own, and
// the next week or month begins behind the days off. Where that evening is a Friday's, its date is
// Monday, and it is all that this week has. A night in front of a day off still counts for the day
// behind it, whether the day off is listed or not, and so does an evening that the hours of a date
// name days ahead. A date with hours of its own opens its week and its month with these hours, also
// when a bar comes before them, and a requested week or month leaves this bar out. A live run says
// the same as the one over all bars, and so does one that has the exchange's daily bars, also on
// the bars of a last night, behind which no bar has come yet.
//
// Recorded on TradingView: with an evening alone in front of several days off,
// timeframe.change("1W") is false on that evening and true on the first bar behind the days off.
// Its date lay in the week of the days before. That of a Friday's evening follows from the same
// rule and has no recording. The dates, the hours and the prices here are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;

// A date of 2030 in days since 1970, and an instant in UTC. 1 April is a Monday.
constexpr std::int64_t date_of(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp at(int month, int day, int hours) { return (date_of(month, day) * 24 + hours) * hour; }

// A trading date, and the stretches in which it trades: none on a day off.
struct Day {
    std::int64_t date;
    std::vector<std::pair<Stamp, Stamp>> trades;
    Stamp opens = 0;  // by its own hours, where a bar comes before them
};

struct Market {
    const char* name;
    std::vector<Day> unusual;                       // the dates that don't have the usual hours
    std::vector<int> off;                           // what the run lists: days off
    std::vector<std::pair<int, const char*>> own;  // and dates with hours of their own
};

// The trading days from 1 April to 10 June. The night of a date is the evening of the weekday
// before it, from 18:00 to 02:00, and its day part goes from 09:00 to 11:00.
std::vector<Day> days_of(const Market& market) {
    std::vector<Day> days;
    for (auto date = date_of(4, 1); date <= date_of(6, 10); ++date) {
        const auto weekday = (date + 3) % 7;  // 0 is Monday, and 1 January 1970 was a Thursday
        const auto unusual = std::find_if(market.unusual.begin(), market.unusual.end(),
                                          [date](const Day& day) { return day.date == date; });
        if (unusual != market.unusual.end()) {
            if (!unusual->trades.empty()) days.push_back(*unusual);
            continue;
        }
        if (weekday > 4) continue;
        const auto midnight = date * 24 * hour;
        const auto evening = midnight - (weekday ? 6 : 54) * hour;  // Monday's is Friday's: 3 * 24 - 18
        days.push_back({date, {{evening, evening + 8 * hour}, {midnight + 9 * hour, midnight + 11 * hour}}});
    }
    return days;
}

// What a script reads on one bar.
struct Look {
    Stamp bar, date, new_day, new_week, new_month, week, week_end, month;
};
constexpr std::pair<const char*, Stamp Look::*> readings[]{
    {"time_tradingday", &Look::date},
    {"timeframe.change(\"D\")", &Look::new_day},
    {"timeframe.change(\"W\")", &Look::new_week},
    {"timeframe.change(\"M\")", &Look::new_month},
    {"time(\"W\")", &Look::week},
    {"time_close(\"W\")", &Look::week_end},
    {"time(\"M\")", &Look::month}};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Look> looks;
    // The requested days, weeks and months: when each opens, and how many bars it holds.
    std::vector<std::pair<Stamp, int>> requested[3];

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1800-0200,0900-1100:23456");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int site = 0;
        for (const char* timeframe : {"D", "W", "M"})
            register_security_eval(site++, timeframe, input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) requested[site].emplace_back(bar.timestamp, static_cast<int>(bar.volume));
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto t = bar.timestamp;
        const auto changes = [&](const char* timeframe) -> Stamp {
            return !looks.empty() && tf_change(looks.back().bar, t, timeframe, zone, hours);
        };
        looks.push_back({t, pine_time_tradingday_calendar(t), changes("D"), changes("W"), changes("M"),
                         pine_time(t, "W", "", "", chart, zone, hours),
                         pine_time_close(t, "W", "", "", chart, zone, hours),
                         pine_time(t, "M", "", "", chart, zone, hours)});
    }
};

std::string written(const std::vector<std::pair<Stamp, int>>& bars) {
    std::string text;
    for (const auto& [time, count] : bars) text += ' ' + std::to_string(time) + '/' + std::to_string(count);
    return text.empty() ? " none" : text;
}

// How the bars come: all at once, live from 24 April on, or all at once beside the exchange's
// daily bars. The chart of these can stop in the night of its last day.
enum class Way { AtOnce, Live, WithDays, ToTheNight };

// A chart of hours up to Monday, 3 June, or up to another date.
bool check(const Market& market, Way way, std::int64_t last = date_of(6, 3)) {
    const bool with_days = way == Way::WithDays || way == Way::ToTheNight;
    const auto days = days_of(market);
    std::vector<Bar> bars, daily;
    std::vector<std::size_t> day_of;
    std::size_t known = 0;
    for (std::size_t d = 0; days[d].date <= last; ++d) {
        daily.push_back({100, 100, 100, 100, 1, days[d].trades.front().first});
        for (const auto& [from, until] : days[d].trades) {
            if (way == Way::ToTheNight && from >= last * 24 * hour) break;  // the last day part
            for (auto t = from; t < until; t += hour) {
                const double price = 100 + static_cast<double>(bars.size() % 40);
                bars.push_back({price, price, price, price, 1, t});
                day_of.push_back(d);
            }
        }
        if (days[d].date <= date_of(4, 23)) known = bars.size();
    }

    Reader host;
    bool ready = true;
    for (const int date : market.off) ready = ready && host.add_session_holiday(date);
    for (const auto& [date, hours] : market.own) ready = ready && host.add_session_correction(date, hours);
    if (with_days)
        ready = ready && host.set_native_security_feed("1D", daily.data(), static_cast<int>(daily.size()));
    if (way == Way::Live) {
        ready = ready && host.stream_begin(bars.data(), static_cast<int>(known), "60", "60");
        for (auto i = known; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else if (ready) {
        host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    }
    const auto name = std::string(market.name) + (way == Way::Live ? ", live"
        : with_days ? ", beside daily bars" : ", all bars at once");
    if (!ready || host.last_run_status() || !host.last_error().empty() || host.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << host.looks.size() << " and '" << host.last_error() << "'\n";
        return false;
    }

    const auto week = [&](std::size_t d) { return (days[d].date + 3) / 7; };
    const auto month = [&](std::size_t d) -> std::int64_t {
        return native_calendar::native_civil_date(days[d].date).month;
    };
    const auto opens = [&](std::size_t d) { return days[d].opens ? days[d].opens : days[d].trades.front().first; };
    // A bar before the hours of its date shows the week and the month of this date. It has no day,
    // so what tells the days apart isn't compared then.
    const bool ahead = std::any_of(days.begin(), days.end(), [](const Day& day) { return day.opens != 0; });
    // Where the week or the month of day `d` opens, and the one behind it.
    const auto opening = [&](std::size_t d, const auto& period) {
        while (d > 0 && period(d - 1) == period(d)) --d;
        return opens(d);
    };
    const auto next_opening = [&](std::size_t d, const auto& period) {
        const auto own = period(d);
        while (d + 1 < days.size() && period(d) == own) ++d;
        return opens(d);
    };
    bool ok = true;
    for (const auto& [what, reading] : readings) {
        if (ahead && reading == &Look::new_day) continue;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto d = day_of[i], before = i ? day_of[i - 1] : d;
            const auto& got = host.looks[i];
            // Behind the last week the chart has no bar, so its end isn't compared.
            const auto week_end = week(d) == week(day_of.back()) ? got.week_end : next_opening(d, week);
            const Look want{bars[i].timestamp, days[d].date * 24 * hour, d != before, week(d) != week(before),
                            month(d) != month(before), opening(d, week), week_end, opening(d, month)};
            if (got.*reading == want.*reading) continue;
            std::cerr << "FAIL " << name << ", " << what << " on the bar at " << want.bar << ": expected "
                      << want.*reading << ", got " << got.*reading << '\n';
            ok = false;
            break;
        }
    }
    if (with_days) return ok;  // there the requests read the daily bars
    // The requested bars. At the end the last day is over, and its week and month are `open`.
    const auto compare = [&](const char* what, const auto& period, const std::vector<std::pair<Stamp, int>>& got,
                             bool open) {
        std::vector<std::pair<Stamp, int>> want;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            if (i == 0 || period(day_of[i]) != period(day_of[i - 1])) want.emplace_back(opening(day_of[i], period), 0);
            // expectation corrected: 42 -> 41 bars in the week with such a bar and 192 -> 191 in the
            // month, because a chart bar that opens outside the hours is in no requested day, week
            // or month (docs/pages/mtf.md).
            if (bars[i].timestamp >= opens(day_of[i])) ++want.back().second;
        }
        if (open) want.pop_back();
        if (got == want) return;
        std::cerr << "FAIL " << name << ", requested " << what << ": expected" << written(want) << ", got"
                  << written(got) << '\n';
        ok = false;
    };
    if (!ahead) compare("days", [](std::size_t d) { return d; }, host.requested[0], false);
    compare("weeks", week, host.requested[1], true);
    compare("months", month, host.requested[2], true);
    return ok;
}
}  // namespace

int main() {
    // The night of Thursday, 25 April, counts for Monday, as Friday is off.
    const std::vector<Day> night_before_a_day_off{
        {date_of(4, 26), {}},
        {date_of(4, 29), {{at(4, 25, 18), at(4, 26, 2)}, {at(4, 29, 9), at(4, 29, 11)}}}};
    // Thursday, 25 April, has its evening alone. The next date that trades is Monday, 6 May,
    // and it has no evening.
    const Market evening_alone{
        "a date with its evening alone",
        {{date_of(4, 25), {{at(4, 24, 18), at(4, 25, 2)}}},
         {date_of(4, 26), {}}, {date_of(4, 29), {}}, {date_of(4, 30), {}}, {date_of(5, 1), {}},
         {date_of(5, 2), {}}, {date_of(5, 3), {}},
         {date_of(5, 6), {{at(5, 6, 9), at(5, 6, 11)}}}},
        {20300426, 20300429, 20300430, 20300501, 20300502, 20300503},
        {{20300425, "1800F-0200"}, {20300506, "0900-1100"}}};
    // The same, but 6 May opens at 10:00 by its hours, and a bar comes at 09:00.
    auto bar_ahead = evening_alone;
    bar_ahead.name = "a bar ahead of a date's own hours";
    bar_ahead.unusual.back().opens = at(5, 6, 10);
    bar_ahead.own.back().second = "1000-1100";
    // Monday, 29 April, has the evening of Friday, 26 April, alone, and the rest of its week is off.
    const Market friday_evening_alone{
        "a Monday with the evening of Friday alone",
        {{date_of(4, 29), {{at(4, 26, 18), at(4, 27, 2)}}},
         {date_of(4, 30), {}}, {date_of(5, 1), {}}, {date_of(5, 2), {}}, {date_of(5, 3), {}},
         {date_of(5, 6), {{at(5, 6, 9), at(5, 6, 11)}}}},
        {20300430, 20300501, 20300502, 20300503},
        {{20300429, "1800F3-0200F2"}, {20300506, "0900-1100"}}};
    bool ok = true;
    for (const auto way : {Way::AtOnce, Way::Live}) {
        ok &= check(evening_alone, way);
        ok &= check(bar_ahead, way);
        ok &= check(friday_evening_alone, way);
    }
    ok &= check(evening_alone, Way::WithDays);
    ok &= check(friday_evening_alone, Way::WithDays);
    // The night of Friday, 31 May, counts for Monday, 3 June, and where the run lists that one as off
    // for Tuesday: for a new week and a new month.
    ok &= check({"a Friday's night at the end", {}, {}, {}}, Way::ToTheNight);
    ok &= check({"a night in front of a listed day off at the end",
                 {{date_of(6, 3), {}},
                  {date_of(6, 4), {{at(5, 31, 18), at(6, 1, 2)}, {at(6, 4, 9), at(6, 4, 11)}}}},
                 {20300603}, {}}, Way::ToTheNight, date_of(6, 4));
    // That night counts for Saturday, 1 June, where this trades as well: its bars show it, although no
    // later one has come. Its week is the old one.
    ok &= check({"a Saturday that trades at the end",
                 {{date_of(6, 1), {{at(5, 31, 18), at(6, 1, 2)}, {at(6, 1, 9), at(6, 1, 11)}}}}, {}, {}},
                Way::WithDays, date_of(6, 1));
    ok &= check({"a night in front of a listed day off", night_before_a_day_off, {20300426}, {}}, Way::AtOnce);
    ok &= check({"a night in front of a day off that no list names", night_before_a_day_off, {}, {}}, Way::AtOnce);
    // Tuesday, 30 April, is off, and the month of May begins on Monday evening.
    ok &= check({"hours that name an evening two days ahead",
                 {{date_of(4, 30), {}},
                  {date_of(5, 1), {{at(4, 29, 18), at(4, 30, 2)}, {at(5, 1, 9), at(5, 1, 11)}}}},
                 {20300430}, {{20300501, "1800F2-0200F,0900-1100"}}}, Way::AtOnce);
    return ok ? 0 : 1;
}
