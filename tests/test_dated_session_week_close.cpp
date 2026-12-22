// The close of a week or month whose last trading day is short or off: on an intraday chart where
// the next one opens, on a daily chart with that last trading day.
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
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        rows.push_back({at, pine_time_close(at, "W", "", "", session_timeframe(), tz, hours),
                        pine_time_close(at, "M", "", "", session_timeframe(), tz, hours),
                        pine_time(at, "W", "", "", session_timeframe(), tz, hours),
                        pine_time(at, "M", "", "", session_timeframe(), tz, hours)});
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

// What a run knows beside its hours, 09:30 to 16:00 from Monday to Friday: a list of dates that
// close at 13:00, a list of holidays, and the trading days of a calendar.
struct Known {
    const char* name;
    std::vector<int> early, off;
    Days days;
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

// What the call gives on the bar that opens `date`. With `later` that date has a bar, too.
bool gives(const Known& known, const char* chart, const Call& call, int date, Stamp want, int later = 0) {
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("0930-1600:23456");
    auto* handle = static_cast<BacktestEngine*>(&reader);
    bool taken = known.days.empty() || reader.set_symbol_calendar(known.days);
    for (const int early : known.early)
        taken = strategy_add_syminfo_session_correction(handle, number(early), "0930-1300") == 0 && taken;
    for (const int off : known.off)
        taken = strategy_add_syminfo_session_holiday(handle, number(off)) == 0 && taken;
    const Bar bars[] = {{43, 43, 43, 43, 1, on(date, 9, 30)}, {44, 44, 44, 44, 1, on(later, 9, 30)}};
    const Bar& bar = bars[0];
    const std::size_t count = later ? 2 : 1;
    reader.run(bars, static_cast<int>(count), chart, chart);
    if (!taken || reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != count
        || reader.rows[0].at != bar.timestamp) {
        std::cerr << known.name << ", chart " << chart << " NOT COMPARED: expected dates taken 1, status 0, "
                  << "no error, " << count << " bars from " << bar.timestamp << "; got " << taken << ", "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.rows.size() << " bars\n";
        return false;
    }
    const Stamp got = reader.rows[0].*call.value;
    if (got == want) return true;
    std::cerr << known.name << ", chart " << chart << " FAIL at " << bar.timestamp << ": expected "
              << call.text << ' ' << want << ", got " << got << '\n';
    return false;
}

bool closes_by_chart() {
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
    // December. A calendar holds the day that opens it instead, and a list by hours names the first
    // one that takes place. Recorded on TradingView, holiday Mondays and January 1 among them: every
    // week and month opens with its first day that trades, and the one before it closes there.
    constexpr Stamp dated_week = on(8, 9, 30), dated_month = on(2, 9, 30);
    constexpr Stamp listed_week = on(8, 9, 30), listed_month = on(2, 9, 30);
    const Known next_off{"next first days off, by the list", {}, {1, 7}, {}};
    const Known list_next_off{"short last and next first days off, by the list", {0, 4}, {1, 7}, {}};
    const Known dated_next_off{"short last and next first days off, in the calendar", {}, {},
                               trading_days(10, {0, 4}, {1, 7})};
    const Known both_next_off{"short last and next first days off, in both", {0, 4}, {1, 7},
                              trading_days(10, {0, 4}, {1, 7})};
    const Known ended_next_off{"calendar to January 4, January 7 off", {}, {7}, trading_days(4, {}, {})};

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

        {next_off, "15", week_close, 4, listed_week},
        {next_off, "15", month_close, 0, listed_month},
        {list_next_off, "15", week_close, 4, listed_week},
        {list_next_off, "15", month_close, 0, listed_month},
        {dated_next_off, "15", week_close, 4, dated_week},
        {dated_next_off, "15", month_close, 0, dated_month},
        {both_next_off, "15", week_close, 4, dated_week},
        {both_next_off, "15", month_close, 0, dated_month},
        {ended_next_off, "15", week_close, 4, listed_week},

        // A short last day moves no opening: this week began on December 31, this month on January 1.
        {list, "15", week_open, 4, on(0, 9, 30)},
        {list, "15", month_open, 31, on(1, 9, 30)},
    };
    // Trading on a listed holiday belongs to the next trading day and opens it, as recorded. So the
    // bar on Friday, January 4, opens the week of Monday, January 7, and the week before closes there.
    bool hold = gives(off, "15", week_close, 3, on(4, 9, 30), 4);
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
    bool failed = !closes_by_chart();
    for (std::size_t i = 0; i < reader.rows.size(); ++i) {
        if (reader.rows[i].weekly_close != want[i]) {
            std::cerr << "FAIL at " << reader.rows[i].at << ": expected time_close(\"W\") "
                      << want[i] << ", got " << reader.rows[i].weekly_close << '\n';
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
