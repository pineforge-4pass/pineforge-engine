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

// "An exchange that joins a holiday with the next trading date, as many do for futures, has one bar for both"
// (docs/pages/timeframes.md). This daily bar opens on the evening before the holiday and ends with the next
// date. The chart's bar of a week, a month or several days that ends with that date is over with it, too, for
// "the days that the run was given leave no trading in it behind the last row" (docs/pages/lifecycle.md). So it
// is at the end of a file and of a range, whose plan counts the same bars, if the run was told the day off or
// all of its trading days. A run that was told neither takes this row for the holiday's own, and the week goes
// on. A live run doesn't know yet whether the next date brings a row of its own. It takes that one, too, and the
// chart's bar ends with it. Without one the bar waits for a later row or for the time of the close. The dates and
// the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }

// Thursday the 27th of November is off, and Friday's bar holds both dates. Friday ends its week, its month and,
// counted from the year's first weekday, three days. A bar of two days begins with it.
constexpr Stamp file_begins = on(9, 1), live_begins = on(11, 17), day_off = on(11, 27), friday = on(11, 28);
constexpr std::size_t weekdays_before = 173;  // those of the year ahead of the file

// New York is four hours behind UTC, and five from the 2nd of November on. A date trades from 18:00 on the
// evening before it until 17:00, this Friday until 13:15.
constexpr Stamp local(Stamp date, int minutes) {
    return (date * 1440 + minutes + (date < on(11, 2) ? 240 : 300)) * minute;
}
constexpr Stamp evening_before(Stamp date) { return local(date - 1, 18 * 60); }
constexpr Stamp opens(Stamp date) { return evening_before(date == friday ? day_off : date); }
constexpr Stamp closes(Stamp date) { return local(date, date == friday ? 13 * 60 + 15 : 17 * 60); }

// The trading dates from the first one on file to `last`.
std::vector<Stamp> dates_until(Stamp last) {
    std::vector<Stamp> dates;
    for (auto date = file_begins; date <= last; ++date)
        if ((date + 3) % 7 < 5 && date != day_off) dates.push_back(date);
    return dates;
}
const std::vector<Stamp> dates = dates_until(on(12, 12));
const std::size_t friday_place = dates_until(friday).size() - 1;

enum class Told { nothing, day_off, day_off_and_early_close, all_days };
constexpr const char* told_names[]{", told nothing", ", told the day off", ", told the day off and the early close",
                                   ", told all trading days"};

struct Scene {
    std::string chart;
    bool at_opening;  // else the rows are stamped at midnight in UTC, which carries the date
    Told told;

    std::string name() const {
        return "a chart of " + chart + (at_opening ? ", rows at the opening" : ", rows at midnight")
            + told_names[static_cast<int>(told)];
    }
    bool several_days() const { return chart == "2D" || chart == "3D"; }
    std::size_t days() const { return static_cast<std::size_t>(chart[0] - '0'); }
};

// The rows of the first `count` dates. The k-th one trades at 100 + k.
std::vector<Bar> rows_of(const Scene& scene, std::size_t count) {
    std::vector<Bar> rows;
    for (std::size_t i = 0; i < count; ++i) {
        const double price = 100 + static_cast<double>(i);
        rows.push_back({price, price, price, price, 1, scene.at_opening ? opens(dates[i]) : dates[i] * 1440 * minute});
    }
    return rows;
}

// The number of the chart's bar that holds the date at `place` on file.
Stamp bar_of(const Scene& scene, std::size_t place) {
    if (scene.chart == "1W") return (dates[place] + 3) / 7;
    if (scene.chart == "1M") return native_calendar::native_civil_date(dates[place]).month;
    return static_cast<Stamp>((weekdays_before + place) / scene.days());
}

// The closes of the chart's bars that are over with the first `count` rows. One that began before the file is no
// bar of a chart of several days.
std::vector<double> over_with(const Scene& scene, std::size_t count) {
    std::vector<double> bars;
    const bool cut = scene.several_days() && weekdays_before % scene.days() != 0;
    for (std::size_t i = 0; i < count; ++i)
        if (bar_of(scene, i) != bar_of(scene, i + 1) && !(cut && bar_of(scene, i) == bar_of(scene, 0)))
            bars.push_back(100 + static_cast<double>(i));
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> bars;
    void on_source_bar(const Bar& bar) override { bars.push_back(bar.close); }
};

