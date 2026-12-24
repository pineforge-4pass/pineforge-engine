// Several weeks or months form one period, and time(), time_close() and
// timeframe.change() agree on it. Each year counts its weeks from its first Monday;
// the days before that Monday belong to December's last period. It counts its months
// from January, so its last period can hold fewer. A period opens with its first
// trading day. On an intraday chart it closes where the next one opens, on a daily or
// weekly chart with its last session. A weekly bar belongs to the month in which it
// opens. On a chart of the period itself every bar closes with it. Prices and closed
// days are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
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

// Monday to Friday from `first` up to `end`, without `closed`.
std::vector<Stamp> weekdays(Stamp first, Stamp end, const std::vector<Stamp>& closed = {}) {
    std::vector<Stamp> dates;
    for (Stamp d = first; d < end; ++d)
        if ((d + 3) % 7 < 5 && std::find(closed.begin(), closed.end(), d) == closed.end()) dates.push_back(d);
    return dates;
}

struct Case {
    const char* name;
    const char* timeframe;
    std::vector<Stamp> firsts;  // The first date of each period. The last one ends the chart.
    std::vector<Stamp> closed;  // Weekdays without a session.
    bool new_york;              // Else UTC.
    Stamp earlier = 0;          // The first date of the period before the chart, if it is asked for.
};

struct Hours {
    const char* session;
    Stamp opens, closes;  // From midnight of the trading date.
    bool friday = false;  // Monday opens on Friday's evening.
};

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp at, open, close;
        bool change;
        Stamp before, after;  // The openings of the periods on both sides, on a period's first bar.
    };
    std::string timeframe, argument;
    bool steps = false;
    std::vector<Row> rows;
    std::vector<Stamp> own_closes;  // Of the chart's bars.

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const bool change = !rows.empty() && tf_change(rows.back().at, at, timeframe, tz, hours);
        const bool asked = steps && (change || rows.empty());
        const auto step = [&](int back) {
            return asked ? pine_time_offset(at, 0, timeframe, argument, "", back, false) : 0;
        };
        rows.push_back({at, pine_time(at, timeframe, argument, "", session_timeframe(), tz, hours),
                        pine_time_close(at, timeframe, argument, "", session_timeframe(), tz, hours),
                        change, step(1), step(-1)});
        own_closes.push_back(time_close());
    }
};

// New York's clocks went from five to four hours behind UTC on 2025-03-09 at 02:00.
Stamp instant(const Case& c, Stamp local) {
    if (!c.new_york) return local;
    return local + (local < on(2025, 3, 9) * day + 2 * hour ? 5 : 4) * hour;
}

