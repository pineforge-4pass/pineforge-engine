// The close of a week or month whose last trading day is short or off: on an intraday chart where
// the next one opens, on a daily chart with that last trading day. And its opening when its first
// day is off: with the first day that trades.
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;
constexpr Stamp day = 24 * hour;
constexpr Stamp wed = 1'893'542'400'000;  // 2030-01-02 UTC

struct Reader final : source::PineStrategyHost {
    struct Row { Stamp at, weekly_close, monthly_close, week_open, month_open; };
    const char* word = "";  // The session of the calls: none, or "extended".
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        rows.push_back({at, pine_time_close(at, "W", word, "", session_timeframe(), tz, hours),
                        pine_time_close(at, "M", word, "", session_timeframe(), tz, hours),
                        pine_time(at, "W", word, "", session_timeframe(), tz, hours),
                        pine_time(at, "M", word, "", session_timeframe(), tz, hours)});
    }
};

// Dates count through January 2030: 0 is Monday, December 31, and 32 is Friday, February 1.
constexpr Stamp on(int date, int hours, int minutes = 0) {
    return wed + (date - 2) * day + hours * hour + minutes * (hour / 60);
}
constexpr int number(int date) {
    return date < 1 ? 20291231 + date : date < 32 ? 20300100 + date : 20300169 + date;
}

using Days = std::vector<std::pair<Stamp, Stamp>>;

// What a run knows beside its hours, 09:30 to 16:00 from Monday to Friday: a list of short dates,
// which close at 13:00, a list of holidays, the trading days of a calendar, and the dates of its
// daily bars. Some rows have other hours, or other hours of the short dates.
struct Known {
    const char* name;
    std::vector<int> early, off;
    Days days;
    const char* hours = "0930-1600:23456";
    const char* short_hours = "0930-1300";
    std::vector<int> daily = {};
};

// The trading days from December 31 to `last`. A date that 7 divides is a Monday.
Days trading_days(int last, const std::vector<int>& early, const std::vector<int>& off) {
    const auto among = [](const std::vector<int>& dates, int date) {
        return std::find(dates.begin(), dates.end(), date) != dates.end();
    };
    Days days;
    for (int date = 0; date <= last; ++date)
        if (date % 7 < 5 && !among(off, date))
            days.emplace_back(on(date, 9, 30), on(date, among(early, date) ? 13 : 16));
    return days;
}

struct Call {
    const char* text;
    Stamp Reader::Row::*value;
};
constexpr Call week_close{"time_close(\"W\")", &Reader::Row::weekly_close};
constexpr Call month_close{"time_close(\"M\")", &Reader::Row::monthly_close};
constexpr Call week_open{"time(\"W\")", &Reader::Row::week_open};
constexpr Call month_open{"time(\"M\")", &Reader::Row::month_open};

// The calls on a bar at each of these times, or nothing when the run cannot be compared.
std::vector<Reader::Row> rows_on(const Known& known, const char* chart, const std::vector<Stamp>& opens,
                                 const char* word = "") {
    Reader reader;
    reader.word = word;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(known.hours);
    auto* handle = static_cast<BacktestEngine*>(&reader);
    bool taken = known.days.empty() || reader.set_symbol_calendar(known.days);
    // "extended" stands for the hours of the chart itself.
    if (*word) taken = strategy_set_syminfo_string(handle, "extended_hours", known.hours) == 0 && taken;
    for (const int early : known.early)
        taken = strategy_add_syminfo_session_correction(handle, number(early), known.short_hours) == 0 && taken;
    for (const int off : known.off)
        taken = strategy_add_syminfo_session_holiday(handle, number(off)) == 0 && taken;
    std::vector<Bar> bars, daily;
    for (const int date : known.daily) daily.push_back({43, 43, 43, 43, 1, on(date, 9, 30)});
    if (!daily.empty())
        taken = reader.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size())) && taken;
    for (const Stamp open : opens) bars.push_back({43, 43, 43, 43, 1, open});
    reader.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    const auto same_time = [](const Bar& bar, const Reader::Row& row) { return bar.timestamp == row.at; };
    if (taken && !reader.last_run_status() && reader.last_error().empty() && reader.rows.size() == bars.size()
        && std::equal(bars.begin(), bars.end(), reader.rows.begin(), same_time)) return reader.rows;
    std::cerr << known.name << ", chart " << chart << " NOT COMPARED: expected dates taken 1, status 0, "
              << "no error, " << bars.size() << " bars from " << bars.front().timestamp << "; got " << taken
              << ", " << reader.last_run_status() << ", '" << reader.last_error() << "', "
              << reader.rows.size() << " bars\n";
    return {};
}

