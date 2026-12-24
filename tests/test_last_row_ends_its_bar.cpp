#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The last chart bar of a run that joins its rows is calculated when trading in it is over, and the
// last row says so by its own end. An hour that opens at 15:00 ends at 16:00, also where the hours of
// the market begin at 09:30 and the grid of the hours cuts at 15:30. A daily row ends with the
// session that its stamp stands for, also when it is stamped at midnight or at 08:00, before that
// session opens. A file that stops before its last row leaves the unfinished bar out. A run over a
// range that ends on the last day does the same, and its plan counts as it does. The dates and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2032, month, day); }
// Five weeks from a Monday to a Friday. New York is five hours behind UTC in them.
constexpr Stamp monday = on(2, 2), friday = on(3, 5), range_start = on(2, 16);
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * minute; }

// The rows of each day, by the minutes from midnight of their opening.
struct Rows {
    const char* name;
    const char* timeframe;
    int first, last, step;
    std::vector<const char*> charts;
};
const std::vector<Rows> kinds{
    {"hours from 08:00 on", "60", 480, 900, 60, {"240", "1D", "1W"}},
    // The row of 12:00 ends a bar of four hours, so without the last row such a chart has none open.
    {"two hours from 08:00 on", "120", 480, 840, 120, {"1D", "1W"}},
    {"hours from 09:30 on", "60", 570, 930, 60, {"240", "1D", "1W"}},
    {"days stamped at midnight", "1D", 0, 0, 1440, {"1W"}},
    {"days stamped at midnight UTC", "1D", -300, -300, 1440, {"1W"}},
    {"days stamped at 08:00", "1D", 480, 480, 1440, {"1W"}},
    {"days stamped at the opening", "1D", 570, 570, 1440, {"1W"}},
};

// The last Friday closes at 16:00, or at 13:00 as the run is told: that day alone, or in the list of
// all its trading days.
enum Close { Usual, ShortListed, ShortAmongAll };
constexpr const char* close_names[]{"", ", the last day listed until 13:00",
                                    ", all days listed, the last one until 13:00"};

struct Script final : source::PineStrategyHost {
    std::vector<double> closes;
    void on_source_bar(const Bar& bar) override { closes.push_back(bar.close); }
};

bool check(const Rows& kind, const char* chart, Close close, bool whole, bool ranged) {
    const int closes_at = close == Usual ? 960 : 780;
    std::vector<Bar> rows;
    SessionDates all;
    for (auto date = monday; date <= friday; ++date) {
        if ((date - monday) % 7 > 4) continue;
        const int until = date == friday ? closes_at : 960;
        all.emplace_back(local(date, 570), local(date, until));
        for (int opens = kind.first; opens <= kind.last && opens < until; opens += kind.step) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, local(date, opens)});
        }
    }
    all.emplace_back(local(friday + 3, 570), local(friday + 3, 960));  // the next Monday
    if (!whole) rows.pop_back();

    const std::string name = std::string(kind.name) + ", a chart of " + chart + close_names[close]
        + (whole ? "" : ", without the last row") + (ranged ? ", over a range" : "");
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL " << name << ": " << what << '\n';
        return false;
    };
    Script script;
    const auto handle = static_cast<pf_strategy_t>(&script);
    script.set_syminfo_timezone("America/New_York");
    script.set_syminfo_session("0930-1600:23456");
    SymInfo symbol;
    symbol.timezone = "America/New_York";
    symbol.session = "0930-1600:23456";
    if (close == ShortListed) {
        symbol.session_corrections = {{20320305, "0930-1300"}};
        if (!script.add_session_correction(20320305, "0930-1300")) return fail("the short day isn't taken");
    }
    const SessionDates listed = close == ShortAmongAll ? all : SessionDates{};
    if (close == ShortAmongAll && !script.set_symbol_calendar(all)) return fail("the list of days isn't taken");

    // The range goes from midnight to midnight and ends with the last day.
    const pf_selected_window_config_v1 range{sizeof range, 1, local(range_start, 0), local(friday + 1, 0)};
    SelectedPrimaryPlan plan;
    if (ranged) {
        SelectedPlanRequest request{};
        request.start_ms = range.start_ms;
        request.end_ms = range.end_ms;
        request.fed_start_ms = rows.front().timestamp;
        request.preroll_bars = 1000;
        request.input_tf = kind.timeframe;
        request.script_tf = chart;
        request.engine_timezone = symbol.timezone;
        request.session = symbol.session;
        request.hours_alone = true;  // as the run of a script takes its rows
        plan = plan_selected_primary_with_days(rows.data(), rows.size(), request, {symbol, listed, {}});
        if (plan.status != SelectedPlanStatus::Ok) return fail("the plan refuses the rows, '" + plan.option + "'");
        if (strategy_set_selected_window_v1(handle, &range) != 0) return fail("the range isn't taken");
    }
    script.run(rows.data(), static_cast<int>(rows.size()), kind.timeframe, chart);
    if (script.last_run_status() != 0 || !script.last_error().empty() || script.closes.empty())
        return fail("expected a run without an error, got '" + script.last_error() + "'");

    const bool runs = script.closes.back() == rows.back().close;
    if (runs != whole)
        return fail(whole ? "the last chart bar is over, but it isn't calculated"
                          : "the last chart bar isn't over, but it is calculated");
    if (!ranged) return true;
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    if (strategy_selected_window_counts_v1(handle, &counts) != 0) return fail("the run gives no counts");
    if (counts.window_script_bars == plan.window_script_bars && counts.preroll_script_bars == plan.used_script_bars
        && script.closes.size() == plan.fed_script_bars) return true;
    return fail("the run counts " + std::to_string(counts.preroll_script_bars) + " and "
                + std::to_string(counts.window_script_bars) + " chart bars before and in the range, its plan "
                + std::to_string(plan.used_script_bars) + " and " + std::to_string(plan.window_script_bars));
}
}  // namespace

int main() {
    bool ok = true;
    for (const Rows& kind : kinds)
        for (const char* chart : kind.charts)
            for (const Close close : {Usual, ShortListed, ShortAmongAll})
                for (const bool whole : {true, false})
                    for (const bool ranged : {false, true}) ok &= check(kind, chart, close, whole, ranged);
    return ok ? 0 : 1;
}
