// SPDX-License-Identifier: Apache-2.0
// Which chart bar is a run's last one, and whether it runs, when the chart's
// bars are joined from smaller ones.
//
// docs/pages/lifecycle.md: "An unfinished bar is not calculated, on every
// timeframe". The last bar is over when the rows reach its end by the market's
// hours, when the days that the run was given leave no trading in it behind its
// last row, or when the chart's own bar or a later one was handed in.
//
// The same page on series_end_ms: "The last bar is then the one that opens last
// at or before that time, as the chart shows its opens, and it is whole".
//
// docs/pages/native-engine.md on a last bar that the market's hours or the days
// that a run lists have ended: "Both hold in a selected window too".
//
// docs/pages/timeframes.md on rows that came without a timeframe: "When more of
// these distances are as long as its bars than shorter, the bars are the chart's
// own, and nothing is asked".
//
// The dates, hours and prices are made up.
#include <pineforge/native_host.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day = 1440 * minute;

// Dates of January 2030: the 1st is a Tuesday, the 7th a Monday. The 45th is
// the 14th of February.
constexpr Stamp at(int date, int clock) {
    return 1'893'456'000'000 + (date - 1) * day + (clock / 100 * 60 + clock % 100) * minute;
}

// The opens of the bars that are calculated and of those that are told to be
// the last, each once. An order to buy at 150 waits from the first one on.
class Script final : public source::PineStrategyHost {
public:
    std::vector<Stamp> opens, last;

    explicit Script(bool every_tick) {
        source::PineStrategyConfig config{};
        if (every_tick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
        }
        configure_pine_strategy(config);
    }
    void on_source_bar(const Bar& bar) override {
        strategy_entry("L", true, na<double>(), 150.0, 1.0);
        if (opens.empty() || opens.back() != bar.timestamp) opens.push_back(bar.timestamp);
        if (barstate_islast_ && (last.empty() || last.back() != bar.timestamp)) last.push_back(bar.timestamp);
    }
};

// What a run is told about the market's days: dates without trading, dates that
// close at 13:00, and the trading dates of a calendar.
struct Days {
    std::vector<int> off = {}, early = {}, calendar = {};
};

struct Case {
    const char* name;
    const char* input_tf;
    const char* chart_tf;
    const char* hours;
    std::vector<Stamp> rows;   // the opens of the input bars
    std::vector<Stamp> opens;  // the chart bars that have to be calculated
    bool every_tick;           // also with a calculation at every tick
    Days days = {};
    std::vector<Stamp> own = {};  // the chart's own bars
    Stamp high = 0;               // the row that reaches the order's price
    Stamp end = 0;                // series_end_ms
    bool magnified = false;
    bool fills = false;           // whether the order fills there
    bool everywhere = false;      // over a range and by a C++ strategy, too
    bool ranged = false;          // over a range, too, but not by a C++ strategy: its bars of two days are other pairs
};

// The opens of the bars that a C++ strategy calculates.
class Program final : public NativeStrategyHost {
public:
    std::vector<Stamp> opens;

    explicit Program(const Case& c) {
        NativeRunSpec spec;
        spec.identity = {"last-chart-bar", 1};
        spec.input_tf = c.input_tf;
        spec.script_tf = c.chart_tf;
        spec.tickerid = "TEST:LAST";
        spec.timezone = "UTC";
        spec.session = c.hours;
        for (const int date : c.days.off) spec.session_holidays.push_back(20300100 + date);
        for (const int date : c.days.early) spec.session_corrections.emplace_back(20300100 + date, "0930-1300");
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        // A range compares the recorded points with its bars.
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        (void)configure_native(spec);
    }

private:
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        opens.push_back(context.script_bar_open_ms);
    }
};

// Every price is 100, and at the row `high` it is 200.
std::vector<Bar> bars_at(const std::vector<Stamp>& stamps, Stamp high) {
    std::vector<Bar> bars;
    for (const auto stamp : stamps) {
        const double price = stamp == high ? 200.0 : 100.0;
        bars.push_back({price, price, price, price, 1.0, stamp});
    }
    return bars;
}