// What the call gives on the bar of `date`. With `later` that date has a bar, too.
bool gives(const Known& known, const char* chart, const Call& call, int date, Stamp want, int later = 0) {
    std::vector<Stamp> opens{on(date, 9, 30)};
    if (later) opens.push_back(on(later, 9, 30));
    const auto rows = rows_on(known, chart, opens);
    if (rows.empty()) return false;
    const Stamp got = rows[0].*call.value;
    if (got == want) return true;
    std::cerr << known.name << ", chart " << chart << " FAIL at " << rows[0].at << ": expected "
              << call.text << ' ' << want << ", got " << got << '\n';
    return false;
}

// On this 15-minute chart every week opens with a bar of the run, and the week before closes there.
// "extended" says so, too.
bool weeks_join(const Known& known, const std::vector<Stamp>& bars, int count) {
    bool hold = true;
    for (const char* word : {"", "extended"}) {
        const auto rows = rows_on(known, "15", bars, word);
        int weeks = 0;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            const auto& before = rows[i ? i - 1 : 0];
            const bool opens = !i || row.week_open != before.week_open;
            weeks += opens;
            if (opens ? row.week_open == row.at && (!i || before.weekly_close == row.at)
                      : row.weekly_close == before.weekly_close) continue;
            std::cerr << known.name << ", session '" << word << "' FAIL at " << row.at << ": time(\"W\") "
                      << row.week_open << ", time_close(\"W\") " << row.weekly_close << ", on the bar before "
                      << before.week_open << " and " << before.weekly_close << '\n';
            hold = false;
        }
        if (weeks == count) continue;
        std::cerr << known.name << ", session '" << word << "' FAIL: expected " << count << " weeks, got "
                  << weeks << '\n';
        hold = false;
    }
    return hold;
}

bool weeks_in_a_row() {
    // Monday, January 7, and Monday and Tuesday, the 21st and 22nd, are off by the list, but the
    // 22nd is traded all the same.
    const Known list{"five weeks, by the list", {}, {7, 21, 22}, {}};
    std::vector<Stamp> mornings;
    for (const int date : {0,  1,  2,  3,  4,  8,  9,  10, 11, 14, 15, 16,
                           17, 18, 22, 23, 24, 25, 28, 29, 30, 31, 32})
        mornings.push_back(on(date, 9, 30));
    // An evening counts for the next day part that trades. With Monday, January 7, off, the one of
    // Friday, January 4, counts for Tuesday: it opens that week, and the week before closes there.
    const Known legs{"an evening before a Monday off", {}, {7}, {}, "1700-0300,0930-1600:23456"};
    const std::vector<Stamp> both_parts{on(-3, 17), on(0, 9, 30), on(4, 9, 30), on(4, 17),
                                        on(8, 9, 30), on(11, 9, 30), on(11, 17), on(14, 9, 30)};
    const bool hold = weeks_join(list, mornings, 5);
    return weeks_join(legs, both_parts, 3) && hold;
}

