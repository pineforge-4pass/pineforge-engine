// SPDX-License-Identifier: Apache-2.0
// Which chart bars a range calculates, by the instants at which it starts and
// ends.
//
// docs/pages/public-contract.md: "a bar that opens before T is a warm-up bar, and
// a bar that opens at T or later is in the range", "Input rows are counted by
// their own time, so the bar that T cuts can have rows on both sides", and "The
// last bar of a range is the one that opens last before E, and it is whole".
// docs/pages/streaming.md: "A bar of days, weeks or months carries the opening of
// its first day with trading by session and lists".
//
// Each case runs the engine over all of its rows, with one calculation a bar and
// with one at every tick of the history. The planner's counts have to be the
// engine's, and the last bar that runs has to know that it is the last. Two cases
// read the money of a range that has bars without rows, one the money of a bar with
// other prices than its rows, and one the times that a script can ask for.
#include <pineforge/engine.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
constexpr std::int64_t monday = 1'704'067'200'000;  // 1 January 2024, 00:00 UTC
constexpr std::int64_t half_past_nine = 570 * minute;

int failures = 0;

void same(const std::string& name, const char* what, std::int64_t got, std::int64_t expected) {
    if (got == expected) return;
    ++failures;
    std::printf("FAIL %s: %s %lld, expected %lld\n", name.c_str(), what, static_cast<long long>(got),
                static_cast<long long>(expected));
}

// The opens of the bars that are calculated, each once, and of the first bar
// that is told to be the last.
class Opens final : public source::PineStrategyHost {
public:
    std::vector<std::int64_t> opens;
    std::int64_t last = 0;
    explicit Opens(bool every_tick) {
        source::PineStrategyConfig config{};
        if (every_tick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
        }
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar& bar) override {
        if (opens.empty() || opens.back() != bar.timestamp) opens.push_back(bar.timestamp);
        if (barstate_islast_ && last == 0) last = bar.timestamp;
    }
};

struct Case {
    const char* name;
    const char* input_tf;
    const char* chart_tf;
    const char* session;
    std::vector<std::int64_t> rows;   // the opens of the input bars
    std::vector<std::int64_t> daily;  // the stamps of a daily feed
    std::int64_t start, end;
    std::vector<std::int64_t> opens;  // the chart bars that have to be calculated
    std::int64_t rows_before, bars_before, rows_inside, bars_inside;
    bool sub_bars, every_tick;
    std::vector<std::int64_t> chart = {};  // the opens of the chart's own bars
    std::vector<std::int32_t> off = {};    // the days off, as YYYYMMDD
    bool planned = true;                   // whether a plan can know all of these bars
};

std::vector<Bar> bars_at(const std::vector<std::int64_t>& stamps) {
    std::vector<Bar> bars;
    for (const auto stamp : stamps) bars.push_back({10.0, 10.0, 10.0, 10.0, 1.0, stamp});
    return bars;
}

void run(const Case& c, bool every_tick) {
    const auto name = std::string(c.name) + (every_tick ? ", at every tick" : "");
    const auto rows = bars_at(c.rows);
    const auto daily = bars_at(c.daily);
    const auto chart = bars_at(c.chart);
    Opens host(every_tick);
    auto handle = static_cast<pf_strategy_t>(&host);
    strategy_set_syminfo_timezone(handle, "UTC");
    strategy_set_syminfo_session(handle, c.session);
    for (const auto date : c.off) same(name, "day off", host.add_session_holiday(date), true);
    if (!daily.empty())
        same(name, "daily feed", host.set_native_security_feed(
            "D", daily.data(), static_cast<int>(daily.size())), true);
    if (!chart.empty())
        same(name, "chart's own bars", host.set_chart_bars(
            chart.data(), static_cast<int>(chart.size())), true);
    const pf_selected_window_config_v1 window{sizeof window, 1, c.start, c.end};
    same(name, "range", strategy_set_selected_window_v1(handle, &window), 0);
    host.run(rows.data(), static_cast<int>(rows.size()), c.input_tf, c.chart_tf, c.sub_bars, 4,
             MagnifierDistribution::ENDPOINTS);
    if (!host.last_error().empty())
        std::printf("%s: %s\n", name.c_str(), host.last_error().c_str());
    same(name, "run status", host.last_run_status(), 0);

    same(name, "chart bars", static_cast<std::int64_t>(host.opens.size()),
         static_cast<std::int64_t>(c.opens.size()));
    for (std::size_t i = 0; i < host.opens.size() && i < c.opens.size(); ++i)
        same(name, "open", host.opens[i], c.opens[i]);
    same(name, "last bar", host.last, c.opens.back());
    if (every_tick)
        same(name, "bars reported", static_cast<std::int64_t>(host.history_tick_coverage().size()),
             static_cast<std::int64_t>(c.opens.size()));
    pf_selected_window_counts_v1 counts{};
    counts.struct_size = sizeof counts;
    counts.version = 1;
    same(name, "counts", strategy_selected_window_counts_v1(handle, &counts), 0);
    same(name, "rows before", static_cast<std::int64_t>(counts.preroll_input_bars), c.rows_before);
    same(name, "bars before", static_cast<std::int64_t>(counts.preroll_script_bars), c.bars_before);
    same(name, "rows inside", static_cast<std::int64_t>(counts.window_input_bars), c.rows_inside);
    same(name, "bars inside", static_cast<std::int64_t>(counts.window_script_bars), c.bars_inside);
}