// What the run and the plan of its range are told.
struct Days {
    SymInfo symbol;
    SessionDates all;

    explicit Days(Told told) {
        symbol.type = "futures";
        symbol.timezone = "America/New_York";
        symbol.session = "1800-1700";
        if (told == Told::day_off || told == Told::day_off_and_early_close) symbol.session_holidays = {20311127};
        if (told == Told::day_off_and_early_close) symbol.session_corrections = {{20311128, "1800-1315"}};
        if (told == Told::all_days)
            for (const Stamp date : dates) all.emplace_back(opens(date), closes(date));
    }
    bool tell(Script& script) const {
        script.set_syminfo_type(symbol.type);
        script.set_syminfo_timezone(symbol.timezone);
        script.set_syminfo_session(symbol.session);
        bool taken = all.empty() || script.set_symbol_calendar(all);
        for (const auto date : symbol.session_holidays) taken &= script.add_session_holiday(date);
        for (const auto& [date, hours] : symbol.session_corrections)
            taken &= script.add_session_correction(date, hours.c_str());
        return taken;
    }
};

std::string text(const std::vector<double>& bars) {
    std::string out = std::to_string(bars.size()) + " bars";
    if (!bars.empty()) out += ", the last one closes at " + std::to_string(static_cast<int>(bars.back()));
    return out;
}

bool same(const std::string& name, const std::vector<double>& expected, const Script& script) {
    if (script.bars == expected && script.last_error().empty()) return true;
    std::cerr << "FAIL " << name << ": expected " << text(expected) << "; got " << text(script.bars) << ", '"
              << script.last_error() << "'\n";
    return false;
}

// A file whose last row is the one at `last`, played whole or over a range that ends behind Friday.
bool history(const Scene& scene, std::size_t last, bool ranged) {
    const auto name = scene.name() + (last == friday_place ? "" : ", without Friday")
        + (ranged ? ", over a range" : "");
    const auto rows = rows_of(scene, last + 1);
    const Days days(scene.told);
    Script script;
    const auto handle = static_cast<pf_strategy_t>(&script);
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL " << name << ": " << what << '\n';
        return false;
    };
    if (!days.tell(script)) return fail("the days aren't taken");
    // It begins with a week, or with the month before.
    const Stamp begins = opens(scene.chart == "1M" ? on(10, 1) : on(11, 3));
    const pf_selected_window_config_v1 range{sizeof range, 1, begins, local(friday + 1, 0)};
    SelectedPrimaryPlan plan;
    if (ranged) {
        SelectedPlanRequest request{};
        request.start_ms = range.start_ms;
        request.end_ms = range.end_ms;
        request.fed_start_ms = rows.front().timestamp;
        request.preroll_bars = 1000;
        request.input_tf = "1D";
        request.script_tf = scene.chart;
        request.engine_timezone = days.symbol.timezone;
        request.session = days.symbol.session;
        request.hours_alone = true;  // as the run of a script takes its rows
        plan = plan_selected_primary_with_days(rows.data(), rows.size(), request, {days.symbol, days.all, {}});
        if (plan.status != SelectedPlanStatus::Ok) return fail("the plan refuses the rows, '" + plan.option + "'");
        if (strategy_set_selected_window_v1(handle, &range) != 0) return fail("the range isn't taken");
    }
    script.run(rows.data(), static_cast<int>(rows.size()), "1D", scene.chart);

    auto expected = over_with(scene, rows.size());
    // Without a word on the day off this row is Thursday's. Friday is missing in the week and in the month then.
    if (scene.told == Told::nothing && scene.at_opening && last == friday_place && !scene.several_days())
        expected.pop_back();
    if (!same(name, expected, script)) return false;
    if (script.last_run_status() != 0) return fail("the run ends with an error");
    if (!ranged) return true;
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    if (strategy_selected_window_counts_v1(handle, &counts) != 0) return fail("the run gives no counts");
    if (counts.window_script_bars == plan.window_script_bars && counts.preroll_script_bars == plan.used_script_bars
        && script.bars.size() == plan.fed_script_bars) return true;
    return fail("the run counts " + std::to_string(counts.preroll_script_bars) + " and "
                + std::to_string(counts.window_script_bars) + " chart bars before and in the range, its plan "
                + std::to_string(plan.used_script_bars) + " and " + std::to_string(plan.window_script_bars));
}

