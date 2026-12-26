// SPDX-License-Identifier: Apache-2.0
// The requests of a range that has no warm-up bars.
//
// "The engine takes the UTC date of that timestamp and starts requested history at
// midnight" (docs/pages/public-contract.md): the date of the first loaded bar. A range
// without warm-up bars begins with its first whole chart bar. That one can open on a later
// date in UTC than the range starts: where the start cuts a chart bar, or where it is a
// midnight east of Greenwich, which in UTC is still the day before. What traded before the
// start isn't among the data, and neither is the rest of a bar that it cuts. So each
// request shows what it shows in a run over the same rows without a range, and no day,
// week or month that had begun before the start.
//
// A start that cuts no bar also says that nothing traded between it and the first row. So
// a month shows that begins with a day off, although nobody has told the run of that day.
//
// Each row closes at its own number, so a price says which row it is from. The dates are
// real ones, the prices and that day off are made up.
#include <pineforge/engine.hpp>
#include <pineforge/na.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

using Millis = std::int64_t;
constexpr Millis minute = 60'000;
constexpr Millis day = 1440 * minute;
constexpr Millis monday = 1'715'558'400'000;     // 13 May 2024, 00:00 UTC
constexpr int first_date = -14, last_date = 24;  // in days from that Monday
constexpr int first_of_may = -12, third_of_june = 21;
constexpr int step = 15;                         // minutes of a row

int failures = 0;

// The minutes in which a trading day trades: on its own date, or on the last one before
// it that trades.
struct Stretch {
    bool evening_before;
    int from, to;
};

struct Market {
    const char* name;
    const char* zone;
    const char* hours;
    Millis ahead;  // of UTC, on the dates that are played
    std::vector<Stretch> stretches;
    bool weekends;
    int off;                // a date without trading, in days from `monday`
    std::int32_t off_date;  // the same as the run is told of it, or 0
};

const Market new_york{"New York", "America/New_York", "0930-1600", -240 * minute, {{false, 570, 960}}, false, 2, 20240515};
const Market taipei{"a night over midnight, then a day", "Asia/Taipei", "1500-0500,0845-1345:23456", 480 * minute,
                    {{true, 900, 1740}, {false, 525, 825}}, false, 2, 20240515};
const Market all_day{"round the clock", "UTC", "24x7", 0, {{false, 0, 1440}}, true, 1000, 0};
const Market untold{"New York, 1 May off and not told", "America/New_York", "0930-1600", -240 * minute,
                    {{false, 570, 960}}, false, first_of_may, 0};
const Market untold_monday{"New York, a Monday off and not told", "America/New_York", "0930-1600", -240 * minute,
                           {{false, 570, 960}}, false, 7, 0};

struct Tape {
    std::vector<Bar> rows, days, weeks;
    Millis end = 0;
};

bool trades(const Market& market, int date) {
    return market.weekends || (((date % 7) + 7) % 7 < 5 && date != market.off);
}

Millis at(const Market& market, int date, int minutes) {
    return monday + date * day + minutes * minute - market.ahead;
}

Tape tape_of(const Market& market) {
    Tape tape;
    int before = first_date - 1;
    while (!trades(market, before)) --before;
    int week = -1;
    for (int date = first_date; date < last_date; ++date) {
        if (!trades(market, date)) continue;
        const auto first = tape.rows.size();
        for (const auto& stretch : market.stretches)
            for (int minutes = stretch.from; minutes < stretch.to; minutes += step) {
                const double close = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({close - 0.5, close, close - 0.5, close, 1.0,
                                     at(market, stretch.evening_before ? before : date, minutes)});
            }
        before = date;
        // The exchange's own bars close a half and a quarter above the last row.
        const Bar opened = tape.rows[first];
        const double close = tape.rows.back().close;
        const double count = static_cast<double>(tape.rows.size() - first);
        tape.days.push_back({opened.open, close + 0.5, opened.open, close + 0.5, count, opened.timestamp});
        if ((date - first_date) / 7 != week) {
            week = (date - first_date) / 7;
            tape.weeks.push_back({opened.open, 0.0, opened.open, 0.0, 0.0, opened.timestamp});
        }
        tape.weeks.back().high = tape.weeks.back().close = close + 0.25;
        tape.weeks.back().volume += count;
    }
    tape.end = tape.rows.back().timestamp + step * minute;
    return tape;
}