void check(const Case& c) {
    run(c, false);
    if (c.every_tick) run(c, true);
    // Without a timeframe there is no plan. A plan counts the bars that have rows, so
    // it doesn't know of one that the chart alone has.
    if (!*c.chart_tf || !c.planned) return;

    // More warm-up is asked for than there is.
    const auto rows = bars_at(c.rows);
    SelectedPlanRequest request{};
    request.start_ms = c.start;
    request.end_ms = c.end;
    request.fed_start_ms = c.rows.front();
    request.preroll_bars = 100;
    request.input_tf = c.input_tf;
    request.script_tf = c.chart_tf;
    request.session = c.session;
    request.restart_periods_each_year = true;  // as the run counts them
    SymInfo market;
    market.timezone = "UTC";
    market.session = c.session;
    market.session_holidays = c.off;
    const SessionDates none{};
    const auto plan = c.off.empty() ? plan_selected_primary(rows.data(), rows.size(), request)
        : plan_selected_primary_with_days(rows.data(), rows.size(), request, {market, none, {}});
    same(c.name, "plan status", static_cast<int>(plan.status), 0);
    same(c.name, "planned rows before", static_cast<std::int64_t>(plan.preroll_input_bars), c.rows_before);
    same(c.name, "planned bars before", static_cast<std::int64_t>(plan.used_script_bars), c.bars_before);
    same(c.name, "planned rows inside", static_cast<std::int64_t>(plan.window_input_bars), c.rows_inside);
    same(c.name, "planned bars inside", static_cast<std::int64_t>(plan.window_script_bars), c.bars_inside);
}

// The half hours of `days` days that trade from 09:30 to 16:00, 13 a day.
std::vector<std::int64_t> half_hours(int days) {
    std::vector<std::int64_t> stamps;
    for (int d = 0; d < days; ++d)
        for (int i = 0; i < 13; ++i)
            stamps.push_back(monday + d * day + half_past_nine + i * 30 * minute);
    return stamps;
}

std::vector<std::int64_t> each_day(int days, std::int64_t at) {
    std::vector<std::int64_t> stamps;
    for (int d = 0; d < days; ++d) stamps.push_back(monday + d * day + at);
    return stamps;
}

// Monday's rows of `step` minutes, from minute `from` up to minute `to`.
std::vector<std::int64_t> monday_rows(int step, int from, int to) {
    std::vector<std::int64_t> stamps;
    for (int i = from; i < to; i += step) stamps.push_back(monday + i * minute);
    return stamps;
}

// Buys one unit at the close of the bar of 00:30, or never.
class Buyer final : public source::PineStrategyHost {
public:
    explicit Buyer(bool buys) : buys_(buys) {
        source::PineStrategyConfig config{};
        config.initial_capital = 1000.0;
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar& bar) override {
        if (buys_ && bar.timestamp == monday + 30 * minute) strategy_entry("L", true);
    }

private:
    bool buys_;
};

