#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A chart bar of weeks, months or several days that a run joins from shorter rows opens
// with its first day that trades. docs/pages/streaming.md: "A bar of days, weeks or months
// carries the opening of its first day with trading by session and lists." The script reads
// that time, its trades are dated by it, and the bar ends with the price of its last row. A
// bar that the chart itself has keeps its own time and price. Where the last days of a week or
// a month are off and trade all the same, they open the next bar. docs/pages/timeframes.md:
// "Trading on any other date that is off belongs to the next trading date." The dates and prices
// are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr Stamp at(int year, int month, int day, int hhmm = 930) {
    return (on(year, month, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// From Monday to Friday. Times are in UTC.
struct Hours {
    const char* text;
    int opens, closes;  // in minutes from midnight of the trading date
};
constexpr Hours by_day{"0930-1600", 570, 960};
constexpr Hours from_evening{"1800-1700", -360, 1020};  // Tuesday opens on Monday evening
// A night apart from the day. This market trades the one of a Monday on Sunday evening. The usual hours open
// Monday on Friday evening all the same, with days named or without.
constexpr Hours night_apart{"1900-0745,0830-1320", -300, 800};
constexpr Hours night_apart_by_day{"1900-0745,0830-1320:23456", -300, 800};

struct Row {
    const char* name;
    const char *input, *period;
    Hours hours;
    Stamp from, until;          // the first and the last date with rows
    std::vector<int> off;       // the days off that the run lists
    std::vector<Stamp> labels;  // the opens of the chart bars
    enum Kind {
        Plain,
        Traded,   // the days off have rows all the same
        Held,     // the first row of the next date holds what trades on the days off
        Own,      // the chart's own bars are handed in with these opens
        Counted,  // several days. A script counts the dates that trade, live too
        Program,  // several days. A C++ strategy counts all dates
    } kind = Plain;
    int late = 0;               // a date that is listed with the hours 10:30 to 16:00
    int extra = 0;              // a Saturday that trades
    bool traded = kind == Traded;
    bool all_days = false;      // the run gets all of its trading days instead of these lists
    int off_opens = 0;          // when a day off begins to trade, if not with the hours
    // A C++ strategy takes a row of a day where the hours open that day. On hours that name their days Monday has no
    // evening on a Sunday, and there a live run takes none either.
    enum Takers { Everyone, Scripts, History } takers = Everyone;
};

struct Shown {
    Stamp open;
    double close;
};
bool operator==(const Shown& a, const Shown& b) { return a.open == b.open && a.close == b.close; }

// Every date with rows: when its session opens and when it closes.
std::vector<std::pair<Stamp, Stamp>> sessions_of(const Row& row) {
    std::vector<std::pair<Stamp, Stamp>> sessions;
    Stamp held = 0;  // when a day off has begun to trade that counts for the next date
    for (auto day = row.from; day <= row.until; ++day) {
        const auto civil = native_calendar::native_civil_date(day);
        const auto date = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        const bool off = std::find(row.off.begin(), row.off.end(), date) != row.off.end();
        if (((day + 3) % 7 >= 5 && date != row.extra) || (off && !row.traded && row.kind != Row::Held)) continue;
        const int from = date == row.late ? 630 : off && row.off_opens ? row.off_opens : row.hours.opens;
        const auto opens = held ? held : (day * 1440 + from) * minute;
        held = off && row.kind == Row::Held ? opens : 0;
        if (!held) sessions.emplace_back(opens, (day * 1440 + row.hours.closes) * minute);
    }
    return sessions;
}

std::vector<Bar> rows_of(const Row& row) {
    std::vector<Bar> rows;
    const std::string input = row.input;
    const bool days = input == "1D";  // one row each
    const int step = days ? 1440 : std::stoi(input);
    for (const auto& [opens, closes] : sessions_of(row))
        for (auto time = opens; time < (days ? opens + 1 : closes); time += step * minute) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, time});
        }
    return rows;
}

// The chart's own bars have prices that no row has.
std::vector<Bar> own_bars(const Row& row) {
    std::vector<Bar> bars;
    for (const auto label : row.labels) {
        const double price = 5000 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, label});
    }
    return bars;
}

// A bar takes the rows up to the opening of the next one.
std::vector<Shown> expected(const Row& row, const std::vector<Bar>& rows) {
    std::vector<Shown> bars;
    for (const auto label : row.labels) bars.push_back({label, 0});
    std::size_t bar = 0;
    for (const auto& input : rows) {
        while (bar + 1 < bars.size() && input.timestamp >= bars[bar + 1].open) ++bar;
        bars[bar].close = input.close;
    }
    if (row.kind == Row::Own)
        for (std::size_t i = 0; i < bars.size(); ++i) bars[i].close = own_bars(row)[i].close;
    return bars;
}

