// On a chart of a day or longer, a bar lies in the N-day period that holds its
// opening. A period takes N trading dates, counted from the first one of the year,
// as timeframe.change counts them: time() reads the opening of its first date,
// time_close() the end of the session of its last one. An offset in timeframe bars
// goes N trading dates on for each of them, to the period that holds the date it
// comes to. All prices are made up.
//
// "Of several days, as in `2D`, a weekday without a bar counts there, too"
// (docs/pages/timeframes.md). Where the run joins the chart from shorter rows beside
// the exchange's own daily bars, that file has none of this date either, and the
// bar before it lasts up to the next one. A period that ends with such a date closes
// with the usual hours of the date all the same, as on a chart of these daily bars.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000, day = 24 * hour;

// Days since 1970-01-01.
Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
int year_of(Stamp date) { return static_cast<int>(native_calendar::native_civil_date(date).year); }
bool monday(Stamp date) { return (date % 7 + 10) % 7 == 0; }

struct Market {
    const char* name;
    const char* type;
    const char* hours;
    const char* zone;
    Stamp opens, closes;        // From midnight UTC of the trading date, on every date compared here.
    bool weekends;              // Whether every date trades.
    std::vector<Stamp> off;     // Weekdays without trading.
    Stamp half;                 // The date that ends three hours early, 0 for none.
    bool listed;                // Whether the symbol lists its trading dates one by one.
    std::vector<Stamp> silent;  // Trading dates without a bar.
    const char* chart;          // The chart's timeframe,
    Stamp first;                // the date of its first bar,
    int days;                   // and periods of so many days by their first dates:
    std::vector<Stamp> starts;  // the first one holds that bar, the chart ends before the last one.
    std::vector<Stamp> played = {};  // Days off that have a bar all the same.
};

// The hours behind the word "extended" on a market that opens at 09:30.
constexpr char extended_hours[] = "0400-2000";
constexpr Stamp before_open = 11 * hour / 2, after_close = 4 * hour;

bool holds(const std::vector<Stamp>& dates, Stamp date) {
    return std::find(dates.begin(), dates.end(), date) != dates.end();
}
bool trades(const Market& market, Stamp date) {
    return market.weekends || ((date % 7 + 10) % 7 < 5 && !holds(market.off, date));
}
Stamp opening(const Market& market, Stamp date) { return date * day + market.opens; }
// A bar on a day off belongs to the next trading date, which then begins with it.
Stamp beginning(const Market& market, Stamp date) {
    Stamp first = date;
    for (Stamp before = date - 1; !trades(market, before); --before)
        if (holds(market.played, before)) first = before;
    return opening(market, first);
}
Stamp ending(const Market& market, Stamp date) {
    return date * day + market.closes - (market.half && date == market.half ? 3 * hour : 0);
}

struct Period {
    Stamp first, last;  // Its first and its last trading date.
};
using Periods = std::vector<Period>;

// The rule, from the year before the chart to the year after it.
Periods count_periods(const Market& market, int days) {
    Periods periods;
    for (int year = year_of(market.first) - 1; year <= year_of(market.starts.back()) + 1; ++year) {
        int dates = 0;
        for (Stamp date = on(year, 1, 1); date < on(year + 1, 1, 1); ++date) {
            if (!trades(market, date)) continue;
            if (dates++ % days == 0) periods.push_back({date, date});
            periods.back().last = date;
        }
    }
    return periods;
}

// The last period that has opened by `at`.
Periods::const_iterator holding(const Market& market, const Periods& periods, Stamp at) {
    return std::upper_bound(periods.begin(), periods.end(), at, [&](Stamp ms, const Period& period) {
        return ms < beginning(market, period.first);
    }) - 1;
}

std::vector<Bar> chart_bars(const Market& market) {
    const std::string chart = market.chart;
    const auto pairs = count_periods(market, 2);
    std::vector<Bar> bars;
    for (Stamp date = market.first; date < market.starts.back(); ++date) {
        const bool begins = chart == "1W" ? monday(date)
            : chart == "1D" || holding(market, pairs, opening(market, date))->first == date;
        if (!begins || holds(market.silent, date)
            || (!trades(market, date) && !holds(market.played, date))) continue;
        const double price = 50 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, opening(market, date)});
    }
    return bars;
}

