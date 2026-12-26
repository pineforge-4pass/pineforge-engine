#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

// The last bar of a trading day in a live run, on a chart that is longer than its input. The
// close cuts that bar short. The run calculates it as soon as it has been told that its trading
// is over: by a finished bar, which tells the time of its own end, or by a time. A feed can send
// a closing print, one more bar or trade stamped at the close itself. If it has said so, the bar
// waits for the print, and a print that nobody announced is refused. The close can also cut a bar
// of the feed itself short. Behind such a bar the run takes the time of the close, which lies
// ahead of the bar's nominal end. The same bars at once give the same bars of the chart, the same
// trades and the same equity. The hours, the dates and the prices are made up.
//
// A date with hours of its own ends early, and some feeds go on there while the usual hours still
// run. Nobody looks on such a day, so nothing that comes then ends the run. A trade that comes before
// the chart's bar has been calculated is in it, as over history. Later trades and bars are in none of
// the chart, and the order that this bar has sent waits for the next one. A warning names the first.
//
// A script can be given the list of all trading days instead. It names each day's close, and a day off by leaving it
// out. "In a live run both say that no bar is missing outside the date's trading, and that a longer bar of the chart
// is over at this close" (docs/pages/timeframes.md). So the same bars come with the same inputs, also on the last day
// of the list. Either can have the day close later than the hours do. The bars go on up to there then.
//
// Hours that name no days mean Monday to Friday. So a week is over with Friday's close, and the bar of a
// Saturday that trades all the same comes behind it in the same way.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int monday = 20350205;  // the date as a run lists it

// UTC. Day 0 is that Monday.
constexpr Stamp at(int day, int hhmm) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// One bar of the feed, flat. The closing print stands out.
Bar flat_at(Stamp time, bool print) {
    const double price = 100.0 + static_cast<double>(time / minute % 7);
    return print ? Bar{150, 150, 150, 150, 9, time} : Bar{price, price, price, price, 1, time};
}

struct Step {
    enum Kind { Bars, Trades, Time };
    Kind kind;
    Stamp from, to;                 // bar by bar, mostly of a minute
    std::size_t calculated;         // how many of the chart's bars are calculated behind it
    bool print = false;             // it is the closing print
    bool late = false;              // it is taken, and is in no bar of the chart
    const char* refused = nullptr;  // words of the refusal. None: the run takes it
};

Step bars(Stamp from, Stamp to, std::size_t calculated) { return {Step::Bars, from, to, calculated}; }
Step bar(Stamp time, std::size_t calculated) { return bars(time, time, calculated); }
Step trades(Stamp from, Stamp to, std::size_t calculated) { return {Step::Trades, from, to, calculated}; }
Step trade(Stamp time, std::size_t calculated) { return trades(time, time, calculated); }
Step told(Stamp time, std::size_t calculated) { return {Step::Time, time, time, calculated}; }
Step print(Step step) {
    step.print = true;
    return step;
}
Step late(Step step) {
    step.late = true;
    return step;
}
Step refused(Step step, const char* words) {
    step.refused = words;
    return step;
}

struct Row {
    const char* name;
    const char* hours;
    const char* chart;
    bool prints;                  // the feed has said that it sends closing prints
    Stamp known;                  // the last bar of the history, which begins on Monday at 09:30
    std::size_t begun;            // how many of the chart's bars are calculated with it
    std::vector<Step> steps;
    std::size_t last;             // which of the chart's bars is Monday's last one, counted from 1
    double volume;                // and what it holds: 1 for each bar of the feed and 9 for the print
    const char* short_monday = nullptr;  // Monday's own hours, where the run lists it
    bool print_known = false;     // the history ends with the closing print, a minute later
    bool program_alone = false;   // a script reads a comma in the hours otherwise
    int minutes = 1;              // how long a bar of the feed is
    int day_off = 0;              // a weekday without trading, where the run lists it

    std::string input() const { return minutes == 1440 ? "1D" : std::to_string(minutes); }
};

// Each bar of the chart sends an order at market. It trades at the next input.
class Program final : public NativeStrategyHost {
public:
    std::vector<Bar> chart;