enum Site { D, W, M, D_ahead, W_ahead, site_count };
constexpr const char* frames[] = {"D", "W", "M", "D", "W"};
constexpr const char* names[] = {"D", "W", "M", "D with lookahead", "W with lookahead"};

struct Shown {
    double index = na<double>(), opened = na<double>(), open = na<double>(), close = na<double>(),
           volume = na<double>();
};
struct Reading {
    Millis time;
    std::array<Shown, site_count> sites;
};
constexpr double Shown::*fields[] = {&Shown::index, &Shown::opened, &Shown::open, &Shown::close, &Shown::volume};

class Requests final : public source::PineStrategyHost {
public:
    std::vector<Reading> reads;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < site_count; ++id)
            register_security_eval(id, frames[id], input_tf_, id >= D_ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete && id < D_ahead) return;
        shown_[static_cast<std::size_t>(id)] = {static_cast<double>(pineforge::ta::bar_context().bar_index),
                                                static_cast<double>(bar.timestamp), bar.open, bar.close, bar.volume};
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, shown_}); }

private:
    std::array<Shown, site_count> shown_{};
};

// The rows from `first` on, in a range from `start` on if there is one. `files`: with the
// exchange's own days and weeks.
std::vector<Reading> run(const std::string& name, const Market& market, const Tape& tape, std::size_t first,
                         const char* chart, bool files, std::optional<Millis> start) {
    Requests host;
    auto handle = static_cast<pf_strategy_t>(&host);
    strategy_set_syminfo_timezone(handle, market.zone);
    strategy_set_syminfo_session(handle, market.hours);
    bool ready = !market.off_date || host.add_session_holiday(market.off_date);
    if (files)
        ready = ready && host.set_native_security_feed("D", tape.days.data(), static_cast<int>(tape.days.size()))
            && host.set_native_security_feed("W", tape.weeks.data(), static_cast<int>(tape.weeks.size()));
    if (start) {
        const pf_selected_window_config_v1 window{sizeof window, 1, *start, tape.end};
        ready = ready && strategy_set_selected_window_v1(handle, &window) == 0;
    }
    host.run(tape.rows.data() + first, static_cast<int>(tape.rows.size() - first), "15", chart);
    if (!ready || !host.last_error().empty() || host.last_run_status() != 0 || host.reads.empty()) {
        ++failures;
        std::printf("NOT COMPARED %s: %zu bars, status %d, %s\n", name.c_str(), host.reads.size(),
                    host.last_run_status(), host.last_error().c_str());
    }
    return host.reads;
}

