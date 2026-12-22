// Hours listed by weekday leave Saturday and Sunday without an entry. The day
// after a Friday then has no hours of its own, and the search for the previous
// trading date must read each date's own hours instead of that empty entry:
// with the empty one it never ends. Made-up hours, dates and prices, all in UTC.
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

// Asks for the period that holds `at`. Only the return of the call is wanted:
// which period such hours give on these dates is not stated here.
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

bool same(const char* what, Stamp got, Stamp want) {
    if (got == want) return true;
    std::cerr << "FAIL " << what << ": expected " << want << ", got " << got << '\n';
    return false;
}

// Monday and Tuesday stand in different entries. The search from Tuesday must
// find Monday in Monday's own hours.
bool tuesday_interval() {
    constexpr Stamp tuesday = friday + 4 * day;
    const auto calendar = native_calendar::parse_session(hours, "UTC");
    const auto daily = native_calendar::parse_timeframe("D");
    if (!calendar || !daily) {
        std::cerr << "NOT COMPARED: hours read " << calendar.has_value() << "/1, timeframe read "
                  << daily.has_value() << "/1\n";
        return false;
    }
    const auto found = native_calendar::interval_containing(*calendar, *daily, tuesday + 11 * 60 * minute);
    if (!found) {
        std::cerr << "FAIL: Tuesday 11:00 lies in no daily interval\n";
        return false;
    }
    bool ok = same("Tuesday's open", found->open_ms, tuesday - 6 * 60 * minute);
    ok &= same("Tuesday's last close", found->last_traded_close_ms, tuesday + 14 * 60 * minute);
    ok &= same("Wednesday's open", found->next_period_open_ms, tuesday + 18 * 60 * minute);
    return ok;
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

bool change_to_a_special_monday() {
    Chart chart;
    const int filed = strategy_add_syminfo_session_correction(
        static_cast<BacktestEngine*>(&chart), 20240115, "1000-1200");
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(hours);
    std::vector<Bar> bars;
    // Thursday, Friday twice, the special Monday, Tuesday.
    for (const Stamp at : {friday - day + 600 * minute, friday + 600 * minute, friday + 630 * minute,
                           friday + 3 * day + 600 * minute, friday + 4 * day + 600 * minute})
        bars.push_back({50, 51, 49, 50, 1, at});
    chart.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (filed != 0 || chart.last_run_status() || !chart.last_error().empty() || chart.changes.size() != bars.size()) {
        std::cerr << "NOT COMPARED: setter " << filed << "/0, status " << chart.last_run_status() << "/0, error '"
                  << chart.last_error() << "', bars " << chart.changes.size() << '/' << bars.size() << '\n';
        return false;
    }
    const std::vector<bool> want{false, true, false, true, true};
    if (chart.changes == want) return true;
    std::cerr << "FAIL day changes: expected 0 1 0 1 1, got";
    for (const bool change : chart.changes) std::cerr << ' ' << change;
    std::cerr << '\n';
    return false;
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
    if (row == "tuesday") return tuesday_interval() ? 0 : 1;
    if (row == "change") return change_to_a_special_monday() ? 0 : 1;
    std::cerr << "NOT COMPARED: expected friday, month, tuesday or change\n";
    return 1;
}
