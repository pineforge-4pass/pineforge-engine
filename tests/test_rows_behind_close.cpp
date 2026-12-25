#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours can go on for a moment behind their close, as 0845-1345E0845-1346 do. "The minute belongs to the bar
// before it" (docs/pages/mtf.md), so a row that opens there joins the row of that bar when the run begins, or
// has that bar's time where nothing else has traded in it. Recorded on TradingView for a future with those
// hours: its last minute opens at 13:44 on every day and closes at the closing price, also on days when
// nothing has traded in it before that. On hours without such a moment every row stays as it is, and so does
// the row of a longer bar that opens in the break behind the moment. Whoever hands the rows in still finds all
// of them in the report, and the plan of a range counts as its run does. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// Thursday, 17 July 2031, 0:00 in Asia/Taipei, eight hours ahead of UTC.
constexpr Stamp thursday = (native_calendar::native_civil_days(2031, 7, 17) * 1440 - 480) * minute;
constexpr int friday = 1440, saturday = 2 * 1440, monday = 4 * 1440;  // minutes behind that
constexpr char by_day[] = "0845-1345E0845-1346", with_break[] = "1000-1200E1000-1205U1245-1500";
constexpr char named_days[] = "0845-1345E0845-1346:23456";

Stamp at(int minutes) { return thursday + minutes * minute; }

struct Script final : source::PineStrategyHost {
    std::vector<Bar> rows;       // those of the run
    std::vector<double> closes;  // of its chart bars

    explicit Script(const char* hours) {
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    void on_source_bar(const Bar& bar) override {
        closes.push_back(bar.close);
        for (const auto end = runtime_contexts().accepted_frontier(); rows.size() < end;)
            rows.push_back(runtime_contexts().row(rows.size()).value());
    }
};

// Row number i that is handed in trades at 100 + i, from two below to two above it, with a volume of 1.
std::vector<Bar> handed_in(const std::vector<int>& opens) {
    std::vector<Bar> rows;
    for (const int open : opens) {
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price + 2, price - 2, price, 1, at(open)});
    }
    return rows;
}

// A row of the run: when it opens, and the first and the last of the rows that are in it.
struct Joined {
    int opens, first, last;
};

struct Case {
    const char *name, *hours, *timeframe;
    std::vector<int> opens;     // of the rows that are handed in, in minutes from Thursday, 0:00
    std::vector<Joined> rows;   // of the run
    const char* own = nullptr;  // the hours of the Friday, or of another date, where it has some
    int own_date = 20310718;
};

const std::vector<Case> cases{
    {"a price behind the last minute", by_day, "1", {823, 824, 825}, {{823, 0, 0}, {824, 1, 2}}},
    {"a price behind a last minute without a trade", by_day, "1", {822, 825}, {{822, 0, 0}, {824, 1, 1}}},
    {"the only price of a day", by_day, "1", {825}, {{824, 0, 0}}},
    {"rows of five minutes", by_day, "5", {815, 820, 825}, {{815, 0, 0}, {820, 1, 2}}},
    {"one on each day", by_day, "1", {824, 825, friday + 824, friday + 825}, {{824, 0, 1}, {friday + 824, 2, 3}}},
    {"hours without that minute", "0845-1345", "1", {823, 824, 825}, {{823, 0, 0}, {824, 1, 1}, {825, 2, 2}}},
    {"hours in which the minute has its own bar", "0845-1346", "1", {824, 825}, {{824, 0, 0}, {825, 1, 1}}},
    {"hours that go on for eleven minutes", "1300-1600E1300-1611", "5", {950, 955, 960, 965, 970},
     {{950, 0, 0}, {955, 1, 4}}},
    // The hours go on until 12:05 and again from 12:45 on.
    {"some minutes ahead of a break", with_break, "1", {719, 720, 722, 765, 766},
     {{719, 0, 2}, {765, 3, 3}, {766, 4, 4}}},
    // "The 60 bars of 11:00 and of 12:00 both end at 12:05": the second one trades only behind the break.
    {"an hour that opens in the break", with_break, "60", {600, 660, 720, 780, 840},
     {{600, 0, 0}, {660, 1, 1}, {720, 2, 2}, {780, 3, 3}, {840, 4, 4}}},
    {"a date with a minute of its own", by_day, "1", {719, 720, 824, 825, friday + 719, friday + 720},
     {{719, 0, 0}, {720, 1, 1}, {824, 2, 3}, {friday + 719, 4, 5}}, "0845-1200E0845-1201"},
    {"a date without that minute", by_day, "1", {824, 825, friday + 824, friday + 825},
     {{824, 0, 1}, {friday + 824, 2, 2}, {friday + 825, 3, 3}}, "0845-1345"},
    // "If the run's bars hold a Saturday inside such hours, the market traded on it, and the date is a day like
    // the others", also where the hours name no days (docs/pages/mtf.md).
    {"a Saturday, and hours that name no days", by_day, "1", {824, 825, saturday + 823, saturday + 824, saturday + 825},
     {{824, 0, 1}, {saturday + 823, 2, 2}, {saturday + 824, 3, 4}}},
    {"a Saturday beside hours that name their days", named_days, "1", {824, 825, saturday + 823, saturday + 825},
     {{824, 0, 1}, {saturday + 823, 2, 2}, {saturday + 824, 3, 3}}},
    {"a Saturday with hours of its own", by_day, "1", {824, 825, saturday + 824, saturday + 825},
     {{824, 0, 1}, {saturday + 824, 2, 2}, {saturday + 825, 3, 3}}, "0845-1345", 20310719},
};