bool check(const Case& c, const Hours& hours, const std::string& chart, bool listed, bool argument) {
    const std::string name = std::string(c.name) + ", " + c.timeframe + " on " + chart + ", " + hours.session
        + (listed ? ", listed days" : "") + (argument ? ", session argument" : "");
    // One week past the end.
    const auto dates = weekdays(c.firsts.front(), c.firsts.back() + 7, c.closed);
    const auto from = [&](Stamp date) { return std::lower_bound(dates.begin(), dates.end(), date); };
    const auto opening = [&](Stamp date) {
        const Stamp weekend = hours.friday && (date + 3) % 7 == 0 ? 2 : 0;
        return instant(c, (date - weekend) * day + hours.opens);
    };
    const auto ending = [&](Stamp date) { return instant(c, date * day + hours.closes); };

    Reader reader;
    reader.timeframe = c.timeframe;
    reader.steps = c.earlier != 0;
    if (argument) reader.argument = std::string(hours.session) + ":23456";
    reader.set_syminfo_timezone(c.new_york ? "America/New_York" : "UTC");
    reader.set_syminfo_session(hours.session);
    if (listed) {
        // The list ends with the chart: the hours give the opening after it.
        std::vector<std::pair<Stamp, Stamp>> days;
        for (auto d = dates.begin(); d != from(c.firsts.back()); ++d)
            days.emplace_back(opening(*d), ending(*d));
        if (!reader.set_symbol_calendar(days)) {
            std::cerr << name << " NOT COMPARED: expected the listed days accepted, got refused\n";
            return false;
        }
    } else {
        for (const Stamp closed : c.closed) {
            const auto date = native_calendar::native_civil_date(closed);
            const int key = static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
            const int rc = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&reader), key);
            if (rc != 0) {
                std::cerr << name << " NOT COMPARED: expected holiday " << key << " accepted, got " << rc << '\n';
                return false;
            }
        }
    }

    const bool intraday = chart == "60", same = chart == c.timeframe;
    std::vector<Bar> bars;
    std::vector<Reader::Row> want;
    std::size_t period = 0;
    Stamp week = 0;
    const Stamp earlier = reader.steps ? opening(weekdays(c.earlier, c.earlier + 7).front()) : 0;
    for (auto d = dates.begin(); d != from(c.firsts.back()); ++d) {
        const Stamp monday = *d - (*d + 3) % 7;
        if (chart == "W" && monday == week) continue;  // One bar a week, at its first opening.
        week = monday;
        const std::size_t before = period;
        while (*d >= c.firsts[period + 1]) ++period;
        if (same && !want.empty() && period == before) continue;  // One bar a period.
        const auto next = from(c.firsts[period + 1]);
        const Stamp open = opening(*from(c.firsts[period]));
        // The intraday close is derived from the recorded week, which ends where the next one opens.
        const Stamp close = intraday ? opening(*next) : ending(*(next - 1));
        const bool asked = reader.steps && (period != before || want.empty());
        const Stamp last = !asked ? 0 : period ? opening(*from(c.firsts[period - 1])) : earlier;
        want.push_back({opening(*d), open, close, period != before, last, asked ? opening(*next) : 0});
        // A second hour of the same day changes nothing.
        if (intraday) want.push_back({opening(*d) + 6 * hour, open, close, false, 0, 0});
    }
    for (const auto& row : want) {
        const double price = 50 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, row.at});
    }
    reader.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != want.size()) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error, " << want.size() << " bars; got "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.rows.size() << " bars\n";
        return false;
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto& got = reader.rows[i];
        if (got.at != want[i].at) {
            std::cerr << name << " NOT COMPARED: expected bar " << want[i].at << ", got " << got.at << '\n';
            return false;
        }
        // The chart's bar closes by its hours. It reads no closed days.
        const Stamp own_close = same && c.closed.empty() ? reader.own_closes[i] : want[i].close;
        if (got.open == want[i].open && got.close == want[i].close && got.change == want[i].change
            && got.before == want[i].before && got.after == want[i].after && own_close == want[i].close) continue;
        std::cerr << name << " FAIL at " << got.at << ": expected open/close/change/before/after " << want[i].open
                  << '/' << want[i].close << '/' << want[i].change << '/' << want[i].before << '/' << want[i].after
                  << ", got " << got.open << '/' << got.close << '/' << got.change << '/' << got.before << '/'
                  << got.after << ", the bar's own close " << own_close << '\n';
        return false;
    }
    return true;
}

// An hourly chart that lies in one period, and what its run knows beside its hours.
struct Start {
    const char* name;
    const char* timeframe;
    const char* session;
    std::vector<Stamp> bars;
    bool daily;      // These bars are its daily feed, too.
    int off, early;  // A holiday, and a date that closes at 13:00.
    Stamp opens;
};

bool check_start(const Start& c) {
    Reader reader;
    reader.timeframe = c.timeframe;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(c.session);
    std::vector<Bar> bars;
    for (const Stamp at : c.bars) bars.push_back({50, 50, 50, 50, 1, at});
    const int size = static_cast<int>(bars.size());
    auto* handle = static_cast<BacktestEngine*>(&reader);
    const bool taken = (!c.daily || reader.set_native_security_feed("1D", bars.data(), size))
        && (!c.off || strategy_add_syminfo_session_holiday(handle, c.off) == 0)
        && (!c.early || strategy_add_syminfo_session_correction(handle, c.early, "1800-1300") == 0);
    if (taken) reader.run(bars.data(), size, "60", "60");
    if (!taken || reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != bars.size()) {
        std::cerr << c.name << ", " << c.timeframe << " NOT COMPARED: expected feed and dates taken 1, status 0, "
                  << "no error, " << size << " bars; got " << taken << ", " << reader.last_run_status() << ", '"
                  << reader.last_error() << "', " << reader.rows.size() << " bars\n";
        return false;
    }
    for (const auto& row : reader.rows) {
        if (row.open == c.opens) continue;
        std::cerr << c.name << ", " << c.timeframe << " FAIL at " << row.at << ": expected " << c.opens << ", got "
                  << row.open << '\n';
        return false;
    }
    return true;
}

