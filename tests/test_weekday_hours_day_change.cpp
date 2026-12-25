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
//
// The rows named time_ step from one bar to the bar before or after it, past the
// first or last bar of the data. That search must stop as well.
//
// A row that never ends must fail, a slow machine must not. The time_ rows
// therefore count the minutes the search reads, not the seconds it takes.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

namespace {
long long minutes_read = 0;
#ifdef PF_COUNT_SESSION_READS
constexpr bool reads_are_counted = true;
// The search looks at most 800 days away. Twice that for each of 24 bars.
constexpr long long minutes_allowed = 24LL * 2 * 800 * 1440;
#else
constexpr bool reads_are_counted = false;
#endif
}  // namespace

#ifdef PF_COUNT_SESSION_READS
// Each minute is read through this function. The linker sends the host's calls
// here (--wrap, see tests/CMakeLists.txt).
#define PF_SESSION_READ "_ZN9pineforge17session_trades_atERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES7_l"
bool real_session_read(const std::string&, const std::string&, std::int64_t) asm("__real_" PF_SESSION_READ);
bool counted_session_read(const std::string&, const std::string&, std::int64_t) asm("__wrap_" PF_SESSION_READ);

bool counted_session_read(const std::string& session, const std::string& zone, std::int64_t at) {
    if (++minutes_read > minutes_allowed) {
        std::cerr << "FAIL: the search read " << minutes_allowed << " minutes and did not end\n";
        ::_exit(1);
    }
    return real_session_read(session, zone, at);
}
#endif

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp day = 1440 * minute;
constexpr Stamp friday = 1'705'017'600'000;  // 2024-01-12 00:00 UTC
constexpr const char* hours = "1800F-0300U1000-1400:3456|1800F3-0300F2U1000-1400:2";

// The searches of the other rows call nothing that could be counted. They take
// milliseconds; ten minutes of processor time end one that never returns. Time
// spent waiting on a busy machine does not count.
void stop_waiting(int) {
    constexpr char text[] = "FAIL: the calendar search did not return\n";
    const auto written = ::write(STDERR_FILENO, text, sizeof(text) - 1);
    ::_exit(written < 0 ? 2 : 1);
}

