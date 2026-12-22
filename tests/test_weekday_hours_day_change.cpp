// Hours listed by weekday leave Saturday and Sunday without an entry. The day
// after a Friday then has no hours of its own, and the search for the previous
// trading date must read each date's own hours instead of that empty entry:
// with the empty one it never ends. Made-up hours, dates and prices, in UTC but
// for one row in New York: west of UTC a chart of two days can meet a cycle
// again and again on its walk over the weekend, and must stop.
// Which period such hours give on these dates is not stated here.
//
// The evening before a Tuesday stands in Monday's entry, which names Monday
// only. A Tuesday bar still belongs to the chart: a day change must see it.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <unistd.h>
#include <signal.h>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp day = 1440 * minute;
constexpr Stamp friday = 1'705'017'600'000;  // 2024-01-12 00:00 UTC
constexpr const char* hours = "1800F-0300U1000-1400:3456|1800F3-0300F2U1000-1400:2";

// A search that never ends must fail here, not stop the whole test run.
void stop_waiting(int) {
    constexpr char text[] = "FAIL: the calendar search did not return\n";
    const auto written = ::write(STDERR_FILENO, text, sizeof(text) - 1);
    ::_exit(written < 0 ? 2 : 1);
}

// Asks for the period that holds `at`. Only the return of the call is wanted.
bool search_returns(const char* period, Stamp at) {
    const auto calendar = native_calendar::parse_session(hours, "UTC");
    const auto timeframe = native_calendar::parse_timeframe(period);
    if (!calendar || !timeframe) {
        std::cerr << "NOT COMPARED: hours read " << calendar.has_value() << "/1, timeframe read "
                  << timeframe.has_value() << "/1\n";
        return false;
    }
    std::cerr << "searching the period " << period << " of " << at << '\n';
    const auto found = native_calendar::interval_containing(*calendar, *timeframe, at);
    std::cerr << "returned, period found " << found.has_value() << '\n';
    return true;
}

struct Chart final : source::PineStrategyHost {
    std::vector<bool> changes;
    Stamp last = 0;

    void on_source_bar(const Bar& bar) override {
        changes.push_back(!changes.empty()
                          && tf_change(last, bar.timestamp, "1D", syminfo_.timezone, syminfo_.session));
        last = bar.timestamp;
    }
};

bool day_changes(bool special_monday, const std::vector<Stamp>& opens, const std::vector<bool>& want) {
    Chart chart;
    const int filed = !special_monday ? 0 : strategy_add_syminfo_session_correction(
        static_cast<BacktestEngine*>(&chart), 20240115, "1000-1200");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(hours);
    std::vector<Bar> bars;
    for (const Stamp at : opens)
        bars.push_back({50, 51, 49, 50, 1, at});
    chart.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (filed != 0 || chart.last_run_status() || !chart.last_error().empty() || chart.changes.size() != bars.size()) {
        std::cerr << "NOT COMPARED: setter " << filed << "/0, status " << chart.last_run_status() << "/0, error '"
                  << chart.last_error() << "', bars " << chart.changes.size() << '/' << bars.size() << '\n';
        return false;
    }
    if (chart.changes == want) return true;
    std::cerr << "FAIL day changes: expected";
    for (const bool change : want) std::cerr << ' ' << change;
    std::cerr << ", got";
    for (const bool change : chart.changes) std::cerr << ' ' << change;
    std::cerr << '\n';
    return false;
}

// Thursday, Friday twice, the special Monday, Tuesday: one bar in the day hours each.
bool change_to_a_special_monday() {
    return day_changes(true, {friday - day + 600 * minute, friday + 600 * minute, friday + 630 * minute,
                              friday + 3 * day + 600 * minute, friday + 4 * day + 600 * minute},
                       {false, true, false, true, true});
}

// An ordinary week: the last day bar and the first evening bar of Monday and
// Tuesday, then Wednesday. Each evening opens the next trading day.
bool change_in_the_evening() {
    constexpr Stamp monday = friday + 3 * day;
    return day_changes(false, {monday + 810 * minute, monday + 1080 * minute, monday + day + 810 * minute,
                               monday + day + 1080 * minute, monday + 2 * day + 810 * minute},
                       {false, true, false, true, false});
}

// Thursday to Wednesday, seven hourly bars a day, on a chart of two days. For
// hours listed by weekday only the return of the run is wanted; what it says is
// printed. The same bars with one entry for all weekdays must run without error.
bool two_day_chart_returns() {
    std::vector<Bar> bars;
    for (const int at : {-1, 0, 3, 4, 5})
        for (int hour = 0; hour < 7; ++hour)
            bars.push_back({50, 51, 49, 50, 1, friday + at * day + (870 + 60 * hour) * minute});
    bool ordinary = false;
    for (const char* text : {"0930-1600:23456", "0930-1600:3456|0930-1600:2"}) {
        Chart chart;
        chart.set_syminfo_timezone("America/New_York");
        chart.set_syminfo_session(text);
        std::cerr << "running " << bars.size() << " bars on " << text << '\n';
        chart.run(bars.data(), static_cast<int>(bars.size()), "60", "2D");
        std::cerr << "returned, status " << chart.last_run_status() << ", error '" << chart.last_error()
                  << "', chart bars " << chart.changes.size() << '\n';
        if (std::string(text).find('|') == std::string::npos)
            ordinary = chart.last_run_status() == 0 && chart.last_error().empty() && !chart.changes.empty();
    }
    if (!ordinary) std::cerr << "FAIL: one entry for all weekdays did not run\n";
    return ordinary;
}
}  // namespace

// Runs one row, so that each shows its own endless search.
int main(int argc, char** argv) {
    ::signal(SIGALRM, stop_waiting);
    ::alarm(20);
    const std::string row = argc > 1 ? argv[1] : "";
    if (row == "friday") return search_returns("D", friday + 11 * 60 * minute) ? 0 : 1;
    // November 2026 begins on a Sunday, so the end of October is searched back over it.
    if (row == "month") return search_returns("M", friday + 1007 * day + 11 * 60 * minute) ? 0 : 1;
    if (row == "change") return change_to_a_special_monday() ? 0 : 1;
    if (row == "evening") return change_in_the_evening() ? 0 : 1;
    if (row == "two_days") return two_day_chart_returns() ? 0 : 1;
    std::cerr << "NOT COMPARED: expected friday, month, change, evening or two_days\n";
    return 1;
}
