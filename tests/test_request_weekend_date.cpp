#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// An exchange can trade on a weekend date, and its hours don't tell that. As recorded on
// TradingView, the week from Tuesday, 27 January 2026 to Sunday, 1 February is one
// weekly bar, and it ends with Sunday's last bar (test_calendar_bucket_closes_once.cpp). The same
// holds on a chart that the run joins from shorter rows, and for a request that the script makes
// while it runs: no day, week or month is over while history holds a later row that counts for
// it. A row before the open or behind the close doesn't count, so it keeps none of them open.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr int width = 15;  // of a row, in minutes

// Days since 1970-01-01, and the place of such a day in its week: Monday is 1.
constexpr Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }

struct Case {
    const char* name;
    const char* timezone;
    int ahead;                // of UTC, in minutes
    const char* session;
    int opens, closes;        // in minutes of the day
    Stamp first, last;        // the dates of the rows
    Stamp holiday;            // a weekday without a row, or 0
    Stamp weekend;            // a weekend date with rows, or 0
    Stamp short_day;          // a date without its last row, or 0
    std::vector<std::string> requests;
    // Rows without volume beside the hours: for 90 minutes before each open, and two from each
    // close on but the last. These are late trading. One alone would be the print of that close,
    // which belongs to the day (test_row_at_the_usual_close.cpp).
    bool outside = false;
};

// How a request is made: before the run, or by the script while it runs, which can also ask for
// Heikin-Ashi bars. These have prices of their own but the same volume.
enum Form { before_the_run, in_the_run, heikin_ashi, forms };
constexpr const char* form_names[]{"", ", made during the run", ", made during the run, Heikin-Ashi"};

// A row has a share for each of its minutes, times the place of its date in the week.
int minutes_of(const Case& c, Stamp date) {
    return c.closes - c.opens - (date == c.short_day ? width : 0);
}

// Names the period that holds the i-th date. Pairs of days count the dates with rows, from
// 1 January on: the cases that ask for pairs begin there.
Stamp period(const std::string& timeframe, const std::vector<Stamp>& dates, std::size_t i) {
    if (timeframe == "D") return dates[i];
    if (timeframe == "2D") return static_cast<Stamp>(i / 2);
    if (timeframe == "W") return dates[i] - weekday(dates[i]) + 1;
    const auto civil = native_calendar::native_civil_date(dates[i]);
    return static_cast<Stamp>(civil.year * 12 + civil.month);
}

struct Chart final : source::PineStrategyHost {
    const std::vector<std::string>& requests;
    std::vector<double> shown;  // the volume that each request shows, form by form, at first none
    std::vector<std::pair<Stamp, std::vector<double>>> reads;  // with the chart bar's time
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> made;
    std::uint64_t fed = 0;

    explicit Chart(const std::vector<std::string>& list)
        : requests(list), shown(forms * list.size(), 0), made((forms - 1) * list.size()) {
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
            register_security_eval(static_cast<int>(i), requests[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[static_cast<std::size_t>(id)] = bar.volume;
    }
    void on_source_bar(const Bar& bar) override {
        // As in a compiled script, its own requests take the rows of the run up to the chart bar's end.
        // On a chart of days these are fewer than the file has: the run leaves out those beside the
        // hours (docs/pages/mtf.md).
        for (const auto end = runtime_security_frontier(); fed < end; ++fed) {
            const Bar row = runtime_contexts().row(fed).value();
            for (std::size_t i = 0; i < made.size(); ++i) {
                if (!made[i])
                    made[i].emplace(make_runtime_security_cursor(requests[i % requests.size()], false, false,
                                                                 false, i >= requests.size()));
                made[i]->feed({row, fed, fed + 1}, [&](const Bar& asked, bool complete) {
                    if (complete) shown[requests.size() + i] = asked.volume;
                }, [] {});
            }
        }
        reads.emplace_back(bar.timestamp, shown);
    }
};

bool check(const Case& c, const std::string& timeframe) {
    std::vector<Stamp> dates;
    for (Stamp date = c.first; date <= c.last; ++date)
        if ((weekday(date) <= 5 && date != c.holiday) || date == c.weekend) dates.push_back(date);
    std::vector<Bar> rows;
    const auto add = [&](Stamp date, int at, int volume) {
        const double price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, static_cast<double>(volume),
                        date * day + (at - c.ahead) * minute});
    };
    for (const Stamp date : dates) {
        for (int at = c.outside ? c.opens - 90 : c.opens; at < c.opens; at += width) add(date, at, 0);
        for (int at = 0; at < minutes_of(c, date); at += width)
            add(date, c.opens + at, width * weekday(date));
        if (c.outside && date != dates.back())
            for (const int late : {0, width}) add(date, c.closes + late, 0);
    }

