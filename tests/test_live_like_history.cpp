#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

// A live run starts wherever a run over history starts. One script runs over
// all bars at once, and live behind a warmup of two thirds of them: bar by bar,
// and from trades while the clock goes on. It reads the same values on every
// bar and makes the same trades. The prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// A time in UTC.
constexpr Stamp at(int year, int month, int day, int hhmm = 0) {
    return (native_calendar::native_civil_days(year, month, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

std::vector<Stamp> every(Stamp distance, Stamp first, int count) {
    std::vector<Stamp> opens;
    for (int i = 0; i < count; ++i) opens.push_back(first + i * distance);
    return opens;
}

// The bars of round-the-clock hours: counted from each day's opening, the last
// one cut by the next day's. The last opening only ends the list.
std::vector<Stamp> cells(int minutes, const std::vector<Stamp>& days) {
    std::vector<Stamp> opens;
    for (std::size_t i = 1; i < days.size(); ++i)
        for (auto open = days[i - 1]; open < days[i]; open += minutes * minute) opens.push_back(open);
    return opens;
}

// Monday to Friday, 8 to 12 January 2001, and the Monday after them, in UTC.
std::vector<Stamp> january(const std::vector<int>& times) {
    std::vector<Stamp> opens;
    for (const int day : {8, 9, 10, 11, 12, 15})
        for (const int time : times) opens.push_back(at(2001, 1, day, time));
    return opens;
}

struct Month {
    int year, month;
    std::vector<int> days;
};

// 09:30 in New York is 14:30 UTC, and 13:30 UTC from 1 April to 27 October 2001.
std::vector<Stamp> mornings(const std::vector<Month>& months) {
    std::vector<Stamp> opens;
    for (const auto& [year, month, days] : months)
        for (const int day : days) opens.push_back(at(year, month, day, month > 3 && month < 11 ? 1330 : 1430));
    return opens;
}

struct Row {
    const char* name;
    const char* period;
    const char* hours;
    const char* zone;
    std::vector<Stamp> opens;
    double middle = 100;        // the prices go from five below it to five above
    bool volume_holes = false;  // every fifth bar has no volume
    bool by_trades = true;      // live from trades as well
};

std::vector<Bar> bars_of(const Row& row) {
    const auto price = [&](std::size_t i) { return row.middle + static_cast<double>(i * 7 % 11) - 5; };
    std::vector<Bar> bars;
    for (std::size_t i = 0; i < row.opens.size(); ++i) {
        const double open = price(i), close = price(i + 1);
        const double volume = row.volume_holes && i % 5 == 3 ? std::numeric_limits<double>::quiet_NaN()
                                                             : static_cast<double>(1 + i % 3);
        bars.push_back({open, std::max(open, close) + 1, std::min(open, close) - 1, close, volume, row.opens[i]});
    }
    return bars;
}

// Numbers with their names, one line for each bar or trade.
using Table = std::vector<std::vector<double>>;
const std::vector<const char*> bar_names{
    "time", "open", "high", "low", "close", "volume", "close time", "time of the day", "close of the day",
    "trading date", "new day", "first bar", "last bar", "average", "daily bars", "daily time", "daily open",
    "daily high", "daily low", "daily close", "daily volume", "position", "equity"};
const std::vector<const char*> trade_names{
    "entry time", "exit time", "entry price", "exit price", "quantity", "profit"};

class Script final : public source::PineStrategyHost {
public:
    Table reads;  // what the script sees at the end of each bar

    explicit Script(const Row& row) {
        set_syminfo_timezone(row.zone);
        set_chart_timezone(row.zone);
        set_syminfo_session(row.hours);
    }

    Table trades() const {
        Table rows;
        for (int i = 0; i < trade_count(); ++i) {
            const auto trade = get_trade(i);
            rows.push_back({static_cast<double>(trade.entry_time), static_cast<double>(trade.exit_time),
                            trade.entry_price, trade.exit_price, trade.qty, trade.pnl});
        }
        return rows;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        // A chart of days or weeks has no days to ask for.
        const auto period = native_calendar::parse_timeframe(input_tf_);
        if (period && period->is_fixed()) register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        daily_ = bar;
        ++days_;
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const bool new_day = before_ && tf_change(before_, time, "D", tz, hours);
        before_ = time;
        reads.push_back({static_cast<double>(time), bar.open, bar.high, bar.low, bar.close, bar.volume,
                         static_cast<double>(time_close()),
                         static_cast<double>(pine_time(time, "D", "", "", session_timeframe(), tz, hours)),
                         static_cast<double>(pine_time_close(time, "D", "", "", session_timeframe(), tz, hours)),
                         static_cast<double>(pine_time_tradingday_calendar(time)), double(new_day),
                         double(bool(session_isfirstbar_)), double(bool(session_islastbar_)),
                         average_.compute(bar.close, bar.volume, time, tz, hours), days_,
                         static_cast<double>(daily_.timestamp), daily_.open, daily_.high, daily_.low,
                         daily_.close, daily_.volume,
                         signed_position_size(), current_equity() + open_profit(bar.close)});
        // In and out on every bar, so some trade goes over each closed time.
        if (signed_position_size() > 0) strategy_close("A");
        else strategy_entry("A", true);
    }

    ta::VWAP average_;
    Bar daily_{};
    double days_ = 0;
    Stamp before_ = 0;
};

enum Run { Whole, Bars, Trades };
constexpr const char* run_names[]{"all bars at once", "live, bar by bar", "live, trade by trade"};

// A bar as four trades in its first minutes, each with a quarter of the volume.
bool trade(Script& script, const Bar& bar, Stamp time, std::uint64_t& number) {
    for (const double price : {bar.open, bar.high, bar.low, bar.close}) {
        if (!script.stream_push_tick({time, ++number, price, bar.volume / 4})) return false;
        time += minute;
    }
    return true;
}

// Whether the run took every bar.
bool play(Script& script, const Row& row, const std::vector<Bar>& bars, Run run) {
    const auto warmup = bars.size() * 2 / 3;
    bool ok = true;
    if (run == Whole) {
        script.run(bars.data(), static_cast<int>(bars.size()), row.period, row.period);
        ok = !script.last_run_status() && script.last_error().empty();
    } else {
        const auto calendar = native_calendar::parse_session(row.hours, row.zone, native_calendar::as_written)
                                  .value().restarting_periods_each_year();
        const auto period = native_calendar::parse_timeframe(row.period).value();
        std::uint64_t number = 0;
        ok = script.stream_begin(bars.data(), static_cast<int>(warmup), row.period, row.period);
        for (auto i = warmup; ok && i < bars.size(); ++i) {
            if (run == Bars) {
                ok = script.stream_push_bar(bars[i]);
                continue;
            }
            const auto cell = native_calendar::interval_containing(calendar, period, bars[i].timestamp).value();
            ok = trade(script, bars[i], cell.eligible_open_ms, number);
            // The clock ends every second bar, the next bar's first trade the others.
            if (ok && (i % 2 || i + 1 == bars.size())) ok = script.stream_advance_time(cell.next_input_open_ms);
        }
        ok = ok && script.stream_end(false);
    }
    if (ok && script.reads.size() == bars.size()) return true;
    std::cerr << "FAIL " << row.name << ", " << run_names[run] << ": expected " << bars.size()
              << " bars without an error, got " << script.reads.size() << ", '" << script.last_error() << "'\n";
    return false;
}

// Every value that differs is named once, with its first bar or trade.
bool same(const Row& row, Run run, const std::vector<const char*>& names, const Table& got, const Table& want) {
    const auto say = [&]() -> std::ostream& {
        return std::cerr << "FAIL " << row.name << ", " << run_names[run] << ": ";
    };
    if (want.empty() || got.size() != want.size()) {
        say() << "expected " << want.size() << " lines and more than none, got " << got.size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t k = 0; k < want[0].size(); ++k)
        for (std::size_t i = 0; i < want.size(); ++i) {
            const double a = got[i][k], b = want[i][k];
            if (a == b || (std::isnan(a) && std::isnan(b))) continue;
            say() << names[k] << " of line " << i << ", " << static_cast<Stamp>(want[i][0]) << ": expected "
                  << std::to_string(b) << ", got " << std::to_string(a) << '\n';
            ok = false;
            break;
        }
    return ok;
}

bool check(const Row& row) {
    const auto bars = bars_of(row);
    Script whole(row);
    if (!play(whole, row, bars, Whole)) return false;
    // The script reads the bars of the file.
    Table file;
    for (const auto& bar : bars)
        file.push_back({static_cast<double>(bar.timestamp), bar.open, bar.high, bar.low, bar.close, bar.volume});
    bool ok = same(row, Whole, bar_names, whole.reads, file);
    for (const Run run : {Bars, Trades}) {
        if (run == Trades && !row.by_trades) continue;
        Script live(row);
        ok &= play(live, row, bars, run) && same(row, run, bar_names, live.reads, whole.reads)
            && same(row, run, trade_names, live.trades(), whole.trades());
    }
    return ok;
}

constexpr const char* new_york = "America/New_York";
// Midnights in New York. 1 April 2001 has 23 hours, 28 October 2001 has 25.
const std::vector<Stamp> spring{at(2001, 3, 28, 500), at(2001, 3, 29, 500), at(2001, 3, 30, 500), at(2001, 3, 31, 500),
                                at(2001, 4, 1, 500), at(2001, 4, 2, 400), at(2001, 4, 3, 400)};
const std::vector<Stamp> autumn{at(2001, 10, 24, 400), at(2001, 10, 25, 400), at(2001, 10, 26, 400), at(2001, 10, 27, 400),
                                at(2001, 10, 28, 400), at(2001, 10, 29, 500), at(2001, 10, 30, 500)};

const std::vector<Row> rows{
    // 300 bars of 15 minutes are three days and three hours. The warmup of 200
    // ends on the third day at 02:00, and that day closes live.
    {"bars without volume", "15", "24x7", "UTC", every(15 * minute, at(2001, 1, 8), 300), 100, true},
    {"prices at zero and below", "15", "24x7", "UTC", every(15 * minute, at(2001, 1, 8), 300), 0},
    // The openings below follow the calendar's own sentences. "Fixed buckets add
    // elapsed UTC seconds/minutes from the session-day origin", and end no later
    // than the next one. 1440 minutes are 205 bars of 7 and one of 5.
    {"7 minutes", "7", "24x7", "UTC", cells(7, every(1440 * minute, at(2001, 1, 8), 5))},
    {"240 minutes, a day of 23 hours", "240", "24x7", new_york, cells(240, spring)},
    {"120 minutes, a day of 23 hours", "120", "24x7", new_york, cells(120, spring)},
    {"45 minutes, a day of 23 hours", "45", "24x7", new_york, cells(45, spring)},
    {"240 minutes, a day of 25 hours", "240", "24x7", new_york, cells(240, autumn)},
    {"120 minutes, a day of 25 hours", "120", "24x7", new_york, cells(120, autumn)},
    {"45 minutes, a day of 25 hours", "45", "24x7", new_york, cells(45, autumn)},
    // "A comma starts a new grid at its window's open."
    {"60 minutes, a break at noon", "60", "0930-1200,1300-1600:23456", "UTC",
     january({930, 1030, 1130, 1300, 1400, 1500})},
    // A break that counts: the bar of 12:30 trades from 13:00, and so a trade in
    // it has another time than the bar.
    {"60 minutes, a bar that opens in the break", "60", "0930-1130U1300-1500:23456", "UTC",
     january({930, 1030, 1230, 1330, 1430}), 100, false, false},
    // Days and weeks are New York's. The clock changes on Sunday, 1 April 2001.
    {"one day", "D", "0930-1600", new_york,
     mornings({{2001, 3, {12, 13, 14, 15, 16, 19, 20, 21, 22, 23, 26, 27, 28, 29, 30}}, {2001, 4, {2, 3, 4, 5, 6}}})},
    // Times before 1970 are below zero. 15 December 1969 is a Monday.
    {"one day, from before 1970", "D", "0930-1600", new_york,
     mornings({{1969, 12, {15, 16, 17, 18, 19, 22, 23, 24, 25, 26, 29, 30, 31}}, {1970, 1, {1, 2, 5, 6, 7}}})},
    {"one week", "W", "0930-1600", new_york,
     mornings({{2001, 2, {12, 19, 26}}, {2001, 3, {5, 12, 19, 26}}, {2001, 4, {2, 9}}})},
    // Each year counts its weeks from its first Monday: 1 January 2001 and
    // 7 January 2002. So the bar of 31 December 2001 holds one week.
    {"two weeks", "2W", "0930-1600", new_york,
     mornings({{2001, 1, {1, 15, 29}}, {2001, 2, {12, 26}}, {2001, 3, {12, 26}}, {2001, 4, {9, 23}}})},
    {"two weeks, a new year", "2W", "0930-1600", new_york,
     mornings({{2001, 9, {10, 24}}, {2001, 10, {8, 22}}, {2001, 11, {5, 19}}, {2001, 12, {3, 17, 31}},
               {2002, 1, {7, 21}}, {2002, 2, {4}}})},
    // "nD keys restart on January 1", also over a year's last days. A bar opens
    // with the first of its dates that trades: 18 and 19 March 2001 are a Sunday
    // and a Monday, and so are 9 and 10 December.
    {"two days, the clock changes", "2D", "0930-1600", new_york,
     mornings({{2001, 3, {12, 14, 16, 19, 20, 22, 26, 28, 30}}, {2001, 4, {2, 3, 5, 9}}})},
    {"two days, a new year", "2D", "0930-1600", new_york,
     mornings({{2001, 12, {3, 5, 7, 10, 11, 13, 17, 19, 21, 24, 25, 27, 31}}, {2002, 1, {1, 3, 7, 9}}})},
    {"three days, the clock changes", "3D", "0930-1600", new_york,
     mornings({{2001, 3, {5, 8, 12, 14, 19, 20, 23, 26, 29}}, {2001, 4, {2, 4, 9, 10}}})},
    {"three days, a new year", "3D", "0930-1600", new_york,
     mornings({{2001, 12, {3, 6, 10, 12, 17, 18, 21, 24, 27, 31}}, {2002, 1, {1, 4, 7, 10}}})},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