// Without a symbol's hours a period runs from midnight to midnight, in the zone the call names.
bool check_calendar(const std::string& timeframe, Stamp date, Stamp first, Stamp next) {
    const Stamp at = date * day + 12 * hour, open = first * day, close = next * day;
    const Stamp got[] = {pine_time(at, timeframe, "", "", "60"), pine_time_close(at, timeframe, "", "", "60"),
                         pine_time(at, timeframe, "", "", "60", "UTC", "24x7"),
                         pine_time_close(at, timeframe, "", "", "60", "UTC", "24x7"),
                         pine_time(at, timeframe, "", "America/New_York", "60"),
                         pine_time_close(at, timeframe, "", "America/New_York", "60")};
    const Stamp want[] = {open, close, open, close, open + 4 * hour, close + 4 * hour};
    bool ok = true;
    for (std::size_t i = 0; i < 6; ++i) {
        if (got[i] == want[i]) continue;
        std::cerr << "midnights FAIL for " << timeframe << " at " << at << ", reading " << i << ": expected "
                  << want[i] << ", got " << got[i] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    // First Mondays: 2 January 2023, 1 January 2024, 6 January 2025, 5 January 2026.
    const std::vector<Case> cases = {
        // Recorded on TradingView: 24, 26, 28, 30 and 32 weeks after 6 January.
        {"summer 2025", "2W", {on(2025, 6, 23), on(2025, 7, 7), on(2025, 7, 21), on(2025, 8, 4),
                               on(2025, 8, 18), on(2025, 9, 1)}, {}, false},
        // The recorded rule for timeframe.change("2W"): 18 December is 50 weeks after
        // the first Monday of 2023, 22 December 50 weeks after that of 2025.
        {"turn of 2024", "2W", {on(2023, 12, 18), on(2024, 1, 1), on(2024, 1, 15), on(2024, 1, 29)}, {}, false},
        {"turn of 2026", "2W", {on(2025, 12, 22), on(2026, 1, 5), on(2026, 1, 19), on(2026, 2, 2)}, {}, false},
        // The same rule: 48 and 51 weeks after the first Monday. The year's 52nd week is
        // the last, so December's last period holds one week.
        {"turn of 2024", "3W", {on(2023, 12, 4), on(2023, 12, 25), on(2024, 1, 1), on(2024, 1, 22)}, {}, false},
        {"turn of 2026", "3W", {on(2025, 12, 8), on(2025, 12, 29), on(2026, 1, 5), on(2026, 1, 26)}, {}, false},
        // The same rule: 8, 10 and 12 weeks after 6 January, across a clock change.
        {"New York's spring", "2W", {on(2025, 3, 3), on(2025, 3, 17), on(2025, 3, 31)}, {}, true},
        // The count stays when its first Monday is closed: the period opens on Tuesday.
        {"closed first Monday", "2W", {on(2023, 12, 18), on(2024, 1, 1), on(2024, 1, 15)}, {on(2024, 1, 1)}, false},
        // A closed second week: the last session is Friday 22 December.
        {"closed last week", "2W", {on(2023, 12, 18), on(2024, 1, 1), on(2024, 1, 15)},
         weekdays(on(2023, 12, 25), on(2023, 12, 30)), false},
        // Both weeks trade on their Monday alone: the last session is Monday 25 December.
        {"closed from Tuesday on", "2W", {on(2023, 12, 18), on(2024, 1, 1), on(2024, 1, 15)},
         weekdays(on(2023, 12, 19), on(2023, 12, 30), {on(2023, 12, 25)}), false},
        // Recorded on TradingView: a quarter runs from January, April, July or October on.
        {"quarters", "3M", {on(2023, 4, 1), on(2023, 7, 1), on(2023, 10, 1)}, {}, false, on(2023, 1, 1)},
        // Each of these quarters begins on a weekend, the second one also with a closed Monday.
        {"turn of 2023", "3M", {on(2022, 10, 1), on(2023, 1, 1), on(2023, 4, 1), on(2023, 7, 1)},
         {on(2023, 1, 2)}, false},
        // Recorded on TradingView: every January begins a period. The year's last five months
        // are cut to November and December, its last seven to August until December.
        {"turn of 2024", "5M", {on(2023, 6, 1), on(2023, 11, 1), on(2024, 1, 1), on(2024, 6, 1)}, {}, false},
        {"turn of 2024", "7M", {on(2023, 8, 1), on(2024, 1, 1), on(2024, 8, 1)}, {on(2024, 1, 1)}, false},
        // The same rule, asked for the periods on both sides, too.
        {"turn of 2027", "5M", {on(2026, 6, 1), on(2026, 11, 1), on(2027, 1, 1), on(2027, 6, 1)},
         {on(2027, 1, 1)}, false, on(2026, 1, 1)},
        // The same rule for two, six and twelve months.
        {"turn of 2024", "2M", {on(2023, 11, 1), on(2024, 1, 1), on(2024, 3, 1), on(2024, 5, 1)},
         {on(2024, 1, 1)}, false},
        {"turn of 2024", "6M", {on(2023, 7, 1), on(2024, 1, 1), on(2024, 7, 1)}, {}, false},
        {"turn of 2023", "12M", {on(2022, 1, 1), on(2023, 1, 1), on(2024, 1, 1)}, {on(2023, 1, 2)}, false},
        // The same rule across a clock change, from a closed New Year's Day on.
        {"New York's quarters", "3M", {on(2025, 1, 1), on(2025, 4, 1), on(2025, 7, 1)}, {on(2025, 1, 1)}, true},
        // A closed third month: the last session is Thursday 30 November.
        {"closed last month", "3M", {on(2023, 10, 1), on(2024, 1, 1), on(2024, 4, 1)},
         weekdays(on(2023, 12, 1), on(2024, 1, 1)), false},
    };
    const Hours sessions[] = {{"0930-1600", 9 * hour + hour / 2, 16 * hour}, {"1700-1600", -7 * hour, 16 * hour}};
    bool ok = true;
    for (const auto& c : cases) {
        for (const auto& hours : sessions) {
            for (const char* chart : {"60", "D", "W", c.timeframe}) {
                for (const bool listed : {false, true}) {
                    ok &= check(c, hours, chart, listed, false);
                    // A session argument has its own days and knows no closed ones.
                    if (c.closed.empty()) ok &= check(c, hours, chart, listed, true);
                }
            }
        }
    }

    // A night counts for the day part after it: Monday's opens on Friday. The whole second
    // week is closed, so the last session is Friday, 11 January.
    const Hours night{"1700-0300,0930-1600:23456", -7 * hour, 16 * hour, true};
    const Case second{"closed second week", "2W", {on(2030, 1, 7), on(2030, 1, 21), on(2030, 2, 4)},
                      weekdays(on(2030, 1, 14), on(2030, 1, 19)), false};
    for (const char* chart : {"D", "W"}) ok &= check(second, night, chart, false, false);

    const auto morning = [](Stamp date) { return date * day + 9 * hour + hour / 2; };
    const auto mornings = [&](Stamp first, Stamp end) {
        std::vector<Stamp> stamps;
        for (const Stamp date : weekdays(first, end)) stamps.push_back(morning(date));
        return stamps;
    };
    // 2023 begins on a Sunday, 2024 on a Monday.
    const Stamp monday = on(2023, 1, 2), tuesday = on(2024, 1, 2);
    const std::vector<Start> starts = {
        // The daily feed begins in the second week of a period, or in the second month of a quarter.
        {"late feed", "2W", "0930-1600", mornings(on(2023, 1, 9), on(2023, 1, 14)), true, 0, 0, morning(monday)},
        {"late feed", "3M", "0930-1600", mornings(on(2023, 2, 15), on(2023, 2, 18)), true, 0, 0, morning(monday)},
        // It begins on the second day, and the first one is a holiday.
        {"feed after a holiday", "2W", "0930-1600", mornings(tuesday, tuesday + 3), true, 20240101, 0,
         morning(tuesday)},
        {"feed after a holiday", "3M", "0930-1600", mornings(tuesday, tuesday + 3), true, 20240101, 0,
         morning(tuesday)},
        // A short first day begins where its hours begin, too.
        // expectation corrected: 17:00 -> 18:00, because no day begins before its hours.
        {"short first day", "2W", "1800-1700", {on(2024, 1, 1) * day + 10 * hour}, false, 0, 20240101,
         on(2023, 12, 31) * day + 18 * hour},
    };
    for (const auto& start : starts) ok &= check_start(start);

    // A Wednesday in the first and one in the second week of the period from 7 July.
    ok &= check_calendar("2W", on(2025, 7, 9), on(2025, 7, 7), on(2025, 7, 21));
    ok &= check_calendar("2W", on(2025, 7, 16), on(2025, 7, 7), on(2025, 7, 21));
    // One in the third of the five months from June.
    ok &= check_calendar("5M", on(2024, 8, 14), on(2024, 6, 1), on(2024, 11, 1));
    return ok ? 0 : 1;
}