    explicit Program(const Row& row) {
        NativeRunSpec spec;
        spec.identity = {"live-day-end", 1};
        spec.input_tf = row.input();
        spec.script_tf = row.chart;
        spec.tickerid = "TEST:DAYEND";
        spec.timezone = "UTC";
        spec.session = row.hours;
        if (row.short_monday) spec.session_corrections.emplace_back(monday, row.short_monday);
        if (row.day_off) spec.session_holidays.push_back(monday + row.day_off);
        spec.closing_prints = row.prints;
        spec.quiet_interval_bars = false;
        spec.initial_capital = 10000;
        spec.point_value = 1;
        spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        spec.fee_value = 0;
        spec.close_execution = NativeCloseExecution::NextEligiblePoint;
        spec.report_policy = NativeReportPolicy::KernelRecorded;
        (void)configure_native(spec);
    }
    std::size_t waiting() const { return native_working_requests().size(); }

private:
    void on_native_bar(const Bar& bar, const NativeDecisionContext& now) override {
        chart.push_back(bar);
        chart.back().timestamp = now.script_bar_open_ms;
        (void)submit(native_order::Request{native_order::Transact{chart.size() % 2 ? 1.0 : -1.0}, "turn", ""});
    }
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Bar> chart;

    // With `last_listed` the list of all trading days says it, and that is its last day.
    explicit Script(const Row& row, std::optional<int> last_listed = {}) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours);
        if (row.prints) set_syminfo_metadata("closing_prints", 1);
        if (!last_listed) {
            if (row.short_monday) add_session_correction(monday, row.short_monday);
            if (row.day_off) add_session_holiday(monday + row.day_off);
            return;
        }
        SessionDates days;
        for (int day = 0; day <= *last_listed; ++day) {
            if (day % 7 > 4 || (day && day == row.day_off)) continue;
            const int closes = day == 0 && row.short_monday ? std::atoi(row.short_monday + 5) : 1600;
            days.emplace_back(at(day, 930), at(day, closes));
        }
        set_symbol_calendar(days);
    }
    std::size_t waiting() const { return static_cast<std::size_t>(pending_order_count()); }

private:
    void on_source_bar(const Bar& bar) override {
        chart.push_back(bar);
        const bool up = chart.size() % 2 != 0;
        strategy_entry(up ? "L" : "S", up);
    }
};

// Plays the row live. Hands back what is wrong, or nothing, and in `taken` the bars of the feed.
template <class Host>
std::string play(Host& host, const Row& row, std::vector<Bar>& taken) {
    const Stamp length = row.minutes * minute;
    for (auto time = at(0, 930); time <= row.known; time += length) taken.push_back(flat_at(time, false));
    if (row.print_known) taken.push_back(flat_at(row.known + minute, true));
    if (!host.stream_begin(taken.data(), static_cast<int>(taken.size()), row.input(), row.chart))
        return "expected a live run, got the refusal '" + host.last_error() + "'";
    if (host.chart.size() != row.begun)
        return "expected " + std::to_string(row.begun) + " bars of the chart with the history, got "
            + std::to_string(host.chart.size());
    std::uint64_t number = 0;
    for (std::size_t i = 0; i < row.steps.size(); ++i) {
        const auto& step = row.steps[i];
        const auto before = host.chart.size();
        bool ok = true;
        for (auto time = step.from; ok && time <= step.to; time += length) {
            const Bar next = flat_at(time, step.print);
            ok = step.kind == Step::Bars ? host.stream_push_bar(next)
                : step.kind == Step::Trades ? host.stream_push_tick({time, ++number, next.close, next.volume})
                                            : host.stream_advance_time(time);
            if (ok && step.kind != Step::Time && !step.late) taken.push_back(next);
        }
        const std::string place = "step " + std::to_string(i + 1) + ": ";
        if (step.refused ? ok || host.last_error().find(step.refused) == std::string::npos : !ok)
            return place + "expected " + (step.refused ? "a refusal with '" + std::string(step.refused) + "'"
                                                       : "it to be taken")
                + ", got " + (ok ? "it taken" : "the refusal '" + host.last_error() + "'");
        if (host.chart.size() != step.calculated)
            return place + "expected " + std::to_string(step.calculated) + " bars of the chart, got "
                + std::to_string(host.chart.size());
        // Monday's last bar has sent its order now, and not with Tuesday's first input.
        if (step.to < at(1, 0) && host.chart.size() > before && host.waiting() != 1)
            return place + "expected 1 waiting order, got " + std::to_string(host.waiting());
    }
    if (!host.stream_end(false)) return "expected an end, got the refusal '" + host.last_error() + "'";
    if (host.chart.size() < row.last || host.chart[row.last - 1].volume != row.volume)
        return "expected a volume of " + std::to_string(row.volume) + " in bar " + std::to_string(row.last)
            + ", got " + (host.chart.size() < row.last ? "no such bar"
                                                       : std::to_string(host.chart[row.last - 1].volume));
    return {};
}