void end_after_ten_minutes_of_work() {
    ::signal(SIGPROF, stop_waiting);
    const itimerval limit{{0, 0}, {600, 0}};
    ::setitimer(ITIMER_PROF, &limit, nullptr);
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

// The time a script reads one step before or after each bar.
struct Steps final : source::PineStrategyHost {
    const char* period = "";
    const char* window = "";
    int bars_back = 0;
    int periods_back = 0;
    std::vector<Stamp> found;

    void on_source_bar(const Bar& bar) override {
        found.push_back(pine_time_offset(bar.timestamp, bars_back, period, window, "", periods_back, false));
    }
};

bool run_steps(Steps& chart, const char* symbol_hours, const char* timeframe, const std::vector<Bar>& bars) {
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session(symbol_hours);
    chart.run(bars.data(), static_cast<int>(bars.size()), timeframe, timeframe);
    std::cerr << "returned, status " << chart.last_run_status() << ", error '" << chart.last_error()
              << "', bars " << chart.found.size() << '/' << bars.size() << '\n';
    return chart.last_run_status() == 0 && chart.last_error().empty() && chart.found.size() == bars.size();
}

// Wednesday to Friday in New York: one bar at 08:00, before the symbol's hours,
// then the seven hourly bars of the day.
std::vector<Bar> three_days() {
    std::vector<Bar> bars;
    for (const int at : {-2, -1, 0}) {
        bars.push_back({50, 51, 49, 50, 1, friday + at * day + 780 * minute});
        for (int hour = 0; hour < 7; ++hour)
            bars.push_back({50, 51, 49, 50, 1, friday + at * day + (870 + 60 * hour) * minute});
    }
    return bars;
}

// Only the 08:00 bars lie in the window asked for. From each of them the step
// must reach the 08:00 bar of the day before or after, and na past the data.
bool early_bars_step(int back) {
    Steps chart;
    chart.period = "60";
    chart.window = "0400-0930";
    chart.periods_back = back;
    if (!run_steps(chart, "0930-1600:23456", "60", three_days())) {
        std::cerr << "NOT COMPARED: the run did not finish\n";
        return false;
    }
    bool same = true;
    for (int at = 0; at < 3; ++at) {
        const int other = at - back;
        const Stamp want = other < 0 || other > 2 ? na<Stamp>() : friday + (other - 2) * day + 780 * minute;
        const Stamp got = chart.found[static_cast<std::size_t>(8 * at)];
        if (got == want) continue;
        std::cerr << "FAIL day " << at << ", step " << back << ": expected " << want << ", got " << got << '\n';
        same = false;
    }
    return same;
}

// The symbol is closed for ten years from the day after the last bar on, so no
// bar follows in reach. Only the return of the run is wanted.
bool closed_end_returns() {
    Steps chart;
    chart.bars_back = -1;
    if (!run_steps(chart, "0930-1600:23456#20240113/#20340102/0930-1600:23456", "60", three_days())) {
        std::cerr << "NOT COMPARED: the run did not finish\n";
        return false;
    }
    std::cerr << "after the last bar: " << chart.found.back() << '\n';
    return true;
}

// Daily bars with a hole of 900 days. One week back from the first bar behind
// it must be the week of the last bar before it, however far away that is.
bool week_before_a_hole() {
    std::vector<Bar> bars;
    for (const int at : {-2, -1, 0})
        bars.push_back({50, 51, 49, 50, 1, friday + at * day + 870 * minute});
    for (const int at : {900, 901})  // a Tuesday and a Wednesday in summer
        bars.push_back({50, 51, 49, 50, 1, friday + at * day + 810 * minute});
    Steps own, back;
    own.period = back.period = "W";
    back.periods_back = 1;
    if (!run_steps(own, "0930-1600:23456", "1D", bars) || !run_steps(back, "0930-1600:23456", "1D", bars)
        || is_na(own.found[2])) {
        std::cerr << "NOT COMPARED: a run did not finish, or the last bar before the hole has no week\n";
        return false;
    }
    if (back.found[3] == own.found[2]) return true;
    std::cerr << "FAIL week before the hole: expected " << own.found[2] << ", got " << back.found[3] << '\n';
    return false;
}

// Friday's hours have a typing error in the script's own text. On Friday no bar has a time then, and each bar inside
// the hours of the other days has its own. Only the hours that a run is given are refused.
bool own_text_with_a_wrong_weekday() {
    Steps chart;
    chart.window = "0930-1600:2345|0930-13oo:6";
    const auto bars = three_days();
    if (!run_steps(chart, "0930-1600:23456", "60", bars)) {
        std::cerr << "NOT COMPARED: the run did not finish\n";
        return false;
    }
    bool same = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        const auto stamp = bars[bar].timestamp;
        const Stamp want = bar % 8 == 0 || stamp >= friday ? na<Stamp>() : stamp;  // the first bar of each day is early
        if (chart.found[bar] == want) continue;
        std::cerr << "FAIL bar " << bar << ": expected " << want << ", got " << chart.found[bar] << '\n';
        same = false;
    }
    return same;
}
}  // namespace

// Runs one row, so that each shows its own endless search.
int main(int argc, char** argv) {
    const std::string row = argc > 1 ? argv[1] : "";
    const bool counted = reads_are_counted && row.rfind("time_", 0) == 0;
    if (!counted) end_after_ten_minutes_of_work();
    const auto judged = [&](bool good) {
        std::cerr << "minutes read " << minutes_read << '\n';
        if (counted && minutes_read == 0) {
            std::cerr << "NOT COMPARED: no read was counted, so an endless search would not be seen\n";
            return 1;
        }
        return good ? 0 : 1;
    };
    if (row == "friday") return search_returns("D", friday + 11 * 60 * minute) ? 0 : 1;
    // November 2026 begins on a Sunday, so the end of October is searched back over it.
    if (row == "month") return search_returns("M", friday + 1007 * day + 11 * 60 * minute) ? 0 : 1;
    if (row == "change") return change_to_a_special_monday() ? 0 : 1;
    if (row == "evening") return change_in_the_evening() ? 0 : 1;
    if (row == "two_days") return two_day_chart_returns() ? 0 : 1;
    if (row == "time_before") return judged(early_bars_step(1));
    if (row == "time_after") return judged(early_bars_step(-1));
    if (row == "time_closed") return judged(closed_end_returns());
    if (row == "time_hole") return judged(week_before_a_hole());
    if (row == "wrong_weekday") return own_text_with_a_wrong_weekday() ? 0 : 1;
    std::cerr << "NOT COMPARED: expected friday, month, change, evening, two_days, wrong_weekday or a time_ row\n";
    return 1;
}