// It trades in and out on every bar, or `early` with two orders alone that it sends before the
// first row is played: one at market and one at a limit.
class Script final : public source::PineStrategyHost {
public:
    std::vector<Shown> bars;
    std::string early_trades;

    Script(const Row& row, bool every_tick, bool early = false) : every_tick_(every_tick), early_(early) {
        source::PineStrategyConfig config{};
        if (every_tick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
        }
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours.text);
        if (row.all_days) {
            (void)set_symbol_calendar(sessions_of(row));
            return;
        }
        for (const int date : row.off) add_session_holiday(date);
        if (row.late) add_session_correction(row.late, "1030-1600");
    }

private:
    void prepare_script_run(const Bar*, int, bool) override {
        if (!early_) return;
        native_order::Request order{native_order::Transact{1}, "market", ""};
        (void)submit(order);
        order.label = "limit";
        order.trigger = native_order::Limit{105};
        (void)submit(order);
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (early_) early_trades += ' ' + fill.request().label + " at " + std::to_string(fill.resolved_price);
    }
    void on_source_bar(const Bar& bar) override {
        if (bars.empty() || bars.back().open != bar.timestamp) bars.push_back({bar.timestamp, bar.close});
        bars.back().close = bar.close;
        if (every_tick_ || early_) return;
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }

    const bool every_tick_, early_;
};

class Program final : public NativeStrategyHost {
public:
    std::vector<Shown> bars;

    explicit Program(const Row& row) {
        NativeRunSpec spec;
        spec.identity = {"joined-bar", 1};
        spec.input_tf = row.input;
        spec.script_tf = row.period;
        spec.tickerid = "TEST:JOINED";
        spec.timezone = "UTC";
        spec.session = row.hours.text;
        for (const int date : row.off) spec.session_holidays.push_back(date);
        if (row.late) spec.session_corrections.emplace_back(row.late, "1030-1600");
        spec.initial_capital = 10000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        (void)configure_native(spec);
    }

private:
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        bars.push_back({context.script_bar_open_ms, bar.close});
    }
};

enum Way { AllBars, EveryTick, LiveBars, LiveTrades };
constexpr const char* way_names[]{"all bars at once", "at every tick", "live, by finished rows", "live, by trades"};

std::string text(const std::vector<Shown>& bars) {
    std::string out;
    for (const auto& bar : bars) out += ' ' + std::to_string(bar.open) + '=' + std::to_string(bar.close);
    return out.empty() ? " none" : out;
}

// Over all rows, or live from row `known` on. A row is one trade.
bool play(Script& script, const Row& row, const std::vector<Bar>& rows, Way way, std::size_t known) {
    const auto count = static_cast<int>(rows.size());
    if (way == AllBars || way == EveryTick) {
        script.run(rows.data(), count, row.input, row.period);
        return script.last_run_status() == 0;
    }
    if (!script.stream_begin(rows.data(), static_cast<int>(known), row.input, row.period)) return false;
    for (auto i = known; i < rows.size(); ++i) {
        // Only the days off and the short days tell a live run that no row is missing. Else the feed says so.
        if (row.all_days && way == LiveBars && !script.stream_advance_time(rows[i].timestamp)) return false;
        if (way == LiveBars ? !script.stream_push_bar(rows[i])
                            : !script.stream_push_tick({rows[i].timestamp, i, rows[i].close, 1})) return false;
    }
    return (way == LiveBars || script.stream_advance_time((row.until * 1440 + row.hours.closes) * minute))
        && script.stream_end(false);
}