// A live run behind the first `known` rows. Behind each row it has calculated the bars that are over with it, but one
// that ends with Friday waits. A stamp that carries a date says that the row is Friday's, and nothing has to wait.
// Where the list counts the days, the row stands at the opening of its day all the same. `close_told`: the time of
// Friday's usual close comes behind its row.
bool live(const Scene& scene, std::size_t known, bool close_told) {
    const auto name = scene.name() + ", live" + (known > friday_place ? " behind Friday" : "")
        + (close_told ? ", with the time of the close" : "");
    // Up to the Monday, or up to Friday with the list: which row it lets follow there is not asked here.
    const bool listed = scene.told == Told::all_days;
    const auto rows = rows_of(scene, friday_place + (listed ? 1 : 2));
    Script script;
    bool ok = Days(scene.told).tell(script)
        && script.stream_begin(rows.data(), static_cast<int>(known), "1D", scene.chart);
    const auto check = [&](std::size_t count, bool waits) {
        auto expected = over_with(scene, count);
        if (waits && expected != over_with(scene, count - 1)) expected.pop_back();
        return same(name + ", behind row " + std::to_string(count), expected, script);
    };
    const bool waits = scene.at_opening || (listed && scene.several_days());
    ok = check(known, waits && known > friday_place) && ok;
    for (auto i = known; ok && i < rows.size(); ++i) {
        ok = script.stream_push_bar(rows[i]);
        ok = check(i + 1, waits && i == friday_place) && ok;
        if (ok && close_told && i == friday_place) {
            ok = script.stream_advance_time(local(friday, 17 * 60));
            ok = check(i + 1, false) && ok;
        }
    }
    return ok && script.stream_end(false);
}

// A file can have a row for the day off and one for the date behind it. A live run takes both, whatever it was told,
// and the week and the month end with the second one.
bool live_with_own_rows(const Scene& scene) {
    const auto name = scene.name() + ", live, a row for each of the two dates";
    auto rows = rows_of(scene, friday_place + 2);
    const auto known = dates_until(live_begins - 1).size();
    const Bar thursday = rows[friday_place];
    rows[friday_place].timestamp = evening_before(friday);
    rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(friday_place), thursday);

    Script script;
    bool ok = Days(scene.told).tell(script)
        && script.stream_begin(rows.data(), static_cast<int>(known), "1D", scene.chart);
    for (auto i = known; ok && i < rows.size(); ++i) {
        ok = script.stream_push_bar(rows[i]);
        // Thursday's row is none of a trading date, and those behind it lie one place later.
        const auto whole = i < friday_place ? i + 1 : i;
        ok = same(name + ", behind row " + std::to_string(i + 1), over_with(scene, whole), script) && ok;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const std::string chart : {"1W", "1M", "3D", "2D"})
        for (const bool at_opening : {true, false})
            for (const Told told : {Told::nothing, Told::day_off, Told::day_off_and_early_close, Told::all_days}) {
                const Scene scene{chart, at_opening, told};
                for (const auto last : {friday_place, friday_place - 1}) {
                    ok &= history(scene, last, false);
                    if (!scene.several_days()) ok &= history(scene, last, true);
                }
                if (told == Told::nothing) continue;  // a live run refuses the row behind a missing one
                if (at_opening && !scene.several_days()) ok &= live_with_own_rows(scene);
                // Nor is it asked here whether Friday's midnight follows Wednesday's on weeks and months with the list.
                if (told == Told::all_days && !at_opening && !scene.several_days()) continue;
                for (const bool close_told : {false, true})
                    ok &= live(scene, dates_until(live_begins - 1).size(), close_told);
                ok &= live(scene, friday_place + 1, false);
            }
    return ok ? 0 : 1;
}