// The chart's bars, the trades and, where the feed is one of bars, the curve of the equity.
template <class Host>
std::string result(const Host& host, bool curve) {
    std::string out;
    const auto add = [&out](auto... values) {
        ((out += std::to_string(values) + ' '), ...);
        out += '\n';
    };
    for (const Bar& bar : host.chart) add(bar.timestamp, bar.open, bar.high, bar.low, bar.close, bar.volume);
    ReportC report{};
    host.fill_report(&report);
    for (int i = 0; i < report.trades_len; ++i) {
        const auto& trade = report.trades[i];
        add(trade.is_long, trade.open_at_end, trade.qty, trade.entry_time, trade.entry_price);
        if (!trade.open_at_end) add(trade.exit_time, trade.exit_price, trade.pnl);
    }
    for (std::int64_t i = 0; curve && i < report.equity_curve_len; ++i) {
        const auto& point = report.equity_curve[i];
        add(point.time_ms, point.equity, point.open_profit);
    }
    BacktestEngine::free_report(&report);
    return out;
}

// The run names the first bar or trade that came for a bar of the chart behind Monday's early close, or the bar
// behind the end of its week, once and by its time (bars_in_no_chart_bar in docs/pages/report-schema.md). Nothing
// else makes it do so.
std::string wrong_warning(BacktestEngine& host, const Row& row) {
    std::string first;
    for (const auto& step : row.steps) {
        if (!step.late || !(row.short_monday || step.kind == Step::Bars)) continue;
        const auto of_day = static_cast<int>(step.from / minute % 1440);
        const auto date = native_calendar::native_civil_date(step.from / minute / 1440);
        char text[160];
        std::snprintf(text, sizeof text, "{\"first_day\":\"%04d-%02d-%02d\",\"first_time\":\"%02d:%02d\",",
                      static_cast<int>(date.year), static_cast<int>(date.month), static_cast<int>(date.day),
                      of_day / 60, of_day % 60);
        first = text;
        break;
    }
    const char* const text = strategy_get_run_warnings(&host);
    const std::string warnings = text ? text : "no text";
    const bool named = warnings.find("\"code\":\"bars_in_no_chart_bar\"") != std::string::npos;
    if (named != first.empty() && warnings.find(first) != std::string::npos) return {};
    return "expected the warnings to name " + (first.empty() ? "no late bar" : first) + ", got " + warnings;
}

template <class Host, class... Told>
bool check(const char* kind, const Row& row, Told... told_by) {
    std::vector<Bar> taken;
    Host live(row, told_by...);
    auto wrong = play(live, row, taken);
    if (wrong.empty()) wrong = wrong_warning(live, row);
    if (wrong.empty()) {
        bool by_bars = true;
        for (const auto& step : row.steps) by_bars &= step.kind != Step::Trades;
        Host at_once(row, told_by...);
        at_once.run(taken.data(), static_cast<int>(taken.size()), row.input(), row.chart);
        const auto want = result(at_once, by_bars), got = result(live, by_bars);
        if (!at_once.last_error().empty()) wrong = "the same bars at once: '" + at_once.last_error() + "'";
        else if (want != got) wrong = "the same bars at once give\n" + want + "and live\n" + got;
    }
    if (wrong.empty()) return true;
    std::printf("FAIL %s, a %s: %s\n", row.name, kind, wrong.c_str());
    return false;
}

constexpr char by_day[] = "0930-1600:23456";
constexpr char names_the_setting[] = "set closing_prints in the run's settings";

// Monday's part of a row, and Tuesday's first hour behind it, which ends one more bar.
std::vector<Step> then_an_hour(std::vector<Step> steps, std::size_t calculated) {
    steps.push_back(bar(at(1, 930), calculated));
    steps.push_back(bars(at(1, 931), at(1, 1029), calculated + 1));
    return steps;
}
std::vector<Step> then_an_hour_of_trades(std::vector<Step> steps, std::size_t calculated) {
    steps.push_back(trades(at(1, 930), at(1, 1029), calculated));
    steps.push_back(told(at(1, 1030), calculated + 1));
    return steps;
}