// The money of a range from 00:30 to the end of the last bar, on a chart of 30 minutes
// with bars of its own. pineforge.h on buy-and-hold: "bought at the first fill and held
// to the last close. Without a fill use the first open".
void money_of_own_bars(const char* name, bool buys, const std::vector<Bar>& rows, const std::vector<Bar>& chart,
                       double drop, double rise, double held) {
    Buyer host(buys);
    auto handle = static_cast<pf_strategy_t>(&host);
    strategy_set_syminfo_timezone(handle, "UTC");
    strategy_set_syminfo_session(handle, "24x7");
    strategy_set_syminfo_metadata(handle, "qty_step", 1.0);
    same(name, "chart's own bars", host.set_chart_bars(chart.data(), static_cast<int>(chart.size())), true);
    const pf_selected_window_config_v1 window{sizeof window, 1, monday + 30 * minute,
                                              chart.back().timestamp + 30 * minute};
    same(name, "range", strategy_set_selected_window_v1(handle, &window), 0);
    host.run(rows.data(), static_cast<int>(rows.size()), "1", "30", true, 4, MagnifierDistribution::ENDPOINTS);
    if (!host.last_error().empty()) std::printf("%s: %s\n", name, host.last_error().c_str());
    same(name, "run status", host.last_run_status(), 0);
    ReportC report{};
    host.fill_report(&report);
    const auto equity = report.metrics.equity;
    BacktestEngine::free_report(&report);
    const auto money = [&](const char* what, double got, double expected) {
        if (std::fabs(got - expected) < 1e-9) return;
        ++failures;
        std::printf("FAIL %s: %s %.17g, expected %.17g\n", name, what, got, expected);
    };
    money("largest drop", equity.max_equity_drawdown, drop);
    money("largest rise", equity.max_equity_runup, rise);
    money("buy-and-hold", equity.buy_hold_return, held);
}

// Only the bars of 00:00 and 01:30 have rows, all of them at 100. The others are chart
// bars too and walk their own four prices (docs/pages/magnifier.md), so they count in
// the largest drop and rise.
void money_of_bars_without_rows(const char* name, bool buys, double first_open, double drop, double rise,
                                double held) {
    std::vector<Bar> rows;
    for (const int from : {0, 90})
        for (const auto stamp : monday_rows(1, from, from + 30)) rows.push_back({100, 100, 100, 100, 1, stamp});
    money_of_own_bars(name, buys, rows,
                      {{100, 100, 100, 100, 1, monday},
                       {first_open, 100, first_open, 100, 1, monday + 30 * minute},
                       {100, 100, 90, 100, 1, monday + 60 * minute},
                       {100, 100, 100, 100, 1, monday + 90 * minute},
                       {100, 105, 100, 104, 1, monday + 120 * minute}}, drop, rise, held);
}

// The other times that a script reads: time("") of the bar ahead, the one of a request
// for the chart's own timeframe that is made during the run, and last_bar_time.
class Times final : public source::PineStrategyHost {
public:
    std::vector<std::int64_t> time, ahead, requested, last;
    explicit Times(const std::vector<Bar>& rows) : rows_(rows) {}
    void on_source_bar(const Bar& bar) override {
        if (!request_) request_.emplace(make_runtime_security_cursor("", false, false, false));
        for (; next_ < rows_.size() && rows_[next_].timestamp < chart_time_close(); ++next_)
            request_->feed({rows_[next_], next_, next_ + 1},
                           [&](const Bar& value, bool) { requested_ = value.timestamp; }, [] {});
        time.push_back(bar.timestamp);
        ahead.push_back(pine_time_offset(bar.timestamp, -1, "", "", "", 0, false));
        requested.push_back(requested_);
        last.push_back(last_bar_time_);
    }

private:
    const std::vector<Bar>& rows_;
    std::optional<source::PineRuntimeSecurityCursor> request_;
    std::uint64_t next_ = 0;
    std::int64_t requested_ = 0;
};

// Two weeks of half hours, and the chart's own bars of them. `opens` are the times that
// both bars show. They are the same in whatever way the script asks.
void times_of_two_weeks(const char* name, const std::vector<std::int64_t>& stamps,
                        const std::vector<std::int64_t>& chart, std::int32_t off, std::int64_t start,
                        std::int64_t end, const std::vector<std::int64_t>& opens) {
    const auto rows = bars_at(stamps), own = bars_at(chart);
    Times host(rows);
    auto handle = static_cast<pf_strategy_t>(&host);
    strategy_set_syminfo_timezone(handle, "UTC");
    strategy_set_syminfo_session(handle, "0930-1600");
    same(name, "day off", host.add_session_holiday(off), true);
    same(name, "chart's own bars", host.set_chart_bars(own.data(), static_cast<int>(own.size())), true);
    const pf_selected_window_config_v1 window{sizeof window, 1, start, end};
    same(name, "range", strategy_set_selected_window_v1(handle, &window), 0);
    host.run(rows.data(), static_cast<int>(rows.size()), "30", "1W");
    if (!host.last_error().empty()) std::printf("%s: %s\n", name, host.last_error().c_str());
    same(name, "run status", host.last_run_status(), 0);
    same(name, "chart bars", static_cast<std::int64_t>(host.time.size()), 2);
    if (host.time.size() != 2) return;
    for (std::size_t i = 0; i < 2; ++i) {
        same(name, "time", host.time[i], opens[i]);
        same(name, "time in the request", host.requested[i], opens[i]);
        same(name, "last_bar_time", host.last[i], opens[1]);
    }
    same(name, "time of the bar ahead", host.ahead[0], opens[1]);
}