std::string local(const Market& market, double ms) {
    if (is_na(ms)) return "na";
    static const char* const weekdays[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    const Millis minutes = (static_cast<Millis>(ms) - monday + market.ahead) / minute + 70 * 1440;
    const Millis date = minutes / 1440;
    char text[64];
    std::snprintf(text, sizeof text, "%s %+d %02d:%02d", weekdays[date % 7], static_cast<int>(date) - 70,
                  static_cast<int>(minutes % 1440 / 60), static_cast<int>(minutes % 60));
    return text;
}

// The first of the rows that a range from `start` on gets.
std::optional<std::size_t> planned(const std::string& name, const Market& market, const Tape& tape,
                                   const char* chart, Millis start, std::uint32_t warmup = 0) {
    SelectedPlanRequest request{};
    request.start_ms = start;
    request.end_ms = tape.end;
    request.fed_start_ms = tape.rows.front().timestamp;
    request.preroll_bars = warmup;
    request.input_tf = "15";
    request.script_tf = chart;
    request.engine_timezone = market.zone;
    request.session = market.hours;
    request.restart_periods_each_year = true;  // as the run counts them
    SymInfo symbol;
    symbol.timezone = market.zone;
    symbol.session = market.hours;
    if (market.off_date) symbol.session_holidays = {market.off_date};
    const SessionDates none{};
    const auto plan = market.off_date
        ? plan_selected_primary_with_days(tape.rows.data(), tape.rows.size(), request, {symbol, none, {}})
        : plan_selected_primary(tape.rows.data(), tape.rows.size(), request);
    if (plan.status == SelectedPlanStatus::Ok && plan.window_script_bars > 0 && plan.used_script_bars == warmup)
        return static_cast<std::size_t>(plan.trim_index);
    ++failures;
    std::printf("NOT COMPARED %s: plan %d %s\n", name.c_str(), static_cast<int>(plan.status), plan.option.c_str());
    return std::nullopt;
}

// Where a range shows something else than a run over the same rows, or nothing.
std::string other_than(const Market& market, const std::vector<Reading>& range, const std::vector<Reading>& file) {
    if (range.size() != file.size()) return "another count of bars";
    for (std::size_t i = 0; i < range.size(); ++i)
        for (std::size_t id = 0; id < site_count; ++id)
            for (const auto field : fields) {
                const auto &one = range[i].sites[id], &two = file[i].sites[id];
                if (range[i].time == file[i].time
                    && (one.*field == two.*field || (is_na(one.*field) && is_na(two.*field)))) continue;
                return local(market, static_cast<double>(range[i].time)) + ": " + names[id] + " opened "
                    + local(market, one.opened) + ", in the file " + local(market, two.opened);
            }
    return {};
}

void as_in_a_file() {
    constexpr int dates[] = {0, 1, 3, 6};  // Monday, Tuesday, the day behind the one off, Sunday
    constexpr int minutes[] = {0, 630, 930, 1260};
    int played = 0, apart = 0;
    for (const auto* market : {&new_york, &taipei, &all_day, &untold_monday}) {
        const auto tape = tape_of(*market);
        // A run knows a week without its Monday on a chart of weeks: there the bar itself is that week.
        const std::vector<const char*> charts = market == &untold_monday
            ? std::vector<const char*>{"1W"} : std::vector<const char*>{"60", "240", "1D", "1W"};
        for (const char* chart : charts)
            for (const int date : dates)
                for (const int from : minutes) {
                    const auto start = at(*market, date, from);
                    const std::string name = std::string(market->name) + ", chart of " + chart + ", a range from "
                        + local(*market, static_cast<double>(start));
                    const auto first = planned(name, *market, tape, chart, start);
                    for (const bool files : {false, true}) {
                        if (!first) continue;
                        const auto title = name + (files ? ", with the exchange's bars" : "");
                        const auto other = other_than(*market, run(title, *market, tape, *first, chart, files, start),
                                                      run(title, *market, tape, *first, chart, files, {}));
                        ++played;
                        if (other.empty()) continue;
                        ++failures;
                        if (++apart <= 12) std::printf("FAIL %s: %s\n", title.c_str(), other.c_str());
                    }
                }
    }
    if (apart) std::printf("%d of %d ranges show something else than the file\n", apart, played);
    // The one warm-up bar is the week without its Monday. It counts from that Monday on, as in the file.
    const auto tape = tape_of(untold_monday);
    const auto start = at(untold_monday, 14, 0);
    const std::string name = std::string(untold_monday.name) + ", chart of 1W, a range with that week for its warm-up";
    if (const auto first = planned(name, untold_monday, tape, "1W", start, 1)) {
        const auto other = other_than(untold_monday, run(name, untold_monday, tape, *first, "1W", false, start),
                                      run(name, untold_monday, tape, *first, "1W", false, {}));
        if (!other.empty()) {
            ++failures;
            std::printf("FAIL %s: %s\n", name.c_str(), other.c_str());
        }
    }
}

// May begins with a day off that nobody has told. From its first midnight on, a range has all
// of the month. On the first bar of June a request shows it, from the row of 2 May on.
void a_month_behind_a_day_off() {
    const auto tape = tape_of(untold);
    for (const char* chart : {"60", "1D"}) {
        const std::string name = std::string(untold.name) + ", chart of " + chart;
        const auto start = at(untold, first_of_may, 0);
        const auto first = planned(name, untold, tape, chart, start);
        if (!first) continue;
        const auto june = at(untold, third_of_june, 570);
        double last = na<double>();
        for (const auto& row : tape.rows)
            if (row.timestamp < june) last = row.close;
        Shown shown;
        for (const auto& reading : run(name, untold, tape, *first, chart, false, start))
            if (reading.time == june) shown = reading.sites[M];
        if (shown.open == tape.rows[*first].open && shown.close == last) continue;
        ++failures;
        std::printf("FAIL %s: on the first bar of June M is %g to %g, not %g to %g\n", name.c_str(), shown.open,
                    shown.close, tape.rows[*first].open, last);
    }
}

}  // namespace

int main() {
    as_in_a_file();
    a_month_behind_a_day_off();
    if (failures == 0) std::printf("test_range_data_begin_at_its_start: all cases passed\n");
    return failures == 0 ? 0 : 1;
}