bool check(const Row& row, Way way, std::size_t known = 0) {
    const auto rows = rows_of(row);
    const auto want = expected(row, rows);
    Script script(row, way == EveryTick);
    bool ok = true;
    if (row.kind == Row::Own) {
        const auto own = own_bars(row);
        ok = script.set_chart_bars(own.data(), static_cast<int>(own.size()));
    }
    ok = ok && play(script, row, rows, way, known) && script.last_error().empty();
    // The first bar's order fills as the second bar opens, and the next one as the third opens.
    // docs/pages/streaming.md: "A market order created at the preceding close fills at the first
    // subsequent trade." A run that goes live by trades inside a bar gets that trade later.
    const auto fills = [&](std::size_t bar) {
        const auto opens = row.labels[bar];
        if (way != LiveTrades) return opens;
        const auto live = rows[known].timestamp;
        const bool filled_before = bar + 1 < row.labels.size() && live >= row.labels[bar + 1];
        return filled_before ? opens : std::max(opens, live);
    };
    const Stamp buys = fills(1), sells = fills(2);
    Stamp in = way == EveryTick ? buys : 0, out = way == EveryTick ? sells : 0;
    if (way != EveryTick && script.trade_count() > 0) {
        in = script.get_trade(0).entry_time;
        out = script.get_trade(0).exit_time;
    }
    if (ok && script.bars == want && in == buys && out == sells) return true;
    std::cerr << (ok ? "FAIL " : "NOT COMPARED ") << row.name << " [" << row.period << " from " << row.input << "; "
              << way_names[way] << "; from row " << known << "]: expected the bars" << text(want) << " and a trade from "
              << buys << " to " << sells << ", got" << text(script.bars) << " and " << in << " to " << out << ", '"
              << script.last_error() << "'\n";
    return false;
}

// The rows before the chart's first bar are in no bar, so an order that is sent before them waits
// for that bar, live as over all rows. The one at market gets its opening. The limit at 105 never
// trades: only the first six rows reach it, and they lie before that bar.
bool check_early_orders(const Row& row, Way way) {
    const auto rows = rows_of(row);
    Script script(row, false, true);
    const bool played = play(script, row, rows, way, 1) && script.last_error().empty();
    const auto first = std::find_if(rows.begin(), rows.end(),
        [&](const Bar& input) { return input.timestamp >= row.labels[0]; });
    const auto want = " market at " + std::to_string(first->open);
    if (played && script.early_trades == want) return true;
    std::cerr << (played ? "FAIL " : "NOT COMPARED ") << row.name << " [" << row.period << " from " << row.input
              << "; " << way_names[way] << "; orders sent before the first row]: expected" << want << ", got"
              << (script.early_trades.empty() ? " no trade" : script.early_trades) << ", '" << script.last_error()
              << "'\n";
    return false;
}

// docs/pages/streaming.md: "The history ticks count all dates from 1 January. Where that makes
// other bars, a script that declares `calc_on_every_history_tick` is refused, in batch and at
// the begin of a stream alike."
bool check_refused(const Row& row, bool live) {
    const auto rows = rows_of(row);
    const auto count = static_cast<int>(rows.size());
    Script script(row, true);
    if (live) (void)script.stream_begin(rows.data(), count, row.input, row.period);
    else script.run(rows.data(), count, row.input, row.period);
    const std::string code = run_failure_code_of(script);
    if (code == "run_options_rejected" && script.bars.empty()
        && script.last_error().find("use the chart's own bars as the input") != std::string::npos) return true;
    std::cerr << "FAIL " << row.name << " [" << row.period << " from " << row.input << "; "
              << (live ? "the begin of a live run" : "all bars at once") << ", at every tick]: expected a refusal"
              << " that names the way out and no calculation, got '" << script.last_error() << "' (" << code
              << ") and the bars" << text(script.bars) << '\n';
    return false;
}

bool check_program(const Row& row) {
    const auto rows = rows_of(row);
    const auto want = expected(row, rows);
    Program program(row);
    program.run(rows.data(), static_cast<int>(rows.size()), row.input, row.period);
    if (program.last_run_status() == 0 && program.last_error().empty() && program.bars == want) return true;
    std::cerr << "FAIL " << row.name << " [" << row.period << " from " << row.input
              << "; a C++ strategy]: expected the bars" << text(want) << ", got" << text(program.bars) << ", '"
              << program.last_error() << "'\n";
    return false;
}

