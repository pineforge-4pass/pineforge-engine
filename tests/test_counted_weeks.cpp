// Several weeks form one period, and time(), time_close() and timeframe.change()
// agree on it. Each year counts its weeks from its first Monday; the days before
// that Monday belong to December's last period. A period opens with its first
// trading day. On an intraday chart it closes where the next one opens, on a
// daily or weekly chart with its last session. Prices and closed days are made up.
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

struct Case {
    const char* name;
    const char* timeframe;
    std::vector<Stamp> firsts;  // The Monday of each period. The last one ends the chart.
    std::vector<Stamp> closed;  // Weekdays without a session.
    bool new_york;              // Else UTC.
};

struct Hours {
    const char* session;
    Stamp opens, closes;  // From midnight of the trading date.
};

struct Reader final : source::PineStrategyHost {
    struct Row {
        Stamp at, open, close;
        bool change;
    };
    std::string timeframe, argument;
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        const auto at = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const bool change = !rows.empty() && tf_change(rows.back().at, at, timeframe, tz, hours);
        rows.push_back({at, pine_time(at, timeframe, argument, "", session_timeframe(), tz, hours),
                        pine_time_close(at, timeframe, argument, "", session_timeframe(), tz, hours),
                        change});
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
    // Monday to Friday, one week past the end, without the closed days.
    std::vector<Stamp> dates;
    for (Stamp d = c.firsts.front(); d < c.firsts.back() + 7; ++d)
        if ((d + 3) % 7 < 5 && std::find(c.closed.begin(), c.closed.end(), d) == c.closed.end())
            dates.push_back(d);
    const auto from = [&](Stamp date) { return std::lower_bound(dates.begin(), dates.end(), date); };
    const auto opening = [&](Stamp date) { return instant(c, date * day + hours.opens); };
    const auto ending = [&](Stamp date) { return instant(c, date * day + hours.closes); };

    Reader reader;
    reader.timeframe = c.timeframe;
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

    const bool intraday = chart == "60";
    std::vector<Bar> bars;
    std::vector<Reader::Row> want;
    std::size_t period = 0;
    Stamp week = 0;
    for (auto d = dates.begin(); d != from(c.firsts.back()); ++d) {
        const Stamp monday = *d - (*d + 3) % 7;
        if (chart == "W" && monday == week) continue;  // One bar a week, at its first opening.
        week = monday;
        const std::size_t before = period;
        while (*d >= c.firsts[period + 1]) ++period;
        const auto next = from(c.firsts[period + 1]);
        const Stamp open = opening(*from(c.firsts[period]));
        // The intraday close is derived from the recorded week, which ends where the next one opens.
        const Stamp close = intraday ? opening(*next) : ending(*(next - 1));
        want.push_back({opening(*d), open, close, period != before});
        // A second hour of the same day changes nothing.
        if (intraday) want.push_back({opening(*d) + 6 * hour, open, close, false});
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
        if (got.open == want[i].open && got.close == want[i].close && got.change == want[i].change) continue;
        std::cerr << name << " FAIL at " << got.at << ": expected open/close/change " << want[i].open << '/'
                  << want[i].close << '/' << want[i].change << ", got " << got.open << '/' << got.close
                  << '/' << got.change << '\n';
        return false;
    }
    return true;
}

// Without a symbol's hours a week runs from midnight to midnight, in the zone the call names.
bool check_calendar(Stamp date) {
    const Stamp at = date * day + 12 * hour, open = on(2025, 7, 7) * day, close = on(2025, 7, 21) * day;
    const Stamp got[] = {pine_time(at, "2W", "", "", "60"), pine_time_close(at, "2W", "", "", "60"),
                         pine_time(at, "2W", "", "", "60", "UTC", "24x7"),
                         pine_time_close(at, "2W", "", "", "60", "UTC", "24x7"),
                         pine_time(at, "2W", "", "America/New_York", "60"),
                         pine_time_close(at, "2W", "", "America/New_York", "60")};
    const Stamp want[] = {open, close, open, close, open + 4 * hour, close + 4 * hour};
    bool ok = true;
    for (std::size_t i = 0; i < 6; ++i) {
        if (got[i] == want[i]) continue;
        std::cerr << "midnights FAIL at " << at << ", reading " << i << ": expected " << want[i]
                  << ", got " << got[i] << '\n';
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
         {on(2023, 12, 25), on(2023, 12, 26), on(2023, 12, 27), on(2023, 12, 28), on(2023, 12, 29)}, false},
    };
    const Hours sessions[] = {{"0930-1600", 9 * hour + hour / 2, 16 * hour}, {"1700-1600", -7 * hour, 16 * hour}};
    bool ok = true;
    for (const auto& c : cases) {
        for (const auto& hours : sessions) {
            for (const char* chart : {"60", "D", "W"}) {
                for (const bool listed : {false, true}) {
                    ok &= check(c, hours, chart, listed, false);
                    // A session argument has its own days and knows no closed ones.
                    if (c.closed.empty()) ok &= check(c, hours, chart, listed, true);
                }
            }
        }
    }
    // A Wednesday in the first and one in the second week of the period from 7 July.
    ok &= check_calendar(on(2025, 7, 9));
    ok &= check_calendar(on(2025, 7, 16));
    return ok ? 0 : 1;
}