bool opens_and_closes() {
    // The week from December 31 ends on Friday, January 4, and the next one opens on Monday,
    // January 7. January ends on Thursday, the 31st, and February opens on Friday, the 1st.
    constexpr Stamp monday = on(7, 9, 30), february = on(32, 9, 30);
    const Known hours{"hours alone", {}, {}, {}};
    const Known list{"short last days, by the list", {4, 31}, {}, {}};
    const Known dated{"short last days, in the calendar", {}, {}, trading_days(35, {4, 31}, {})};
    const Known both{"short last days, in both", {4, 31}, {}, trading_days(35, {4, 31}, {})};
    const Known off{"last days off, by the list", {}, {4, 31}, {}};
    const Known ended{"calendar to January 30, January 31 off", {}, {31}, trading_days(30, {}, {})};

    // Here the first day of the next one is off, too: Monday, January 7, and January 1 after
    // December. Recorded on TradingView: every week and every month opens with the first bar of its
    // first day that trades, and the one before it closes there. After a Monday off a night session
    // opens the week on that Monday evening. A calendar and a list give the same.
    constexpr Stamp tuesday = on(8, 9, 30), second = on(2, 9, 30);
    const Known next_off{"next first days off, by the list", {}, {1, 7}, {}};
    const Known list_next_off{"short last and next first days off, by the list", {0, 4}, {1, 7}, {}};
    const Known dated_next_off{"short last and next first days off, in the calendar", {}, {},
                               trading_days(10, {0, 4}, {1, 7})};
    const Known both_next_off{"short last and next first days off, in both", {0, 4}, {1, 7},
                              trading_days(10, {0, 4}, {1, 7})};
    const Known ended_next_off{"calendar to January 4, January 7 off", {}, {7}, trading_days(4, {}, {})};
    const Known two_off{"January 7 and 8 off, by the list", {}, {7, 8}, {}};
    const Known night_off{"January 7 off, hours from 17:00", {}, {7}, {}, "1700-1600:23456"};
    const Known late_night_off{"January 7 off, hours from 18:00", {}, {7}, {}, "1800-1700:23456"};
    const Known late_night_short{"short days and January 1 off, hours from 18:00", {0, 7, 31}, {1}, {},
                                 "1800-1700:23456", "1800-1300"};
    const Known legs_ended{"calendar to December 31, January 7 off, a night and a day leg", {}, {7},
                           trading_days(0, {}, {}), "1700-0300,0930-1600:23456"};
    const Known legs_off{"January 7 off, a night and a day leg", {}, {7}, {}, "1700-0300,0930-1600:23456"};
    const Known fed{"daily bars from January 2, January 1 off", {}, {1}, {}, "0930-1600:23456",
                    "0930-1300", {2, 3, 4}};
    const Known first_late{"January 7 from 11:00, by the list", {7}, {}, {}, "0930-1600:23456", "1100-1600"};
    const Known first_short{"January 7 short, by the list", {7}, {}, {}};
    const Known first_held{"January 7 in the calendar, off by the list", {}, {7}, trading_days(10, {}, {})};

    // Recorded on TradingView: on an intraday chart a week or month closes where the next one
    // opens, also after a short last day, and on a daily chart with its last trading day, a short
    // day at its own close; made-up dates and prices.
    const struct {
        const Known& known;
        const char* chart;
        const Call& call;
        int date;
        Stamp want;
    } rows[] = {
        {list, "15", week_close, 4, monday},
        {list, "15", month_close, 31, february},
        {list, "D", week_close, 4, on(4, 13)},
        {list, "D", month_close, 31, on(31, 13)},
        {dated, "15", week_close, 4, monday},
        {dated, "15", month_close, 31, february},
        {dated, "D", week_close, 4, on(4, 13)},
        {dated, "D", month_close, 31, on(31, 13)},

        {hours, "15", week_close, 4, monday},
        {hours, "15", month_close, 31, february},
        {off, "15", week_close, 3, monday},
        {off, "15", month_close, 30, february},
        {both, "15", week_close, 4, monday},
        {both, "15", month_close, 31, february},
        {ended, "15", month_close, 30, february},

        {next_off, "15", week_close, 4, tuesday},
        {next_off, "15", month_close, 0, second},
        {list_next_off, "15", week_close, 4, tuesday},
        {list_next_off, "15", month_close, 0, second},
        {dated_next_off, "15", week_close, 4, tuesday},
        {dated_next_off, "15", month_close, 0, second},
        {both_next_off, "15", week_close, 4, tuesday},
        {both_next_off, "15", month_close, 0, second},
        {ended_next_off, "15", week_close, 4, tuesday},

        {next_off, "15", week_open, 8, tuesday},
        {next_off, "15", month_open, 2, second},
        {next_off, "D", week_open, 8, tuesday},
        {next_off, "D", month_open, 2, second},
        // expectation corrected: Monday -> Tuesday, because a weekly or monthly bar opens with the
        // first day that trades, too, as recorded.
        {next_off, "W", week_open, 8, tuesday},
        {next_off, "M", month_open, 2, second},
        {dated_next_off, "15", week_open, 8, tuesday},
        {dated_next_off, "15", month_open, 2, second},
        {two_off, "15", week_open, 9, on(9, 9, 30)},
        {two_off, "15", week_close, 4, on(9, 9, 30)},
        {first_late, "15", week_open, 8, on(7, 11)},
        {first_late, "15", week_close, 4, on(7, 11)},
        {night_off, "15", week_open, 8, on(7, 17)},
        {night_off, "15", week_close, 4, on(7, 17)},
        // expectation corrected in these rows and the two below: 17:00 -> 18:00, because the day
        // begins where its hours begin.
        {late_night_off, "15", week_open, 8, on(7, 18)},
        {late_night_off, "15", week_close, 4, on(7, 18)},
        {late_night_short, "15", month_open, 2, on(1, 18)},
        {late_night_short, "15", month_close, 0, on(1, 18)},
        {late_night_short, "15", month_close, 31, on(31, 18)},
        // The list also answers behind the end of a calendar and before the first daily bar.
        {legs_ended, "15", week_open, 8, on(7, 17)},
        {legs_ended, "15", week_close, 4, on(7, 17)},
        {fed, "15", month_open, 2, second},
        // An evening counts for the next day part that trades. No bar shows that the one of Friday,
        // January 4, trades, so the one before Tuesday's day part opens the week.
        {legs_off, "15", week_open, 8, on(7, 17)},
        {legs_off, "15", week_close, 4, on(7, 17)},

        // A short last day moves no opening: this week began on December 31, this month on January 1.
        {list, "15", week_open, 4, on(0, 9, 30)},
        {list, "15", month_open, 31, on(1, 9, 30)},
        // Neither does a first day that only closes early, and a calendar that holds the day keeps
        // its answer.
        {first_short, "15", week_open, 8, monday},
        {late_night_short, "15", week_open, 8, on(6, 18)},
        {late_night_short, "15", week_close, 4, on(6, 18)},
        {first_held, "15", week_open, 8, monday},
        {first_held, "15", week_close, 4, monday},
        // A run without a list cannot know, so it keeps the scheduled day, as 1.16.0 does.
        {hours, "15", week_open, 8, monday},
    };
    // Trading on a listed holiday belongs to the next trading day and opens it, as recorded. So the
    // bar on Friday, January 4, opens the week of Monday, January 7, and the week before closes there.
    // With January 7 and 8 off the bar on the 8th does the same for the week of the 9th.
    bool hold = gives(off, "15", week_close, 3, on(4, 9, 30), 4);
    hold = gives(two_off, "15", week_open, 8, on(8, 9, 30)) && hold;
    hold = gives(two_off, "15", week_close, 4, on(8, 9, 30), 8) && hold;
    for (const auto& row : rows)
        hold = gives(row.known, row.chart, row.call, row.date, row.want) && hold;
    return hold;
}
}  // namespace