std::string text(const Bar& row) {
    return std::to_string((row.timestamp - thursday) / minute) + " (" + std::to_string(row.open) + ' '
        + std::to_string(row.high) + ' ' + std::to_string(row.low) + ' ' + std::to_string(row.close) + ", "
        + std::to_string(row.volume) + ')';
}

bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high && a.low == b.low
        && a.close == b.close && a.volume == b.volume;
}

bool joins(const Case& c) {
    const auto rows = handed_in(c.opens);
    Script script(c.hours);
    const bool taken = !c.own || script.add_session_correction(c.own_date, c.own);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), c.timeframe, c.timeframe);
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << c.name << ": expected a run without an error, got '" << script.last_error()
                  << "'\n";
        return false;
    }
    std::vector<Bar> want;
    for (const Joined& row : c.rows) {
        const double first = 100 + row.first, last = 100 + row.last;
        want.push_back({first, last + 2, first - 2, last, last - first + 1, at(row.opens)});
    }
    bool ok = script.rows.size() == want.size();
    for (std::size_t i = 0; ok && i < want.size(); ++i) ok = same(script.rows[i], want[i]);
    if (ok) return true;
    std::cerr << "FAIL " << c.name << ": expected the rows";
    for (const Bar& row : want) std::cerr << ' ' << text(row);
    std::cerr << "; got";
    for (const Bar& row : script.rows) std::cerr << ' ' << text(row);
    std::cerr << '\n';
    return false;
}

