#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A chart bar of weeks, months or several days that a run joins from shorter rows opens
// with its first day that trades. docs/pages/streaming.md: "A bar of days, weeks or months
// carries the opening of its first day with trading by session and lists." The script reads
// that time, its trades are dated by it, and the bar ends with the price of its last row. A
// bar that the chart itself has keeps its own time and price. The dates and prices are made up.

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
        Own,      // the chart's own bars are handed in with these opens
        Counted,  // several days. A script counts the dates that trade, live too
        Program,  // several days. A C++ strategy counts all dates
    } kind = Plain;
    int late = 0;               // a date that is listed with the hours 10:30 to 16:00
    int extra = 0;              // a Saturday that trades
};

struct Shown {
    Stamp open;
    double close;
};
bool operator==(const Shown& a, const Shown& b) { return a.open == b.open && a.close == b.close; }

std::vector<Bar> rows_of(const Row& row) {
    std::vector<Bar> rows;
    const std::string input = row.input;
    const int step = input == "1D" ? 1440 : std::stoi(input);
    for (auto day = row.from; day <= row.until; ++day) {
        const auto civil = native_calendar::native_civil_date(day);
        const auto date = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        const bool off = std::find(row.off.begin(), row.off.end(), date) != row.off.end();
        if (((day + 3) % 7 >= 5 && date != row.extra) || (off && row.kind != Row::Traded)) continue;
        for (int m = date == row.late ? 630 : row.hours.opens; m < row.hours.closes; m += step) {
            const double price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price, price, price, 1, (day * 1440 + m) * minute});
        }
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

class Script final : public source::PineStrategyHost {
public:
    std::vector<Shown> bars;

    Script(const Row& row, bool every_tick) : every_tick_(every_tick) {
        source::PineStrategyConfig config{};
        if (every_tick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
            config.src_series_active = true;
        }
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.hours.text);
        for (const int date : row.off) add_session_holiday(date);
        if (row.late) add_session_correction(row.late, "1030-1600");
    }

private:
    void on_source_bar(const Bar& bar) override {
        if (bars.empty() || bars.back().open != bar.timestamp) bars.push_back({bar.timestamp, bar.close});
        bars.back().close = bar.close;
        if (every_tick_) return;
        // In and out on every bar.
        if (live_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }

    const bool every_tick_;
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
    for (auto i = known; i < rows.size(); ++i)
        if (way == LiveBars ? !script.stream_push_bar(rows[i])
                            : !script.stream_push_tick({rows[i].timestamp, i, rows[i].close, 1})) return false;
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
    {"the chart's own weeks beside half hours", "30", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115},
     from_monday, Row::Own},
    {"the chart's own weeks beside days", "1D", "1W", by_day, on(2001, 1, 8), on(2001, 1, 26), {20010115},
     from_monday, Row::Own},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        if (row.kind != Row::Own && row.kind != Row::Counted) ok &= check_program(row);
        if (row.kind == Row::Program) continue;
        ok &= check(row, AllBars);
        if (row.kind == Row::Own) continue;
        // A calculation at every tick takes no days as input.
        if (row.kind != Row::Counted && std::string(row.input) != "1D") ok &= check(row, EveryTick);
        // Live from the first or from the second row of each later bar on.
        const auto inputs = rows_of(row);
        for (std::size_t bar = 1; bar < row.labels.size(); ++bar) {
            const auto first = std::find_if(inputs.begin(), inputs.end(),
                [&](const Bar& input) { return input.timestamp >= row.labels[bar]; }) - inputs.begin();
            for (const int more : {0, 1})
                for (const auto way : {LiveBars, LiveTrades})
                    ok &= check(row, way, static_cast<std::size_t>(first + more));
        }
    }
    return ok ? 0 : 1;
}