struct Question {
    std::string timeframe;  // Empty for the chart's own.
    int days;
    std::string session;
    int bars_back, periods_back;
};

struct Reader final : source::PineStrategyHost {
    struct Answer {
        Stamp open, close;
    };
    struct Row {
        std::vector<Answer> answers;  // One for each question.
        std::vector<bool> changes;    // Whether timeframe.change is true, for each question with a timeframe.
    };
    std::vector<Question> questions;
    std::vector<Row> rows;
    Stamp previous = 0;

    void on_source_bar(const Bar& bar) override {
        const Stamp at = bar.timestamp;
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        Row row;
        for (const auto& [timeframe, days, session, bars, periods] : questions) {
            if (bars == 0 && periods == 0)
                row.answers.push_back({pine_time(at, timeframe, session, "", session_timeframe(), zone, hours),
                                       pine_time_close(at, timeframe, session, "", session_timeframe(), zone, hours)});
            else
                row.answers.push_back({pine_time_offset(at, bars, timeframe, session, "", periods, false),
                                       pine_time_offset(at, bars, timeframe, session, "", periods, true)});
            row.changes.push_back(!rows.empty() && !timeframe.empty()
                                  && tf_change(previous, at, timeframe, zone, hours));
        }
        rows.push_back(row);
        previous = at;
    }
};

bool set_up(Reader& reader, const Market& market) {
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    reader.set_syminfo_type(market.type);
    bool ready = reader.set_syminfo_string("tickerid", "TEST:A");
    if (market.listed) {
        // A list counts a year only when it begins before that year.
        const Stamp from = on(year_of(market.first) - 1, 1, 1), until = on(year_of(market.starts.back()) + 1, 1, 1);
        std::vector<std::pair<Stamp, Stamp>> dates;
        for (Stamp date = from; date < until; ++date)
            if (trades(market, date)) dates.emplace_back(opening(market, date), ending(market, date));
        return ready && reader.set_symbol_calendar(dates);
    }
    const auto key = [](Stamp of) {
        const auto date = native_calendar::native_civil_date(of);
        return static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
    };
    auto* const handle = static_cast<BacktestEngine*>(&reader);
    for (const Stamp closed : market.off)
        ready = ready && strategy_add_syminfo_session_holiday(handle, key(closed)) == 0;
    // Only a market from 09:30 to 16:00 has such a date.
    if (market.half)
        ready = ready && strategy_add_syminfo_session_correction(handle, key(market.half), "0930-1300") == 0;
    return ready;
}

// How the run gets the bars of the chart: ready made, or joined from rows of half an hour beside the exchange's own
// daily bars. Where that file ends in front of a date without a bar, the rows show the days behind it.
enum class Way { own, joined, ended };
constexpr const char* way_names[]{"", ", joined beside the exchange's days",
                                  ", joined beside days that end before a date without a bar"};