// On a chart of an hour a day has seven bars, and the one of 15:30 holds half an hour.
const std::vector<Row> rows{
    {"finished bars", by_day, "60", false, at(0, 1557), 6,
     then_an_hour({bar(at(0, 1558), 6), bar(at(0, 1559), 7)}, 7), 7, 30},
    {"a closing print", by_day, "60", true, at(0, 1557), 6,
     then_an_hour({bar(at(0, 1558), 6), bar(at(0, 1559), 6), print(bar(at(0, 1600), 7))}, 7), 7, 39},
    // A time at the close itself doesn't say that no print comes, one behind it does.
    {"no closing print, and a time behind the close", by_day, "60", true, at(0, 1557), 6,
     then_an_hour({bar(at(0, 1558), 6), bar(at(0, 1559), 6), told(at(0, 1600), 6), told(at(0, 1601), 7)}, 7),
     7, 30},
    {"no closing print, and the next day's first bar", by_day, "60", true, at(0, 1557), 6,
     then_an_hour({bar(at(0, 1558), 6), bar(at(0, 1559), 6)}, 7), 7, 30},
    // The live trades begin with the chart's bar: the order that waits for its opening trades there.
    {"trades, and the time of the close", by_day, "60", false, at(0, 1529), 6,
     then_an_hour_of_trades({trades(at(0, 1530), at(0, 1559), 6), told(at(0, 1600), 7)}, 7), 7, 30},
    {"trades and a closing print", by_day, "60", true, at(0, 1529), 6,
     then_an_hour_of_trades({trades(at(0, 1530), at(0, 1559), 6), told(at(0, 1600), 6),
                             print(trade(at(0, 1600), 6)), told(at(0, 1601), 7)}, 7), 7, 39},
    // It comes too late for the bar, and it isn't yet the time of the order that the bar sent.
    {"a trade behind the time of the close", by_day, "60", false, at(0, 1529), 6,
     then_an_hour_of_trades({trades(at(0, 1530), at(0, 1559), 6), told(at(0, 1600), 7),
                             late(trade(at(0, 1610), 7)), told(at(0, 1620), 7)}, 7), 7, 30},

    {"a listed short day", by_day, "60", false, at(0, 1257), 3,
     then_an_hour({bar(at(0, 1258), 3), bar(at(0, 1259), 4)}, 4), 4, 30, "0930-1300"},
    {"a listed short day, and bars behind it", by_day, "60", false, at(0, 1257), 3,
     then_an_hour({bar(at(0, 1258), 3), bar(at(0, 1259), 4), late(bars(at(0, 1300), at(0, 1304), 4))}, 4),
     4, 30, "0930-1300"},
    // expectation corrected: the last bar refused -> taken, and in no bar of the chart, because "a
    // confirmed bar is taken as well, so that no such day ends the run" (docs/pages/native-engine.md,
    // "The end of a chart's bar in a live run").
    {"a listed short day with a closing print, and one more bar", by_day, "60", true, at(0, 1257), 3,
     then_an_hour({bar(at(0, 1258), 3), bar(at(0, 1259), 3), print(bar(at(0, 1300), 4)),
                   late(bar(at(0, 1301), 4))}, 4), 4, 39, "0930-1300"},
    {"a listed short day, and trades behind it before and after a time", by_day, "60", false, at(0, 1229), 3,
     then_an_hour_of_trades({trades(at(0, 1230), at(0, 1259), 3), trades(at(0, 1300), at(0, 1304), 3),
                             told(at(0, 1305), 4), late(trades(at(0, 1310), at(0, 1312), 4)),
                             told(at(0, 1320), 4)}, 4), 4, 35, "0930-1300"},
    {"hours on a listed short day, and a trade behind its close", by_day, "60", false, at(0, 1130), 3,
     {trade(at(0, 1230), 3), told(at(0, 1300), 4), late(trade(at(0, 1305), 4)), told(at(0, 1320), 4),
      trade(at(1, 930), 4), told(at(1, 1030), 5)}, 4, 1, "0930-1300", false, false, 60},
    {"a listed long day", by_day, "60", false, at(0, 1557), 6,
     then_an_hour({bars(at(0, 1558), at(0, 1629), 7), bars(at(0, 1630), at(0, 1829), 9),
                   bars(at(0, 1830), at(0, 1858), 9), bar(at(0, 1859), 10)}, 10), 10, 30, "0930-1900"},
    {"a listed long day with a closing print", by_day, "60", true, at(0, 1857), 9,
     then_an_hour({bar(at(0, 1858), 9), bar(at(0, 1859), 9), print(bar(at(0, 1900), 10))}, 10), 10, 39, "0930-1900"},
    {"a listed long day, and a closing print that nobody announced", by_day, "60", false, at(0, 1857), 9,
     then_an_hour({bar(at(0, 1858), 9), bar(at(0, 1859), 10),
                   refused(print(bar(at(0, 1900), 10)), names_the_setting)}, 10), 10, 30, "0930-1900"},
    {"trades on a listed long day, and the times of both closes", by_day, "60", false, at(0, 1529), 6,
     then_an_hour_of_trades({trades(at(0, 1530), at(0, 1559), 6), told(at(0, 1600), 6),
                             trades(at(0, 1600), at(0, 1629), 6), told(at(0, 1630), 7),
                             trades(at(0, 1630), at(0, 1729), 7), told(at(0, 1730), 8),
                             trades(at(0, 1730), at(0, 1829), 8), told(at(0, 1830), 9),
                             trades(at(0, 1830), at(0, 1859), 9), told(at(0, 1900), 10)}, 10),
     10, 30, "0930-1900"},
    {"a chart of days, and a listed late close", by_day, "1D", false, at(0, 1557), 0,
     {bars(at(0, 1558), at(0, 1858), 0), bar(at(0, 1859), 1), bars(at(1, 930), at(1, 1558), 1),
      bar(at(1, 1559), 2)}, 1, 570, "0930-1900"},
    // Bars of half an hour: the one of 15:30 reaches the usual close, and the chart's bar goes on behind it.
    {"half hours on a listed long day", by_day, "60", false, at(0, 1500), 6,
     {bar(at(0, 1530), 6), bar(at(0, 1600), 7), bar(at(0, 1630), 7), bars(at(0, 1700), at(0, 1800), 9),
      bar(at(0, 1830), 10), bar(at(1, 930), 10), bar(at(1, 1000), 11)}, 10, 1, "0930-1900", false, false, 30},
    {"half hours on a listed long day, a chart of four hours", by_day, "240", false, at(0, 1500), 1,
     {bar(at(0, 1530), 1), bars(at(0, 1600), at(0, 1630), 1), bar(at(0, 1700), 2), bars(at(0, 1730), at(0, 1800), 2),
      bar(at(0, 1830), 3), bars(at(1, 930), at(1, 1230), 3), bar(at(1, 1300), 4)}, 3, 3, "0930-1900", false, false, 30},
    {"half hours on a listed long day, a chart of days", by_day, "1D", false, at(0, 1500), 0,
     {bar(at(0, 1530), 0), bars(at(0, 1600), at(0, 1800), 0), bar(at(0, 1830), 1), bars(at(1, 930), at(1, 1500), 1),
      bar(at(1, 1530), 2)}, 1, 19, "0930-1900", false, false, 30},

    {"a chart of days", by_day, "1D", false, at(0, 1557), 0,
     {bar(at(0, 1558), 0), bar(at(0, 1559), 1), bars(at(1, 930), at(1, 1558), 1), bar(at(1, 1559), 2)}, 1, 390},
    {"a chart of days, and bars behind a listed early close", by_day, "1D", false, at(0, 1257), 0,
     {bar(at(0, 1258), 0), bar(at(0, 1259), 1), late(bars(at(0, 1300), at(0, 1304), 1)),
      bars(at(1, 930), at(1, 1558), 1), bar(at(1, 1559), 2)}, 1, 210, "0930-1300"},
    {"a chart of days with closing prints", by_day, "1D", true, at(0, 1557), 0,
     {bars(at(0, 1558), at(0, 1559), 0), print(bar(at(0, 1600), 1)), bars(at(1, 930), at(1, 1559), 1),
      print(bar(at(1, 1600), 2))}, 1, 399},
    // Nothing of this day is left for the bar that the print opens.
    {"a chart of half hours, where the closing print is a bar of its own", by_day, "30", true, at(0, 1557), 12,
     {bar(at(0, 1558), 12), bar(at(0, 1559), 13), print(bar(at(0, 1600), 14)), bars(at(1, 930), at(1, 958), 14),
      bar(at(1, 959), 15)}, 14, 9},
    {"a chart of half hours, where such a print comes on a listed short day", by_day, "30", true, at(0, 1257), 6,
     {bar(at(0, 1258), 6), bar(at(0, 1259), 7), print(bar(at(0, 1300), 8)), bars(at(1, 930), at(1, 958), 8),
      bar(at(1, 959), 9)}, 8, 9, "0930-1300"},
    // The hours go on counting over the break: 11:30, then 12:30, which trades from 13:00 on.
    {"a break", "0930-1200,1300-1600:23456", "60", false, at(0, 1157), 2,
     {bar(at(0, 1158), 2), bar(at(0, 1159), 3), bars(at(0, 1300), at(0, 1328), 3), bar(at(0, 1329), 4)}, 3, 30,
     nullptr, false, true},

    {"a history that ends at the close", by_day, "60", false, at(0, 1559), 7, then_an_hour({}, 7), 7, 30},
    {"a history that ends with a closing print", by_day, "60", true, at(0, 1559), 7, then_an_hour({}, 7), 7, 39,
     nullptr, true},
    {"a closing print that nobody announced", by_day, "60", false, at(0, 1557), 6,
     then_an_hour({bar(at(0, 1558), 6), bar(at(0, 1559), 7),
                   refused(print(bar(at(0, 1600), 7)), names_the_setting)}, 7), 7, 30},
    {"a time that goes on through the evening", by_day, "60", false, at(0, 1557), 6,
     then_an_hour({bar(at(0, 1558), 6), bar(at(0, 1559), 7), told(at(0, 1605), 7),
                   refused(told(at(0, 1601), 7), "regresses"), told(at(0, 2000), 7)}, 7), 7, 30},

    // The hour from 15:30 on and every day end nominally behind 16:00.
    {"hours and the time of the close", by_day, "60", false, at(0, 1430), 6,
     {bar(at(0, 1530), 7), told(at(0, 1600), 7), bar(at(1, 930), 8), told(at(1, 1030), 8)}, 7, 1,
     nullptr, false, false, 60},
    {"a chart of days from hours, and the time of the close", by_day, "1D", false, at(0, 1430), 0,
     {bar(at(0, 1530), 1), told(at(0, 1600), 1), bars(at(1, 930), at(1, 1430), 1), bar(at(1, 1530), 2),
      told(at(1, 1600), 2)}, 1, 7, nullptr, false, false, 60},
    {"days and the time of the close", by_day, "1D", false, at(0, 930), 1,
     {bar(at(1, 930), 2), told(at(1, 1600), 2), refused(told(at(1, 1559), 2), "regresses"), bar(at(2, 930), 3)},
     1, 1, nullptr, false, false, 1440},
    // Day 4 is a Friday.
    {"a chart of weeks, and a Saturday that trades", "0930-1600", "1W", false, at(3, 930), 0,
     {bar(at(4, 930), 1), late(bar(at(5, 930), 1)), bars(at(7, 930), at(10, 930), 1), bar(at(11, 930), 2)},
     1, 5, nullptr, false, false, 1440},
    {"a chart of weeks, and no trading on a Friday", by_day, "1W", false, at(2, 930), 0,
     {bar(at(3, 930), 1), bars(at(7, 930), at(10, 930), 1), bar(at(11, 930), 2)}, 1, 4, nullptr, false, false, 1440, 4},
};

// A program's history can't hold such a print either, unless the feed has said so.
bool a_print_in_the_history() {
    const Row row{"a history with a print that nobody announced", by_day, "60", false, at(0, 1559), 0, {}, 0, 0,
                  nullptr, true};
    Program program(row);
    std::vector<Bar> taken;
    const auto got = play(program, row, taken);
    if (got.find(names_the_setting) != std::string::npos) return true;
    std::printf("FAIL %s: expected a refusal with '%s'; %s\n", row.name, names_the_setting,
                got.empty() ? "got the history taken" : got.c_str());
    return false;
}
}  // namespace

int main() {
    bool ok = a_print_in_the_history();
    for (const auto& row : rows) {
        ok &= check<Program>("program", row);
        if (!row.program_alone) ok &= check<Script>("script", row);
        if (row.short_monday || row.day_off) ok &= check<Script>("script with the list of all trading days", row, 11);
        if (row.short_monday) ok &= check<Script>("script with a list that ends on that day", row, 0);
    }
    return ok ? 0 : 1;
}