bool give(Script& script, const Days& days) {
    bool ok = true;
    for (const int date : days.off) ok &= script.add_session_holiday(20300100 + date);
    if (days.calendar.empty()) {
        for (const int date : days.early) ok &= script.add_session_correction(20300100 + date, "0930-1300");
        return ok;
    }
    std::vector<std::pair<Stamp, Stamp>> dates;
    for (const int date : days.calendar) dates.emplace_back(at(date, 930), at(date, 1600));
    for (const int date : days.early)
        for (auto& listed : dates)
            if (listed.first == at(date, 930)) listed.second = at(date, 1300);
    return ok && script.set_symbol_calendar(std::move(dates));
}

// The dates and times of day, as in "7 09:30, 14 09:30".
std::string text(const std::vector<Stamp>& stamps) {
    std::string out;
    for (const auto stamp : stamps) {
        const auto minutes = (stamp - at(1, 0)) / minute;
        char one[48];
        std::snprintf(one, sizeof one, "%s%lld %02lld:%02lld", out.empty() ? "" : ", ",
                      static_cast<long long>(minutes / 1440 + 1), static_cast<long long>(minutes / 60 % 24),
                      static_cast<long long>(minutes % 60));
        out += one;
    }
    return out;
}

// A range from the first chart bar on that ends right behind the last row.
bool set_range(pf_strategy_t script, const Case& c) {
    const pf_selected_window_config_v1 range{sizeof range, 1, c.opens.front(), c.rows.back() + 1};
    return strategy_set_selected_window_v1(script, &range) == 0;
}

bool run(const Case& c, bool every_tick, bool in_range) {
    const auto name = std::string(c.name) + (every_tick ? ", at every tick" : "") + (in_range ? ", over a range" : "");
    Script script(every_tick);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(c.hours);
    bool ok = give(script, c.days);
    const auto own = bars_at(c.own, 0);
    if (!own.empty()) ok &= script.set_chart_bars(own.data(), static_cast<int>(own.size()));
    if (c.end) script.set_syminfo_metadata("series_end_ms", static_cast<double>(c.end));
    if (in_range) ok &= set_range(&script, c);
    const auto rows = bars_at(c.rows, c.high);
    if (ok) script.run(rows.data(), static_cast<int>(rows.size()), c.input_tf, c.chart_tf, c.magnified ? 1 : -1);
    if (!ok || script.last_run_status() != 0 || !script.last_error().empty()) {
        std::printf("NOT COMPARED %s: expected a run without an error, got %s'%s'\n", name.c_str(),
                    ok ? "" : "a refusal, ", script.last_error().c_str());
        return false;
    }
    const auto same = [&](const char* what, const std::string& got, const std::string& expected) {
        if (got == expected) return;
        std::printf("FAIL %s: %s %s, expected %s\n", name.c_str(), what, got.c_str(), expected.c_str());
        ok = false;
    };
    same("calculated bars", text(script.opens), text(c.opens));
    same("the last bar", text(script.last), text({c.opens.back()}));
    if (every_tick)
        same("bars in the report", std::to_string(script.history_tick_coverage().size()),
             std::to_string(c.opens.size()));
    same("lots held", std::to_string(script.live_position_size()), std::to_string(c.fills ? 1.0 : 0.0));
    return ok;
}

bool run_program(const Case& c, bool in_range) {
    Program program(c);
    const bool ok = !in_range || set_range(&program, c);
    const auto rows = bars_at(c.rows, c.high);
    if (ok) program.run(rows.data(), static_cast<int>(rows.size()), c.input_tf, c.chart_tf);
    const auto got = text(program.opens), expected = text(c.opens);
    if (ok && program.last_run_status() == 0 && program.last_error().empty() && got == expected) return true;
    std::printf("FAIL %s, by a C++ strategy%s: calculated bars %s, expected %s, and the error '%s'\n", c.name,
                in_range ? ", over a range" : "", got.c_str(), expected.c_str(), program.last_error().c_str());
    return false;
}