// What the opening of a chart bar decides for its requests. With lookahead it is the last hour
// that has opened by then: of another symbol, asked for before the run and during it, and of the
// chart's own. An array holds the hours of that other symbol that close inside the chart bar.
class Requests final : public source::PineStrategyHost {
public:
    struct Read {
        std::int64_t time = 0, other = 0, during = 0, elements = 0, own = 0;
    };
    std::vector<Read> reads;
    explicit Requests(const std::vector<Bar>& rows) : rows_(rows) {}
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "TEST:OTHER", "60", input_tf_, true, false, false);
        register_security_lower_tf_eval(1, "TEST:OTHER", "60", input_tf_);
        register_security_eval(2, "60", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 0) now_.other = bar.timestamp;
        if (id == 1 && complete) now_.elements = security_lower_tf_sub_bar_index(id) + 1;
        if (id == 2) now_.own = bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        if (!request_) request_.emplace(make_runtime_security_cursor("TEST:OTHER", "60", true, false, false));
        for (; next_ < rows_.size() && rows_[next_].timestamp < chart_time_close(); ++next_)
            request_->feed({rows_[next_], next_, next_ + 1},
                           [&](const Bar& value, bool) { now_.during = value.timestamp; }, [] {});
        now_.time = bar.timestamp;
        reads.push_back(now_);
    }

private:
    const std::vector<Bar>& rows_;
    std::optional<source::PineRuntimeSecurityCursor> request_;
    std::uint64_t next_ = 0;
    Read now_{};
};

// The chart's own days are stamped at midnight and trade from 09:30 to 16:00. The other symbol
// never closes. A range that begins on Wednesday at 08:00 leaves Wednesday's stamp out: that day
// shows 09:30, and its requests go by that time. So the hour of 09:00 is the last one that has
// opened, seven hours close in the day from 10:00 on, and the chart's own hour of 09:30 opens
// with it. On the other days the chart's own hour is the last one of the day before. The other
// symbol's is that of 09:00 there, too, and the array has the same seven hours: with lookahead it is an
// hour that has begun when the chart bar opens, an array holds those that close inside the chart
// bar, and a bar "stamped at midnight carries only a date" (docs/pages/timeframes.md), here one that
// opens at 09:30.
// expectation corrected in the array: 16 hours -> 7, because 16 counted from midnight on. As recorded on
// TradingView, an array on the days of a US share has nothing from ahead of their opening.
void requests_of_stamped_days() {
    const char* const name = "the requests of a day stamped before the start";
    const auto rows = bars_at(half_hours(4)), own = bars_at(each_day(4, 0));
    std::vector<Bar> hours;
    std::vector<std::int64_t> closes;
    for (int i = 0; i < 4 * 24; ++i) {
        hours.push_back({10.0, 10.0, 10.0, 10.0, 1.0, monday + i * 60 * minute});
        closes.push_back(hours.back().timestamp + 60 * minute);
    }
    Requests host(rows);
    auto handle = static_cast<pf_strategy_t>(&host);
    strategy_set_syminfo_timezone(handle, "UTC");
    strategy_set_syminfo_session(handle, "0930-1600");
    same(name, "chart's own bars", host.set_chart_bars(own.data(), static_cast<int>(own.size())), true);
    same(name, "the other symbol's bars", host.set_symbol_feed("TEST:OTHER", "60", hours.data(), closes.data(),
                                                               static_cast<int>(hours.size())), true);
    const pf_selected_window_config_v1 window{sizeof window, 1, monday + 2 * day + 480 * minute, monday + 4 * day};
    same(name, "range", strategy_set_selected_window_v1(handle, &window), 0);
    host.run(rows.data(), static_cast<int>(rows.size()), "30", "1D");
    if (!host.last_error().empty()) std::printf("%s: %s\n", name, host.last_error().c_str());
    same(name, "run status", host.last_run_status(), 0);
    same(name, "chart bars", static_cast<std::int64_t>(host.reads.size()), 4);
    if (host.reads.size() != 4) return;
    for (int d = 0; d < 4; ++d) {
        const auto& got = host.reads[static_cast<std::size_t>(d)];
        const auto midnight = monday + d * day;
        const bool cut = d == 2;
        same(name, "time", got.time, cut ? midnight + half_past_nine : midnight);
        same(name, "the other symbol's hour", got.other, midnight + 540 * minute);
        same(name, "the other symbol's hour, asked for during the run", got.during, got.other);
        same(name, "hours in the array", got.elements, 7);
        // The first day has none before it.
        same(name, "the chart's own hour", got.own,
             cut ? midnight + half_past_nine : d == 0 ? 0 : midnight - 510 * minute);
    }
}

}  // namespace