    Chart chart(c.requests);
    chart.set_syminfo_type("index");
    chart.set_syminfo_timezone(c.timezone);
    chart.set_syminfo_session(c.session);
    chart.run(rows.data(), static_cast<int>(rows.size()), std::to_string(width), timeframe);
    // The chart bars that open inside the hours of these dates.
    std::vector<std::vector<double>> reads;
    for (const auto& [at, shown] : chart.reads) {
        const Stamp local = at / minute + c.ahead;
        if (local % 1440 >= c.opens && local % 1440 < c.closes
            && std::binary_search(dates.begin(), dates.end(), local / 1440)) reads.push_back(shown);
    }
    const int length = timeframe == "D" ? c.closes - c.opens : std::stoi(timeframe);  // of a chart bar
    const auto bars_of = [&](Stamp date) { return (minutes_of(c, date) + length - 1) / length; };
    const auto expected = std::accumulate(dates.begin(), dates.end(), std::size_t{0},
        [&](std::size_t sum, Stamp date) { return sum + static_cast<std::size_t>(bars_of(date)); });
    if (chart.last_run_status() || !chart.last_error().empty() || reads.size() != expected) {
        std::cerr << "NOT COMPARED [" << c.name << ", chart " << timeframe << "]: expected status 0 and "
                  << expected << " chart bars, got " << chart.last_run_status() << " and "
                  << reads.size() << ", error='" << chart.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < chart.shown.size(); ++request) {
        const auto& asked = c.requests[request % c.requests.size()];
        double running = 0, over = 0;
        std::size_t bar = 0;
        bool same = true;
        for (std::size_t i = 0; i < dates.size() && same; ++i) {
            const Stamp held = period(asked, dates, i);
            if (i == 0 || period(asked, dates, i - 1) != held) running = 0;
            running += minutes_of(c, dates[i]) * weekday(dates[i]);
            // Behind the last date only the day is over.
            const bool ends = i + 1 < dates.size() ? period(asked, dates, i + 1) != held : asked == "D";
            for (int n = 1, bars = bars_of(dates[i]); n <= bars && same; ++n, ++bar) {
                // The last chart bar of its last date shows a period first. A week that opened
                // before the first row has no value (security_range_start_ms in pineforge.h).
                if (ends && n == bars && (asked != "W" || held >= c.first)) over = running;
                const double got = reads[bar][request];
                if (got == over) continue;
                const auto date = native_calendar::native_civil_date(dates[i]);
                std::cerr << "FAIL [" << c.name << ", chart " << timeframe << "] " << asked
                          << form_names[request / c.requests.size()] << ", on the chart bar " << n << " of "
                          << bars << " of " << date.year << '-' << date.month << '-' << date.day
                          << ": expected the volume " << over << ", got " << got << '\n';
                ok = same = false;
            }
        }
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<Case> cases = {
        // The recorded Sunday, behind a week whose Monday was a holiday. February begins with it,
        // so January ends on Friday. That Friday is the 21st date of the year with rows, so the
        // pair that it opens ends on Sunday.
        {"a Sunday in its week", "Asia/Kolkata", 330, "0915-1530", 555, 930,
         on(2026, 1, 1), on(2026, 2, 2), on(2026, 1, 26), on(2026, 2, 1), 0, {"2D", "W", "M"}},
        // Made up: with the Saturday its month ends, too.
        {"a Saturday that ends its month", "Asia/Kolkata", 330, "0915-1530", 555, 930,
         on(2026, 1, 1), on(2026, 2, 2), on(2026, 1, 26), on(2026, 1, 31), 0, {"2D", "W", "M"}},
        // Made up: the hours name their days. This week has 390 * (1 + 2 + 3 + 4 + 5 + 6) = 8190
        // shares, as in 1.16.0.
        {"a Saturday beside named days", "America/New_York", -300, "0930-1600:23456", 570, 960,
         on(2025, 1, 6), on(2025, 1, 13), 0, on(2025, 1, 11), 0, {"W"}},
        // An ordinary week is over on Friday, although Friday's last row never came.
        {"a Friday without its last row", "America/New_York", -300, "0930-1600:23456", 570, 960,
         on(2025, 1, 6), on(2025, 1, 13), 0, 0, on(2025, 1, 10), {"W"}},
        // Made up. The week and the fourth pair of days end on Friday, 10 January.
        {"rows beside the hours", "America/New_York", -300, "0930-1600", 570, 960,
         on(2025, 1, 1), on(2025, 1, 13), 0, 0, 0, {"D", "2D", "W"}, true},
    };
    bool ok = true;
    for (const auto& c : cases)
        for (const char* timeframe : {"15", "60", "D"}) ok &= check(c, timeframe);
    return ok ? 0 : 1;
}