// The 1st, 8th, 15th, 22nd and 29th of January 2001 are Mondays. 1 July 2000 is a Saturday,
// 1 October 2000 a Sunday, and so is 1 April 2001.
const std::vector<Stamp> from_tuesday{at(2001, 1, 8), at(2001, 1, 16), at(2001, 1, 22)};
const std::vector<Stamp> from_monday{at(2001, 1, 8), at(2001, 1, 15), at(2001, 1, 22)};
const std::vector<Stamp> from_friday{at(2001, 1, 8), at(2001, 1, 12), at(2001, 1, 22)};
const std::vector<Row> rows{
    {"a week whose Monday is off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115}, from_tuesday},
    {"a week whose Monday is off", "1D", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115}, from_tuesday},
    {"a week whose first two days are off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26),
     {20010115, 20010116}, {at(2001, 1, 8), at(2001, 1, 17), at(2001, 1, 22)}},
    {"a week whose Monday is off, trading through the night", "60", "1W", from_evening, on(2001, 1, 8),
     on(2001, 1, 26), {20010115}, {at(2001, 1, 7, 1800), at(2001, 1, 15, 1800), at(2001, 1, 21, 1800)}},
    {"a week whose Monday opens late", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {},
     {at(2001, 1, 8), at(2001, 1, 15, 1030), at(2001, 1, 22)}, Row::Plain, 20010115},
    {"two weeks whose first day is off", "30", "2W", by_day, on(2001, 1, 1), on(2001, 2, 9), {20010115},
     {at(2001, 1, 1), at(2001, 1, 16), at(2001, 1, 29)}},
    {"a month whose first day is off", "30", "1M", by_day, on(2000, 12, 1), on(2001, 2, 28), {20010101},
     {at(2000, 12, 1), at(2001, 1, 2), at(2001, 2, 1)}},
    {"a month that begins on a Sunday", "1D", "1M", by_day, on(2001, 3, 1), on(2001, 5, 31), {},
     {at(2001, 3, 1), at(2001, 4, 2), at(2001, 5, 1)}},
    {"quarters that begin on a weekend, and one with a day off", "1D", "3M", by_day, on(2000, 7, 3),
     on(2001, 3, 30), {20010101}, {at(2000, 7, 3), at(2000, 10, 2), at(2001, 1, 2)}},
    // Counted from 1 January: the 7th to the 9th, the 10th to the 12th, and so on.
    {"three days whose first one is off", "30", "3D", by_day, on(2001, 1, 8), on(2001, 1, 18), {20010110},
     {at(2001, 1, 8), at(2001, 1, 11), at(2001, 1, 15), at(2001, 1, 16)}, Row::Program},
    // expectation corrected: a script's live bars, the 8th, 11th, 15th and 16th -> those of its run
    // over all bars, because "Backtest and live are modes of one engine" (docs/pages/streaming.md).
    // The dates that trade count from Monday, the 1st: three of them, then the 4th, the 5th and the
    // 8th, then the 9th, the 11th and the 12th. The bar that opened before the first row isn't one
    // of the chart's.
    {"three days with a day off inside them", "30", "3D", by_day, on(2001, 1, 8), on(2001, 1, 22), {20010110},
     {at(2001, 1, 9), at(2001, 1, 15), at(2001, 1, 18)}, Row::Counted},
    {"three days that open on a Sunday evening", "60", "3D", from_evening, on(2001, 1, 8), on(2001, 1, 22),
     {20010110}, {at(2001, 1, 8, 1800), at(2001, 1, 14, 1800), at(2001, 1, 17, 1800)}, Row::Counted},
    // The hours don't name the Saturday. Only its first row tells that it trades and opens a bar.
    {"three days that open on a Saturday", "30", "3D", by_day, on(2001, 1, 8), on(2001, 1, 19), {20010110},
     {at(2001, 1, 9), at(2001, 1, 13), at(2001, 1, 17)}, Row::Counted, 0, 20010113},

    // Its rows show that Monday trades.
    {"a week with trading on its day off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115},
     from_monday, Row::Traded},
    // The rows of the last days off open the next bar.
    {"a week after trading on a Friday off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010112},
     from_friday, Row::Traded},
    {"a week after trading on a Friday off", "1D", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010112},
     from_friday, Row::Traded},
    {"a week after trading on a Friday off, trading through the night", "60", "1W", from_evening, on(2001, 1, 8),
     on(2001, 1, 26), {20010112}, {at(2001, 1, 7, 1800), at(2001, 1, 11, 1800), at(2001, 1, 21, 1800)}, Row::Traded},
    {"two weeks after trading on Fridays off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26),
     {20010112, 20010119}, {at(2001, 1, 8), at(2001, 1, 12), at(2001, 1, 19)}, Row::Traded},
    {"a month after trading on a last day off", "1D", "1M", by_day, on(2001, 1, 1), on(2001, 3, 30), {20010131},
     {at(2001, 1, 1), at(2001, 1, 31), at(2001, 3, 1)}, Row::Traded},
    // The 28th of February 2005 is a Monday. By the usual hours it opens on Friday evening. Its trading begins on
    // Sunday evening or on Monday morning, and the row of Tuesday holds it. So does the month that begins with it.
    {"a month behind a Monday off, whose night trades on Sunday", "1D", "1M", night_apart, on(2005, 2, 1),
     on(2005, 4, 29), {20050228}, {at(2005, 1, 31, 1900), at(2005, 2, 27, 1900), at(2005, 3, 31, 1900)}, Row::Held},
    {"a month behind a Monday off that trades by day alone", "1D", "1M", night_apart, on(2005, 2, 1), on(2005, 4, 29),
     {20050228}, {at(2005, 1, 31, 1900), at(2005, 2, 28, 830), at(2005, 3, 31, 1900)}, Row::Held, 0, 0, false, false,
     510, Row::Scripts},
    {"a month behind a Monday that is no trading day, whose night trades on Sunday", "1D", "1M", night_apart,
     on(2005, 2, 1), on(2005, 4, 29), {20050228},
     {at(2005, 1, 31, 1900), at(2005, 2, 27, 1900), at(2005, 3, 31, 1900)}, Row::Held, 0, 0, false, true},
    {"a month behind a Monday off, whose night trades on Sunday, on hours with their days", "1D", "1M",
     night_apart_by_day, on(2005, 2, 1), on(2005, 4, 29), {20050228},
     {at(2005, 1, 31, 1900), at(2005, 2, 27, 1900), at(2005, 3, 31, 1900)}, Row::Held, 0, 0, false, false, 0,
     Row::History},
    {"three days after trading on a day off behind them", "30", "3D", by_day, on(2001, 1, 8), on(2001, 1, 18),
     {20010112}, {at(2001, 1, 8), at(2001, 1, 10), at(2001, 1, 12), at(2001, 1, 16)}, Row::Program, 0, 0, true},
    {"three dates after trading on a day off behind them", "30", "3D", by_day, on(2001, 1, 8), on(2001, 1, 22),
     {20010112}, {at(2001, 1, 9), at(2001, 1, 12), at(2001, 1, 18)}, Row::Counted, 0, 0, true},
    {"the chart's own weeks after trading on a Friday off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26),
     {20010112}, from_friday, Row::Own, 0, 0, true},
    // Without that trading the next week opens as ever. No list names the Saturday: it stays in its week.
    {"a week after a Friday off", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010112}, from_monday},
    {"a week after a Friday off and a Saturday that trades", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26),
     {20010112}, from_monday, Row::Plain, 0, 20010113},
    {"the chart's own weeks beside half hours", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115},
     from_monday, Row::Own},
    {"the chart's own weeks beside days", "1D", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115},
     from_monday, Row::Own},
    {"a week whose Monday is no trading day", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115},
     from_tuesday, Row::Plain, 0, 0, false, true},
    {"a week whose Monday is a trading day that opens late", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {},
     {at(2001, 1, 8), at(2001, 1, 15, 1030), at(2001, 1, 22)}, Row::Plain, 20010115, 0, false, true},
    {"a month whose first day is no trading day", "1D", "1M", by_day, on(2000, 12, 1), on(2001, 2, 28), {20010101},
     {at(2000, 12, 1), at(2001, 1, 2), at(2001, 2, 1)}, Row::Plain, 0, 0, false, true},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        if (row.kind != Row::Own && row.kind != Row::Counted && !row.all_days && row.takers == Row::Everyone)
            ok &= check_program(row);
        if (row.kind == Row::Program) continue;
        ok &= check(row, AllBars);
        if (row.kind == Row::Own || row.takers == Row::History) continue;
        // A calculation at every tick takes no days as input.
        if (row.kind == Row::Counted) {
            for (const bool live : {false, true}) ok &= check_refused(row, live);
            for (const auto way : {AllBars, LiveBars, LiveTrades}) ok &= check_early_orders(row, way);
        } else if (std::string(row.input) != "1D") {
            ok &= check(row, EveryTick);
        }
        // Live from the first or from the second row of each later bar on.
        const auto inputs = rows_of(row);
        const auto first_row = [&](std::size_t bar) {
            return static_cast<std::size_t>(std::find_if(inputs.begin(), inputs.end(),
                [&](const Bar& input) { return input.timestamp >= row.labels[bar]; }) - inputs.begin());
        };
        std::vector<std::size_t> starts;
        for (std::size_t bar = 1; bar < row.labels.size(); ++bar)
            starts.insert(starts.end(), {first_row(bar), first_row(bar) + 1});
        // The rows of a counted chart begin before its first bar. A live run can begin among them
        // or with that bar, and what lies before it is no chart bar there either.
        if (row.kind == Row::Counted) starts.insert(starts.end(), {1, first_row(0)});
        for (const auto known : starts)
            for (const auto way : {LiveBars, LiveTrades}) ok &= check(row, way, known);
    }
    return ok ? 0 : 1;
}