int main() {
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600:23456");
    const int rc = strategy_add_syminfo_session_correction(
        static_cast<pineforge::BacktestEngine*>(&reader), 20300104, "0930-1300");
    if (rc != 0) {
        std::cerr << "NOT COMPARED: expected correction result 0, got " << rc << '\n';
        return 1;
    }
    constexpr Stamp first = wed + 9 * hour + hour / 2;
    pineforge::Bar bars[] = {{43, 43, 43, 43, 1, first}, {44, 44, 44, 44, 1, first + 7 * day}};
    reader.run(bars, 2, "D", "D");
    if (reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != 2) {
        std::cerr << "NOT COMPARED: expected status 0, no error, 2 bars; got "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.rows.size() << " bars\n";
        return 1;
    }
    for (std::size_t i = 0; i < reader.rows.size(); ++i) {
        if (reader.rows[i].at != bars[i].timestamp) {
            std::cerr << "NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << reader.rows[i].at << '\n';
            return 1;
        }
    }

    // Daily chart: a week closes with its last trading day, a short one at its own close; made-up
    // dates and prices
    constexpr Stamp want[] = {wed + 2 * day + 13 * hour, wed + 9 * day + 16 * hour};
    bool failed = !opens_and_closes();
    failed = !weeks_in_a_row() || failed;
    for (std::size_t i = 0; i < reader.rows.size(); ++i) {
        if (reader.rows[i].weekly_close != want[i]) {
            std::cerr << "FAIL at " << reader.rows[i].at << ": expected time_close(\"W\") "
                      << want[i] << ", got " << reader.rows[i].weekly_close << '\n';
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