// Three days, each of 300 minutes and a price behind the close. In the last minute of the second day nothing
// else trades. The run has 300 rows a day, and the report has all that are handed in. The range begins with
// the second day and ends with the last one.
bool counts_them_all(const char* chart, std::size_t bars_a_day, bool ranged) {
    std::vector<int> opens;
    for (const int day : {0, 1440, 4 * 1440})
        for (int open = 525; open <= 825; ++open)
            if (day != 1440 || open != 824) opens.push_back(day + open);
    const auto rows = handed_in(opens);
    const std::string name = std::string("a chart of ") + chart + (ranged ? ", over a range" : "");
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL " << name << ": " << what << '\n';
        return false;
    };
    Script script(by_day);
    const auto handle = static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&script));
    const pf_selected_window_config_v1 range{sizeof range, 1, at(1440), at(5 * 1440)};
    SelectedPrimaryPlan plan;
    if (ranged) {
        SymInfo symbol;
        symbol.timezone = "Asia/Taipei";
        symbol.session = by_day;
        SelectedPlanRequest request{};
        request.start_ms = range.start_ms;
        request.end_ms = range.end_ms;
        request.fed_start_ms = rows.front().timestamp;
        request.preroll_bars = 1000;
        request.input_tf = "1";
        request.script_tf = chart;
        request.engine_timezone = symbol.timezone;
        request.session = symbol.session;
        request.hours_alone = true;  // as the run of a script takes its rows
        const SessionDates none;  // no list of all trading days
        plan = plan_selected_primary_with_days(rows.data(), rows.size(), request, {symbol, none, {}});
        if (plan.status != SelectedPlanStatus::Ok) return fail("the plan refuses the rows, '" + plan.option + "'");
        if (strategy_set_selected_window_v1(handle, &range) != 0) return fail("the range isn't taken");
    }
    script.run(rows.data(), static_cast<int>(rows.size()), "1", chart);
    if (script.last_run_status() != 0 || !script.last_error().empty())
        return fail("expected a run without an error, got '" + script.last_error() + "'");
    ReportC report{};
    script.fill_report(&report);
    const auto processed = report.input_bars_processed;
    BacktestEngine::free_report(&report);
    if (processed != 902 || script.rows.size() != 900 || script.closes.size() != 3 * bars_a_day)
        return fail("expected 902 rows in the report, 900 in the run and " + std::to_string(3 * bars_a_day)
                    + " chart bars, got " + std::to_string(processed) + ", " + std::to_string(script.rows.size())
                    + " and " + std::to_string(script.closes.size()));
    if (!ranged) return true;
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    if (strategy_selected_window_counts_v1(handle, &counts) != 0) return fail("the run gives no counts");
    const std::vector<std::uint64_t> run{counts.fed_input_bars, counts.preroll_input_bars, counts.window_input_bars,
                                         counts.fed_script_bars, counts.preroll_script_bars, counts.window_script_bars};
    const std::vector<std::uint64_t> planned{plan.fed_input_bars, plan.preroll_input_bars, plan.window_input_bars,
                                             plan.fed_script_bars, plan.used_script_bars, plan.window_script_bars};
    const std::vector<std::uint64_t> want{902, 301, 601, 3 * bars_a_day, bars_a_day, 2 * bars_a_day};
    if (run == want && planned == want) return true;
    std::string what = "rows and chart bars, all, before the range and in it: expected, planned, run";
    for (std::size_t i = 0; i < want.size(); ++i)
        what += (i ? "; " : " ") + std::to_string(want[i]) + ", " + std::to_string(planned[i]) + ", "
            + std::to_string(run[i]);
    return fail(what);
}

// A chart that the run joins from the minutes closes at the price behind each close, on a Saturday that the
// hours leave out as well. Thursday, Friday, Saturday and Monday have 301 rows each, and the last one is that
// price.
bool closes_at_that_price(const char* hours, const char* chart, std::size_t bars_a_day) {
    std::vector<int> opens;
    for (const int day : {0, friday, saturday, monday})
        for (int open = 525; open <= 825; ++open) opens.push_back(day + open);
    const auto rows = handed_in(opens);
    Script script(hours);
    script.run(rows.data(), static_cast<int>(rows.size()), "1", chart);
    bool ok = script.last_error().empty() && script.closes.size() == 4 * bars_a_day;
    for (std::size_t day = 1; ok && day <= 4; ++day)
        ok = script.closes[day * bars_a_day - 1] == rows[day * 301 - 1].close;
    if (ok) return true;
    std::cerr << "FAIL a chart of " << chart << ", hours " << hours << ": expected " << 4 * bars_a_day
              << " chart bars, and the days to close at 400, 701, 1002 and 1303; got " << script.closes.size()
              << " bars, error '" << script.last_error() << "', closes";
    for (std::size_t i = bars_a_day - 1; i < script.closes.size(); i += bars_a_day)
        std::cerr << ' ' << script.closes[i];
    std::cerr << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Case& c : cases) ok &= joins(c);
    for (const char* hours : {by_day, named_days}) {
        ok &= closes_at_that_price(hours, "15", 20);
        ok &= closes_at_that_price(hours, "1D", 1);
    }
    for (const bool ranged : {false, true}) {
        ok &= counts_them_all("1", 300, ranged);
        ok &= counts_them_all("15", 20, ranged);
        ok &= counts_them_all("1D", 1, ranged);
    }
    return ok ? 0 : 1;
}