// The rows of `step` minutes from `from` until before `until`.
std::vector<Stamp> rows(int step, Stamp from, Stamp until) {
    std::vector<Stamp> stamps;
    for (auto stamp = from; stamp < until; stamp += step * minute) stamps.push_back(stamp);
    return stamps;
}

// One row a day at 09:30, Monday the 7th to Friday the 11th and Monday the 14th
// to `last`.
std::vector<Stamp> daily(int last) {
    auto stamps = rows(1440, at(7, 930), at(12, 0));
    for (const auto stamp : rows(1440, at(14, 930), at(last + 1, 0))) stamps.push_back(stamp);
    return stamps;
}

// The half hours of the same days from 09:30 to 16:00, on Friday the 18th until
// 13:00.
std::vector<Stamp> half_hours() {
    std::vector<Stamp> stamps;
    for (const auto open : daily(18))
        for (const auto stamp : rows(30, open, open == at(18, 930) ? at(18, 1300) : open + 390 * minute))
            stamps.push_back(stamp);
    return stamps;
}

std::vector<Stamp> joined(std::vector<Stamp> first, const std::vector<Stamp>& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}

// The hours of three days that trade from 18:00 to 17:00 the next day, from
// Monday the 7th on.
std::vector<Stamp> evenings() {
    return joined(joined(rows(60, at(7, 1800), at(8, 1700)), rows(60, at(8, 1800), at(9, 1700))),
                  rows(60, at(9, 1800), at(10, 1700)));
}

// The half hours of the weekdays from one date to another, each with the night
// in front of it: from 19:00 to 07:45, a Monday's on Sunday, and from 08:30 to
// 13:20. The 5th is a Saturday.
std::vector<Stamp> nights_and_days(int first, int last) {
    std::vector<Stamp> stamps;
    for (int date = first; date <= last; ++date)
        if (date % 7 != 5 && date % 7 != 6)
            stamps = joined(joined(stamps, rows(30, at(date - 1, 1900), at(date, 745))),
                            rows(30, at(date, 830), at(date, 1320)));
    return stamps;
}

// A live run goes on, and a range has an end of its own: neither reads the end
// at the first of the two days.
bool goes_on(const char* name, bool live) {
    Script script(false);
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("24x7");
    script.set_syminfo_metadata("series_end_ms", static_cast<double>(at(7, 0)));
    const auto bars = bars_at(rows(60, at(7, 0), at(9, 0)), 0);
    const auto next = bars_at({at(9, 0)}, 0);
    const int n = static_cast<int>(bars.size());
    const pf_selected_window_config_v1 range{sizeof range, 1, at(7, 0), at(9, 0)};
    bool ok = false;
    if (live) {
        ok = script.stream_begin(bars.data(), n, "60", "1D") && script.stream_push_bar(next.front());
    } else if (strategy_set_selected_window_v1(static_cast<pf_strategy_t>(&script), &range) == 0) {
        script.run(bars.data(), n, "60", "1D");
        ok = script.last_run_status() == 0;
    }
    if (!ok || !script.last_error().empty()) {
        std::printf("NOT COMPARED %s: expected a run without an error, got '%s'\n", name,
                    script.last_error().c_str());
        return false;
    }
    const auto expected = text({at(7, 0), at(8, 0)});
    if (text(script.opens) == expected) return true;
    std::printf("FAIL %s: calculated bars %s, expected %s\n", name, text(script.opens).c_str(), expected.c_str());
    return false;
}

}  // namespace