int main() {
    // Monday to Friday, from Wednesday 00:00 to the open of the next Monday.
    // Tuesday closed at 16:00, so it is whole: 2 days of 13 rows before the
    // start, 3 days after it.
    check({"midnight after a day that closed", "30", "1D", "0930-1600", half_hours(5), {},
           monday + 2 * day, monday + 7 * day + half_past_nine, each_day(5, half_past_nine),
           26, 2, 39, 3, false, true});

    // Daily bars with a stamp at midnight. The start is the stamp of Wednesday,
    // which is a chart bar of its own.
    check({"daily bars stamped at midnight", "1D", "1D", "0930-1600", each_day(5, 0), {},
           monday + 2 * day, monday + 5 * day, each_day(5, 0), 2, 2, 3, 3, false, true});

    // One bar and no timeframe.
    check({"a single bar", "", "", "24x7", {monday}, {}, monday, monday + day, {monday},
           0, 0, 1, 1, false, false});

    // A daily feed stamps each day at midnight. The range starts at 09:30 on
    // the first day, and that day belongs to it: it keeps its open of 09:30.
    check({"a daily feed's stamp before the start", "30", "1D", "0930-1600", half_hours(3),
           each_day(3, 0), monday + half_past_nine, monday + 3 * day + half_past_nine,
           {monday + half_past_nine, monday + day, monday + 2 * day}, 0, 0, 39, 3, false, true});

    // The same feed beside the chart's own days, which open at 09:30. Their times lead.
    check({"the chart's own days beside a daily feed", "30", "1D", "0930-1600", half_hours(3),
           each_day(3, 0), monday + half_past_nine, monday + 3 * day + half_past_nine,
           each_day(3, half_past_nine), 0, 0, 39, 3, false, true, each_day(3, half_past_nine)});

    // Rows of 2 minutes, chart bars of 15, a start at 00:20. It cuts the bar of
    // 00:15, the last one before the range. 10 rows come before the start, up to
    // 00:18, and 20 from there on.
    check({"rows that cross a chart bar's end", "2", "15", "24x7", monday_rows(2, 0, 60), {},
           monday + 20 * minute, monday + 60 * minute, monday_rows(15, 0, 60), 10, 2, 20, 2, true, true});

    // Rows of 1 minute walk a chart bar of 15 in steps of 2 minutes. The step
    // from 00:14 to 00:16 belongs to the bar of 00:15, so that bar's walk begins
    // before its open. A start at 00:20 cuts it: 20 rows before, 40 after.
    check({"a cut bar whose walk begins before its open", "1", "15", "24x7", monday_rows(1, 0, 60), {},
           monday + 20 * minute, monday + 60 * minute, monday_rows(15, 0, 60), 20, 2, 40, 2, true, true});

    // The same for the bar of 00:45, whose walk begins at 00:44. A start at 00:35
    // cuts the bar of 00:30, so this one alone is in the range: 35 rows, then 25.
    check({"a whole bar whose walk begins in the cut one", "1", "15", "24x7", monday_rows(1, 0, 60), {},
           monday + 35 * minute, monday + 60 * minute, monday_rows(15, 0, 60), 35, 3, 25, 1, true, true});

    // The chart's own bars are handed in, and the one of 00:30 has no rows. A start
    // at 00:40 cuts it, so it is the second bar before the range. 30 rows stay before
    // the start, and 60 follow from 01:00 on. The bars of 02:00 and 02:30 have none
    // either. The range ends at 02:00, so they are not part of it.
    auto half_an_hour_missing = monday_rows(1, 0, 120);
    half_an_hour_missing.erase(half_an_hour_missing.begin() + 30, half_an_hour_missing.begin() + 60);
    check({"a cut bar without rows", "1", "30", "24x7", half_an_hour_missing, {},
           monday + 40 * minute, monday + 120 * minute, monday_rows(30, 0, 120), 30, 2, 60, 2, true, true,
           monday_rows(30, 0, 180), {}, false});

    // The chart's own days are stamped at midnight and trade from 09:30 on. The range goes
    // from Wednesday, 08:00, to Friday, 08:00. Both lie between the two times of a day, so
    // Wednesday opens in the range, at 09:30, and Friday behind it. Friday has no rows. It
    // is the same where Wednesday has none.
    auto without_wednesday = half_hours(4);
    without_wednesday.erase(without_wednesday.begin() + 26, without_wednesday.begin() + 39);
    const std::vector<std::int64_t> four_days{monday, monday + day, monday + 2 * day + half_past_nine,
                                              monday + 3 * day};
    check({"a day stamped before the start", "30", "1D", "0930-1600", half_hours(4), {},
           monday + 2 * day + 480 * minute, monday + 4 * day + 480 * minute, four_days, 26, 2, 26, 2,
           true, true, each_day(5, 0)});
    check({"a day without rows, stamped before the start", "30", "1D", "0930-1600", without_wednesday, {},
           monday + 2 * day + 480 * minute, monday + 4 * day + 480 * minute, four_days, 26, 2, 13, 2,
           true, true, each_day(5, 0), {}, false});
    requests_of_stamped_days();

    // The unit bought at 100 falls to 90 and rises to 105. The capital of 1000 buys
    // ten at 100 and holds them to 104. Without a purchase it goes from 80 to 104.
    money_of_bars_without_rows("a purchase among bars without rows", true, 100, 10, 5, 40);
    money_of_bars_without_rows("no purchase among bars without rows", false, 80, 0, 0, 300);

    // A range of one bar. Its rows stay at 10, and the chart's own bar goes from 8 to
    // 10.4: three tenths of 1000.
    money_of_own_bars("a bar with other prices than its rows", false, bars_at(monday_rows(1, 0, 60)),
                      {{10, 10, 10, 10, 1, monday}, {8, 11, 8, 10.4, 1, monday + 30 * minute}}, 0, 0, 300);

    // An end at 00:40. The bar of 00:30 is the last one and takes its rows up to
    // 00:44. Where they stop at 00:39 it is not finished, so it does not run. At
    // every tick an unfinished bar refuses the run, as it does without a range.
    check({"an end inside a bar", "1", "15", "24x7", monday_rows(1, 0, 45), {},
           monday + 15 * minute, monday + 40 * minute,
           {monday, monday + 15 * minute, monday + 30 * minute}, 15, 1, 30, 2, false, true});
    check({"rows that stop at the end", "1", "15", "24x7", monday_rows(1, 0, 40), {},
           monday + 15 * minute, monday + 40 * minute, {monday, monday + 15 * minute},
           15, 1, 25, 1, false, false});

    // Rows of 2 minutes and an end at 00:46. The bar of 00:45 has the row of
    // 00:44, and it is the last one: all 30 rows run.
    check({"an end after a row that crosses into its bar", "2", "15", "24x7", monday_rows(2, 0, 60), {},
           monday, monday + 46 * minute,
           {monday, monday + 15 * minute, monday + 30 * minute, monday + 45 * minute},
           0, 0, 30, 4, true, true});

    // An end on Wednesday at 12:00, with all rows of the three days.
    check({"an end inside a day", "30", "1D", "0930-1600", half_hours(3), {},
           monday + day, monday + 2 * day + 720 * minute, each_day(3, half_past_nine),
           13, 1, 26, 2, false, true});

    // Tuesday lacks its last 3 rows, and Wednesday stops at 12:00 after 5. The
    // first row of Wednesday finishes Tuesday. Nothing finishes Wednesday.
    auto short_days = half_hours(3);
    short_days.resize(31);
    short_days.erase(short_days.begin() + 23, short_days.begin() + 26);
    check({"days without their last rows", "30", "1D", "0930-1600", short_days, {},
           monday + day, monday + 2 * day + 720 * minute, each_day(2, half_past_nine),
           13, 1, 15, 1, false, false});

    // Wednesday trades from 13:30 only, and the daily feed stamps it so. By the
    // calendar it opens at 09:30, before the end at 12:00: it runs with its 5
    // rows and keeps that open.
    auto late_day = half_hours(3);
    late_day.erase(late_day.begin() + 26, late_day.begin() + 34);
    check({"a daily feed's stamp after the end", "30", "1D", "0930-1600", late_day,
           {monday + half_past_nine, monday + day + half_past_nine, monday + 2 * day + 810 * minute},
           monday + day, monday + 2 * day + 720 * minute, each_day(3, half_past_nine),
           13, 1, 18, 2, false, true});

    // Daily bars with a stamp at midnight, and an end on Friday at 12:00. Friday's
    // bar is a chart bar of its own, stamped before the end.
    check({"an end after the stamp of a daily bar", "1D", "1D", "0930-1600", each_day(5, 0), {},
           monday + 2 * day, monday + 4 * day + 720 * minute, each_day(5, 0), 2, 2, 3, 3, false, true});

    // The days of three weeks, from the second Monday to the third Friday at
    // 12:00: 5 days before the start and 10 after it.
    std::vector<std::int64_t> weekdays;
    for (int d = 0; d < 19; ++d)
        if (d % 7 < 5) weekdays.push_back(monday + d * day + half_past_nine);
    check({"an end inside the last day of a week", "1D", "1W", "0930-1600", weekdays, {},
           monday + 7 * day + half_past_nine, monday + 18 * day + 720 * minute,
           {monday + half_past_nine, monday + 7 * day + half_past_nine,
            monday + 14 * day + half_past_nine}, 5, 1, 10, 2, false, false});

    // Six weeks from 6 January 2025, the first Monday of its year, where bars of
    // two weeks begin anew. The start on the fourth Monday cuts the second bar, the
    // last one before the range. Each week has 5 days of 13 rows: three weeks come
    // before the start and three after it.
    const auto first_monday = monday + 371 * day;
    std::vector<std::int64_t> six_weeks;
    for (int d = 0; d < 42; ++d)
        for (int i = 0; d % 7 < 5 && i < 13; ++i)
            six_weeks.push_back(first_monday + d * day + half_past_nine + i * 30 * minute);
    check({"a start inside a bar of two weeks", "30", "2W", "0930-1600", six_weeks, {},
           first_monday + 21 * day + half_past_nine, first_monday + 42 * day,
           {first_monday + half_past_nine, first_monday + 14 * day + half_past_nine,
            first_monday + 28 * day + half_past_nine},
           195, 2, 195, 1, false, true});

    // An end on Saturday at midnight, when Friday has closed.
    check({"an end at midnight after a day that closed", "30", "1D", "0930-1600", half_hours(5), {},
           monday + 2 * day, monday + 5 * day, each_day(5, half_past_nine),
           26, 2, 39, 3, false, true});

    // Monday and Tuesday, each with a row at 16:00, the print at the close. It is a
    // bar of its own: a day has 27 rows of 15 minutes and 14 bars.
    std::vector<std::int64_t> quarters, bars_with_print;
    for (int d = 0; d < 2; ++d) {
        for (int i = 0; i < 27; ++i) quarters.push_back(monday + d * day + half_past_nine + i * 15 * minute);
        for (int i = 0; i < 14; ++i) bars_with_print.push_back(monday + d * day + half_past_nine + i * 30 * minute);
    }
    check({"a print at the close", "15", "30", "0930-1600", quarters, {},
           monday + day + half_past_nine, monday + 2 * day, bars_with_print,
           27, 14, 27, 14, false, false});

    // A start and an end inside the bar of 00:15, which opened before the start, so
    // the range has no bar. The rows stop at the end. The bar has only 5 of them, and
    // as the last one before a range it runs all the same. A calculation at every tick
    // needs all 15.
    check({"a range inside one bar", "1", "15", "24x7", monday_rows(1, 0, 20), {},
           monday + 16 * minute, monday + 20 * minute, {monday, monday + 15 * minute},
           16, 2, 4, 0, false, false});

    // With all 15 it runs at every tick, too. The range ends where the bar does.
    check({"a range that ends with the bar that it cuts", "1", "15", "24x7", monday_rows(1, 0, 30), {},
           monday + 16 * minute, monday + 30 * minute, {monday, monday + 15 * minute},
           16, 2, 14, 0, false, true});

    // The rows begin at 00:05. The bar of 00:00 has the 10 that are there, as in
    // a run without a range. A calculation at every tick needs all 15.
    check({"rows that begin inside a bar", "1", "15", "24x7", monday_rows(1, 5, 60), {},
           monday + 15 * minute, monday + 60 * minute,
           {monday, monday + 15 * minute, monday + 30 * minute, monday + 45 * minute},
           10, 1, 45, 3, false, false});

    // The weekdays of May and June 2024. 1 June is a Saturday, so June opens with
    // Monday, the 3rd, and a start on that day keeps all of its 20 days. May has 23.
    std::vector<std::int64_t> two_months;
    for (int d = 121; d < 182; ++d)
        if (d % 7 < 5) two_months.push_back(monday + d * day + half_past_nine);
    check({"a month that begins on a Saturday", "1D", "1M", "0930-1600", two_months, {},
           monday + 154 * day, monday + 182 * day,
           {monday + 121 * day + half_past_nine, monday + 154 * day + half_past_nine},
           23, 1, 20, 1, false, false});

    // Three weeks from 8 January, and Monday, the 15th, is off. The second week
    // opens with Tuesday, so a start on Tuesday keeps it whole: 5 days before the
    // start, then 4 and 5. The days have 13 rows each.
    std::vector<std::int64_t> three_weeks;
    for (int d = 7; d < 26; ++d)
        for (int i = 0; d % 7 < 5 && d != 14 && i < 13; ++i)
            three_weeks.push_back(monday + d * day + half_past_nine + i * 30 * minute);
    const std::vector<std::int64_t> opens{monday + 7 * day + half_past_nine, monday + 15 * day + half_past_nine,
                                          monday + 21 * day + half_past_nine};
    check({"a week whose Monday is off", "30", "1W", "0930-1600", three_weeks, {},
           monday + 15 * day, monday + 26 * day, opens, 65, 1, 117, 2, false, true, {}, {20240115}});

    // The chart's own bar of that week is stamped on the day off. That stamp lies
    // before the start, and the bar's trades must not: it opens with Tuesday too.
    check({"a chart's own bar stamped on the day off", "30", "1W", "0930-1600", three_weeks, {},
           monday + 15 * day, monday + 26 * day, opens, 65, 1, 117, 2, false, true,
           {opens[0], monday + 14 * day + half_past_nine, opens[2]}, {20240115}});
    // Without rows that week's bar opens with Tuesday all the same.
    auto week_missing = three_weeks;
    week_missing.erase(week_missing.begin() + 65, week_missing.begin() + 117);
    check({"a week without rows, stamped on the day off", "30", "1W", "0930-1600", week_missing, {},
           monday + 15 * day, monday + 26 * day, opens, 65, 1, 65, 2, true, false,
           {opens[0], monday + 14 * day + half_past_nine, opens[2]}, {20240115}, false});
    times_of_two_weeks("the times of a bar stamped on the day off",
                       {three_weeks.begin(), three_weeks.begin() + 117},
                       {opens[0], monday + 14 * day + half_past_nine}, 20240115, monday + 15 * day,
                       monday + 19 * day, opens);

    // Only that week, from the instant at which it opens.
    check({"a range of one week whose Monday is off", "30", "1W", "0930-1600",
           {three_weeks.begin() + 65, three_weeks.begin() + 117}, {},
           opens[1], monday + 19 * day, {opens[1]}, 0, 0, 52, 1, false, true, {}, {20240115}});

    // Friday, the 12th, is off and trades. docs/pages/timeframes.md: "Trading on any other
    // date that is off belongs to the next trading date", so it opens the second week. A
    // start on Monday cuts that week, the last one before the range: 4 days, then Friday's,
    // before the start, and 5 and 5 after it.
    std::vector<std::int64_t> with_friday;
    for (int d = 7; d < 26; ++d)
        for (int i = 0; d % 7 < 5 && i < 13; ++i)
            with_friday.push_back(monday + d * day + half_past_nine + i * 30 * minute);
    check({"a start inside a week that trading on a day off has opened", "30", "1W", "0930-1600", with_friday, {},
           monday + 14 * day, monday + 26 * day, {opens[0], monday + 11 * day + half_past_nine, opens[2]},
           65, 2, 130, 1, false, true, {}, {20240112}});

    if (failures == 0) std::printf("test_range_start: all cases passed\n");
    return failures == 0 ? 0 : 1;
}