bool check(const Market& market, Way way = Way::own) {
    const auto name = std::string(market.name) + way_names[static_cast<int>(way)];
    Reader reader;
    bool ready = set_up(reader, market);
    constexpr int offsets[][2] = {{0, 0}, {1, 0}, {0, 1}, {0, -1}};
    const int bar_days = std::string(market.chart) == "1W" ? 7 : market.chart[0] - '0';
    const auto ask = [&](const std::string& timeframe, int days, const char* session) {
        for (const auto& [bars, periods] : offsets) {
            // Periods shorter than a bar are not stepped along here.
            if (periods != 0 && days < bar_days) continue;
            reader.questions.push_back({timeframe, days, session, bars, periods});
        }
    };
    for (const int days : {2, 3, 4, 8}) ask(std::to_string(days) + "D", days, "");
    if (std::string(market.chart) == "2D") ask("", 2, "");
    if (std::string(market.hours) == "0930-1600") {
        ready = ready && reader.set_syminfo_string("regular_hours", market.hours)
            && reader.set_syminfo_string("extended_hours", extended_hours);
        for (const char* word : {"regular", "extended"}) {
            ask("8D", 8, word);
            // Two days can end with the short date.
            if (market.half) ask("2D", 2, word);
        }
    }
    const auto bars = chart_bars(market);
    if (way != Way::own) {
        std::vector<Bar> rows, official;
        const Stamp ends = way == Way::ended ? opening(market, market.silent.front()) : bars.back().timestamp + day;
        for (const Bar& bar : bars) {
            if (bar.timestamp < ends) official.push_back(bar);
            for (Stamp at = 0; at < market.closes - market.opens; at += hour / 2) {
                rows.push_back(bar);
                rows.back().timestamp += at;
            }
        }
        ready = ready && reader.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
        if (ready) reader.run(rows.data(), static_cast<int>(rows.size()), "30", market.chart);
    } else if (ready) {
        reader.run(bars.data(), static_cast<int>(bars.size()), market.chart, market.chart);
    }
    if (!ready || reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected setup 1, status 0, no error and " << bars.size()
                  << " bars; got " << ready << ", " << reader.last_run_status() << ", '" << reader.last_error()
                  << "' and " << reader.rows.size() << '\n';
        return false;
    }

    bool ok = true;
    // The table's own dates first: the rule has to give the same ones.
    const auto counted = count_periods(market, market.days);
    auto shown = holding(market, counted, bars.front().timestamp);
    for (const Stamp start : market.starts) {
        if ((shown++)->first == start) continue;
        std::cerr << name << ": the rule misses the period from day " << start << '\n';
        ok = false;
    }
    const auto dates = count_periods(market, 1);
    for (std::size_t q = 0; q < reader.questions.size(); ++q) {
        const auto& asked = reader.questions[q];
        const auto periods = count_periods(market, asked.days);
        const bool extended = asked.session == "extended";
        const auto bars_back = static_cast<std::size_t>(asked.bars_back);
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto held = holding(market, periods, bars[i].timestamp);
            // No bar lies before the chart's first one.
            Stamp open = na<Stamp>(), close = na<Stamp>();
            if (i >= bars_back) {
                // expectation corrected: so many periods from the bar's own -> the period N times so many trading dates
                // from the bar's own date, because TradingView counts dates (recorded on a share's days and weeks).
                // The two part where a year's last period is shorter.
                const auto date = holding(market, dates, bars[i - bars_back].timestamp)
                    - asked.days * asked.periods_back;
                const auto& period = *holding(market, periods, beginning(market, date->first));
                open = beginning(market, period.first) - (extended ? before_open : 0);
                close = ending(market, period.last) + (extended ? after_close : 0);
            }
            const bool change = i > 0 && !asked.timeframe.empty()
                && held != holding(market, periods, bars[i - 1].timestamp);
            const auto& got = reader.rows[i].answers[q];
            const bool changed = reader.rows[i].changes[q];
            if (got.open == open && got.close == close && changed == change) continue;
            std::cerr << name << ", \"" << asked.timeframe << "\", session \"" << asked.session
                      << "\", bars_back " << asked.bars_back << ", timeframe_bars_back " << asked.periods_back
                      << " FAIL at bar " << i << ", " << bars[i].timestamp << ": expected open/close/change "
                      << open << '/' << close << '/' << change << ", got " << got.open << '/' << got.close
                      << '/' << changed << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const char* const york = "America/New_York";
    const Stamp half_past = hour / 2;
    const Market markets[] = {
        {"round the clock", "crypto", "24x7", "UTC", 0, 24 * hour, true, {}, 0, false, {}, "1D",
         on(2017, 8, 17), 8,
         {on(2017, 8, 13), on(2017, 8, 21), on(2017, 8, 29), on(2017, 9, 6), on(2017, 9, 14), on(2017, 9, 22)}},
        {"round the clock, from the evening before", "crypto", "1700-1700:1234567", york, -2 * hour, 22 * hour,
         true, {}, 0, false, {}, "1D", on(2025, 1, 4), 2,
         {on(2025, 1, 3), on(2025, 1, 5), on(2025, 1, 7), on(2025, 1, 9)}},
        {"a future", "futures", "1700-1600", "America/Chicago", -2 * hour, 21 * hour, false,
         {on(2025, 1, 1), on(2025, 1, 20), on(2025, 2, 17), on(2025, 4, 18), on(2025, 5, 26)}, 0, false, {}, "1D",
         on(2025, 4, 1), 8,
         {on(2025, 3, 25), on(2025, 4, 4), on(2025, 4, 16), on(2025, 4, 29), on(2025, 5, 9), on(2025, 5, 21)}},
        {"a metal", "cfd", "1700-1700", york, -3 * hour, 21 * hour, false, {}, 0, false, {on(2025, 4, 18)}, "1D",
         on(2025, 4, 2), 8,
         {on(2025, 4, 1), on(2025, 4, 11), on(2025, 4, 23), on(2025, 5, 5), on(2025, 5, 15), on(2025, 5, 27)}},
        // With a listed day off, a weekday counts without a bar, too.
        {"a share", "stock", "0930-1600", york, 14 * hour + half_past, 21 * hour, false, {on(1968, 7, 4)}, 0, false,
         {on(1968, 2, 12), on(1968, 2, 22)}, "1D", on(1968, 1, 2), 8,
         {on(1968, 1, 1), on(1968, 1, 11), on(1968, 1, 23), on(1968, 2, 2), on(1968, 2, 14), on(1968, 2, 26)}},
        // Over the turn of the year, with an early end, holidays and a long weekend.
        {"a share with listed days", "stock", "0930-1600", york, 14 * hour + half_past, 21 * hour, false,
         {on(2024, 1, 1), on(2024, 1, 15), on(2024, 2, 19), on(2024, 3, 29), on(2024, 5, 27), on(2024, 6, 19),
          on(2024, 7, 4), on(2024, 9, 2), on(2024, 11, 28), on(2024, 12, 25), on(2025, 1, 1), on(2025, 1, 9),
          on(2025, 1, 20)},
         on(2024, 12, 24), true, {}, "1D", on(2024, 12, 2), 2,
         {on(2024, 11, 29), on(2024, 12, 3), on(2024, 12, 5), on(2024, 12, 9), on(2024, 12, 11), on(2024, 12, 13),
          on(2024, 12, 17), on(2024, 12, 19), on(2024, 12, 23), on(2024, 12, 26), on(2024, 12, 30), on(2025, 1, 2),
          on(2025, 1, 6), on(2025, 1, 8), on(2025, 1, 13), on(2025, 1, 15), on(2025, 1, 17), on(2025, 1, 22)}},
        // The bar of New Year's Day comes right after a period of one date.
        {"a share with a bar on a day off", "stock", "0900-1700", "Europe/London", 9 * hour, 17 * hour, false,
         {on(2024, 12, 25), on(2025, 1, 1)}, 0, false, {}, "1D", on(2024, 12, 17), 2,
         {on(2024, 12, 16), on(2024, 12, 18), on(2024, 12, 20), on(2024, 12, 24), on(2024, 12, 27), on(2024, 12, 31),
          on(2025, 1, 2), on(2025, 1, 6), on(2025, 1, 8), on(2025, 1, 10)}, {on(2025, 1, 1)}},
        {"round the clock, two days a bar", "crypto", "24x7", "UTC", 0, 24 * hour, true, {}, 0, false, {}, "2D",
         on(2024, 10, 1), 3,
         {on(2024, 9, 30), on(2024, 10, 3), on(2024, 10, 6), on(2024, 10, 9), on(2024, 10, 12), on(2024, 10, 15)}},
        // Its bars don't show every trading date.
        {"a share, two days a bar", "stock", "0930-1600", york, 14 * hour + half_past, 21 * hour, false, {}, 0,
         false, {}, "2D", on(1968, 1, 1), 4,
         {on(1968, 1, 1), on(1968, 1, 5), on(1968, 1, 11), on(1968, 1, 17), on(1968, 1, 23), on(1968, 1, 29),
          on(1968, 2, 2)}},
        {"round the clock, a week a bar", "crypto", "24x7", "UTC", 0, 24 * hour, true, {}, 0, false, {}, "1W",
         on(2024, 1, 1), 8,
         {on(2024, 1, 1), on(2024, 1, 9), on(2024, 1, 17), on(2024, 1, 25), on(2024, 2, 2), on(2024, 2, 10),
          on(2024, 2, 18), on(2024, 2, 26), on(2024, 3, 5)}},
    };
    bool ok = true;
    for (const auto& market : markets) {
        ok &= check(market);
        if (!market.silent.empty())
            for (const Way way : {Way::joined, Way::ended}) ok &= check(market, way);
        if (!market.listed) continue;
        // The same dates, told by the days off and by the hours of the short one.
        Market told = market;
        told.name = "a share with days off and a short day";
        told.listed = false;
        ok &= check(told);
    }
    return ok ? 0 : 1;
}