int main() {
    const char* const all_day = "24x7";
    const char* const stock = "0930-1600";
    const char* const corn = "1900-0745,0830-1320";
    const std::vector<Stamp> two_weeks{at(7, 930), at(14, 930)};
    const std::vector<Stamp> short_day{at(7, 930), at(7, 1030), at(7, 1130), at(7, 1230)};
    // The first days of January, February and March: 31 and 28 days lie between
    // them. Then bars of three trading days, from a Monday, a Thursday, a
    // Tuesday, a Friday, a Wednesday and a Monday: three and five days. Then two
    // bars a day: 4 and 20 hours.
    const std::vector<Stamp> months{at(1, 0), at(32, 0), at(60, 0)};
    const std::vector<Stamp> three_days{at(7, 930), at(10, 930), at(15, 930), at(18, 930), at(23, 930), at(28, 930)};
    const std::vector<Stamp> four_hours{at(7, 930), at(7, 1330), at(8, 930), at(8, 1330)};
    const Case cases[] = {
        // The rows stop inside a bar, and nothing says that it is over: it does
        // not run, and the order does not fill in its rows.
        {"half a day", "60", "1D", all_day, rows(60, at(7, 0), at(8, 1200)), {at(7, 0)}, true,
         {}, {}, at(8, 600)},
        {"three days of a week", "60", "1W", all_day, rows(60, at(7, 0), at(17, 0)), {at(7, 0)}, true},
        {"thirteen days of a month", "60", "1M", all_day, rows(60, at(1, 0), at(45, 0)), {at(1, 0)}, true},
        // One bar has the 1st to the 3rd, the next one begins on the 4th.
        {"a day and a half of three days", "60", "3D", all_day, rows(60, at(1, 0), at(5, 1200)), {at(1, 0)},
         true},

        // The market's hours. Without any, a week goes on until Sunday at
        // midnight. The hours of a stock end it on Friday at 16:00.
        {"Friday's row without hours", "1D", "1W", all_day, daily(18), {at(7, 0)}, false},
        {"Friday's row with hours", "1D", "1W", stock, daily(18), two_weeks, false},
        // The hours leave the 12th out, a Saturday. "Its trading ends at the close
        // that the hours have on any other date", and "if its rows end earlier, the
        // bar of that day waits". With hours of its own it ends at 13:00.
        // expectation corrected: the 11th alone -> the 11th and the 12th, because
        // such a date is over at the usual close. 1.16.0 calculated this bar, too.
        {"a Saturday that trades", "30", "1D", stock,
         joined(rows(30, at(11, 930), at(11, 1600)), rows(30, at(12, 930), at(12, 1600))),
         {at(11, 930), at(12, 930)}, true, {}, {}, 0, 0, false, false, true},
        {"a Saturday whose rows end at 13:00", "30", "1D", stock,
         joined(rows(30, at(11, 930), at(11, 1600)), rows(30, at(12, 930), at(12, 1300))), {at(11, 930)}, true,
         {}, {}, 0, 0, false, false, true},
        {"a Saturday whose rows end at a break", "30", "1D", "0900-1130,1230-1500",
         joined(joined(rows(30, at(11, 900), at(11, 1130)), rows(30, at(11, 1230), at(11, 1500))),
                rows(30, at(12, 900), at(12, 1130))),
         {at(11, 900)}, true, {}, {}, 0, 0, false, false, true},
        // The hour from 15:30 has half an hour of trading.
        {"a Saturday on an hour chart", "30", "60", stock,
         joined(rows(30, at(11, 1430), at(11, 1600)), rows(30, at(12, 1430), at(12, 1600))),
         {at(11, 1430), at(11, 1530), at(12, 1430), at(12, 1530)}, false, {}, {}, 0, 0, false, false, true},
        {"a Saturday with hours of its own", "30", "1D", stock,
         joined(rows(30, at(11, 930), at(11, 1600)), rows(30, at(12, 930), at(12, 1300))),
         {at(11, 930), at(12, 930)}, true, {{}, {12}, {}}},
        // Trading ends at 16:00, and a row with that stamp is a bar of its own.
        {"a print at the close", "1", "15", stock, rows(1, at(7, 1530), at(7, 1601)),
         {at(7, 1530), at(7, 1545), at(7, 1600)}, false},
        // These hours leave Friday's evening open and Sunday's, and both count for
        // Monday. The rows show that the market trades on Sunday's, so Friday's is
        // no time of a bar that ends with a Friday. The bars of two days begin on
        // the 9th, the 11th, the 15th and the 17th, those of three days on the 4th
        // and the 9th: the weekdays are counted from the 1st on.
        {"two days that end with a Friday", "30", "2D", corn, nights_and_days(9, 18),
         {at(8, 1900), at(10, 1900), at(14, 1900), at(16, 1900)}, false, {}, {}, 0, 0, false, false, false, true},
        {"three days that end with a Friday", "30", "3D", corn, nights_and_days(4, 11),
         {at(3, 1900), at(8, 1900)}, false, {}, {}, 0, 0, false, false, false, true},
        {"two days from daily bars that end with a Friday", "1D", "2D", corn,
         {at(8, 1900), at(9, 1900), at(10, 1900), at(13, 1900), at(14, 1900), at(15, 1900), at(16, 1900), at(17, 1900)},
         {at(8, 1900), at(10, 1900), at(14, 1900), at(16, 1900)}, false},
        {"two days that lack their Friday", "30", "2D", corn, nights_and_days(9, 17),
         {at(8, 1900), at(10, 1900), at(14, 1900)}, false, {}, {}, 0, 0, false, false, false, true},
        // Thursday the 10th and Friday the 18th are off. So the bars have the 9th and the 11th, the 14th and the 15th,
        // the 16th and the 17th.
        {"two days ahead of a Friday that is off", "30", "2D", corn,
         joined(nights_and_days(9, 9), nights_and_days(11, 17)), {at(8, 1900), at(13, 1900), at(15, 1900)}, false,
         {{10, 18}, {}, {}}, {}, 0, 0, false, false, false, true},
        {"two days that lack their Thursday ahead of a Friday that is off", "30", "2D", corn,
         joined(nights_and_days(9, 9), nights_and_days(11, 16)), {at(8, 1900), at(13, 1900)}, false,
         {{10, 18}, {}, {}}, {}, 0, 0, false, false, false, true},

        // The days that the run was given. Friday the 18th is off, or it closes
        // at 13:00.
        {"a holiday behind the last row", "1D", "1W", stock, daily(17), two_weeks, false, {{18}, {}, {}}},
        {"a calendar without the last Friday", "1D", "1W", stock, daily(17), two_weeks, false,
         {{}, {}, {7, 8, 9, 10, 11, 14, 15, 16, 17, 21}}},
        {"a week that ends with a short day", "30", "1W", stock, half_hours(), two_weeks, true, {{}, {18}, {}}},
        // The hour from 12:30 has half an hour of trading.
        {"a short day on an hour chart", "30", "60", stock, rows(30, at(7, 930), at(7, 1300)), short_day, false,
         {{}, {7}, {}}},
        {"a calendar's short day on an hour chart", "30", "60", stock, rows(30, at(7, 930), at(7, 1300)),
         short_day, false, {{}, {7}, {7, 8}}},
        {"a short day without its last half hour", "30", "60", stock, rows(30, at(7, 930), at(7, 1230)),
         {at(7, 930), at(7, 1030), at(7, 1130)}, false, {{}, {7}, {}}},
        // The row of 13:00 is a print at the early close.
        {"a print at an early close", "1", "60", stock, rows(1, at(7, 1130), at(7, 1301)),
         {at(7, 1130), at(7, 1230)}, false, {{}, {7}, {}}},
        {"a print at an early close, a bar of its own", "1", "30", stock, rows(1, at(7, 1230), at(7, 1301)),
         {at(7, 1230), at(7, 1300)}, false, {{}, {7}, {}}},

        // No trade came for eight minutes, and the row of 10:09 ends its bar.
        {"a last row behind a hole", "1", "5", all_day, {at(7, 1000), at(7, 1001), at(7, 1009)},
         {at(7, 1000), at(7, 1005)}, false},

        // The chart's own bar of the 8th, or the one of the 9th alone.
        {"the bar itself was handed in", "60", "1D", all_day, rows(60, at(7, 0), at(8, 1200)),
         {at(7, 0), at(8, 0)}, true, {}, {at(7, 0), at(8, 0)}},
        {"a later bar was handed in", "60", "1D", all_day, rows(60, at(7, 0), at(8, 1200)),
         {at(7, 0), at(8, 0)}, true, {}, {at(9, 0)}},

        // The rows go on behind the end of the run. The bar that holds it is
        // the last one and has its later rows too: the order fills at 20:00.
        {"an end inside a day", "60", "1D", all_day, rows(60, at(7, 0), at(10, 0)), {at(7, 0), at(8, 0)}, true,
         {}, {}, at(8, 2000), at(8, 1100), false, true},
        // The bars open on the 1st, the 4th and the 7th.
        {"an end inside three days", "60", "3D", all_day, rows(60, at(1, 0), at(10, 0)), {at(1, 0), at(4, 0)},
         true, {}, {}, 0, at(5, 0)},
        // No trade came after 09:41, and the row of 09:45 shows that the bar is over.
        {"an end in a bar without its last minutes", "1", "15", stock,
         joined(rows(1, at(7, 930), at(7, 942)), rows(1, at(7, 945), at(7, 1001))), {at(7, 930)}, false,
         {}, {}, 0, at(7, 935)},
        // The two minutes from 00:14 belong to the bar of 00:15, which opens later.
        {"an end at a row of the next bar", "2", "15", all_day, rows(2, at(7, 0), at(7, 100)), {at(7, 0)}, true,
         {}, {}, 0, at(7, 14), true},
        {"an end on the chart's own rows", "60", "60", all_day, rows(60, at(7, 0), at(7, 600)),
         {at(7, 0), at(7, 100), at(7, 200)}, true, {}, {}, 0, at(7, 200)},
        // The chart dates these days 17:00, an hour before trading begins.
        {"an end at a day's own time", "60", "1D", "1800-1700", evenings(), {at(7, 1700), at(8, 1700)}, true,
         {}, {at(7, 1700), at(8, 1700), at(9, 1700)}, 0, at(8, 1700)},
        // With the bar magnifier a bar without rows runs as well.
        {"the chart's own bars behind the end", "60", "1D", all_day, rows(60, at(7, 0), at(9, 0)),
         {at(7, 0), at(8, 0)}, false, {}, {at(7, 0), at(8, 0), at(9, 0), at(10, 0)}, 0, at(8, 0), true},

        // The chart's own rows came without their timeframe. Each one runs.
        {"own months", "", "1M", all_day, months, months, false},
        {"own bars of three days", "", "3D", stock, three_days, three_days, false},
        {"own bars of four hours", "", "240", stock, four_hours, four_hours, false},
    };
    int failures = 0;
    for (const auto& c : cases) {
        const bool own_dates = !c.days.off.empty() || !c.days.early.empty();
        // The days that a run was given end the last bar of a range as well.
        for (const bool in_range : {false, true}) {
            if (in_range && !own_dates && !c.everywhere && !c.ranged && c.days.calendar.empty()) break;
            failures += !run(c, false, in_range);
            if (c.every_tick) failures += !run(c, true, in_range);
            // A C++ strategy lists its days off and its short days too.
            if ((own_dates || c.everywhere) && !c.ranged && c.days.calendar.empty())
                failures += !run_program(c, in_range);
        }
    }
    failures += !goes_on("an end set for a live run", true);
    failures += !goes_on("an end set for a run over a range", false);
    if (failures == 0) std::printf("test_last_chart_bar: all cases passed\n");
    return failures == 0 ? 0 : 1;
}
