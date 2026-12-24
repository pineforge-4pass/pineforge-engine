// The first chart bar can open before its first row. Requests see the same closes
// whether the run joins those rows or takes the chart bars themselves.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
using Bars = std::vector<Bar>;
constexpr Time hour = 3'600'000, day = 24 * hour;
constexpr Time january = native_calendar::native_civil_days(2024, 1, 1) * day;
const double absent = na<double>();

// Day one is 1 January. Each row trades one unit at a price one higher than the last.
constexpr Time date(int n) { return january + (n - 1) * day; }

Bar candle(Time open, double first, double last) {
    return {first, last, first, last, last - first + 1, open};
}

Bars days(int first, int last) {
    Bars rows;
    for (int n = first; n <= last; ++n) rows.push_back(candle(date(n), n, n));
    return rows;
}

struct Chart {
    const char *input, *period;
    Bars rows, bars;
    const char* zone = "UTC";
    const char* hours = "24x7";
};

enum Site { Off, On, Chosen, Sites };
constexpr const char* site_names[]{"lookahead off", "lookahead on", "chosen during the run"};
using Shown = std::array<Bar, Sites>;
const Bar none{absent, absent, absent, absent, absent, 0};

struct Requests final : source::PineStrategyHost {
    const Bars& input;
    const std::string timeframe;
    const bool chooses;  // whether the script makes a request during the run
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    std::size_t next = 0;
    Shown shown{none, none, none};
    struct Read {
        Time open;
        double close;
        Shown bars;
    };
    std::vector<Read> reads;

    Requests(const Bars& rows, const char* tf, bool during_run = true)
        : input(rows), timeframe(tf), chooses(during_run) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Off, timeframe, input_tf_, false, false);
        register_security_eval(On, timeframe, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == On) shown[static_cast<std::size_t>(id)] = bar;
    }
    void clear_security(int id) override { shown[static_cast<std::size_t>(id)] = none; }
    void on_source_bar(const Bar& bar) override {
        if (chooses) choose();
        reads.push_back({bar.timestamp, bar.close, shown});
    }
    // A request chosen during the run takes the input up to this chart bar's end.
    void choose() {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(timeframe, false, false, false, false));
        const auto end = chart_time_close();
        for (; next < input.size() && input[next].timestamp < end; ++next) {
            const auto at = static_cast<std::uint64_t>(next);
            cursor->feed({input[next], at, at + 1}, [&](const Bar& value, bool complete) {
                if (complete) shown[Chosen] = value;
            }, [] {});
        }
    }
};

bool same(double a, double b) { return a == b || (is_na(a) && is_na(b)); }

bool check(const Chart& chart, const char* tf, const std::vector<double>& off,
           const std::vector<double>& on, std::optional<Time> start = std::nullopt) {
    bool ok = true;
    for (bool joined : {true, false}) {
        const auto& input = joined ? chart.rows : chart.bars;
        const auto label = std::string(tf) + " on " + chart.period
            + (joined ? std::string(" from ") + chart.input : " supplied as chart bars")
            + (start ? ", stated start" : ", default start");
        Requests host(input, tf);
        host.set_syminfo_timezone(chart.zone);
        host.set_syminfo_session(chart.hours);
        if (start) host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(*start));
        host.run(input.data(), static_cast<int>(input.size()), joined ? chart.input : chart.period, chart.period);
        if (host.last_run_status() != 0 || !host.last_error().empty()
            || host.reads.size() != chart.bars.size() || host.next != input.size()) {
            std::cerr << "NOT COMPARED " << label << ": expected " << chart.bars.size() << " bars, "
                      << input.size() << " input rows, status 0 and no error; got " << host.reads.size()
                      << ", " << host.next << ", " << host.last_run_status() << ", '" << host.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (std::size_t i = 0; i < chart.bars.size(); ++i) {
            const auto& bar = chart.bars[i];
            const auto& read = host.reads[i];
            if (read.open != bar.timestamp || read.close != bar.close) {
                std::cerr << "NOT COMPARED " << label << ", chart bar " << i << ": expected "
                          << bar.timestamp << " closing at " << bar.close << ", got "
                          << read.open << " closing at " << read.close << '\n';
                ok = false;
                continue;
            }
            for (std::size_t site = 0; site < Sites; ++site) {
                const double want = (site == On ? on : off).at(i);
                const double got = read.bars[site].close;
                if (same(got, want)) continue;
                std::cerr << "FAIL " << label << ", " << site_names[site] << ", chart bar " << i
                          << " at " << read.open << ": expected " << want << ", got " << got << '\n';
                ok = false;
            }
        }
    }
    return ok;
}

// A file that begins on Monday, the 8th, inside three days that opened before it.
struct CutStart {
    const char *input, *hours;
    std::size_t before;      // so many rows lie before the chart's first bar
    std::vector<int> opens;  // the days on which the chart's bars open. The last one only ends the list.
};
enum class Way { whole, bars, trades };
constexpr const char* way_names[]{"all rows at once", "live, by finished rows", "live, by trades"};

int day_of(Time at) { return static_cast<int>((at - january) / day) + 1; }
int week_of(int number) { return (number - 8) / 7; }  // counted from the 8th

// Each row has a price of its own. The one that opens the chart's first bar has the high and the
// low of its week.
Bars rows_of(const CutStart& chart) {
    const bool closes = chart.hours[0] == '0';  // from 9:30 to 16:00, and only from Monday to Friday
    const Time step = chart.input == std::string("720") ? day / 2 : day;
    Bars rows;
    for (Time at = date(8) + (closes ? 19 * hour / 2 : 0); at < date(22); at += step) {
        if (closes && (day_of(at) - 1) % 7 > 4) continue;
        const double price = 100 + static_cast<double>(rows.size());
        const double range = rows.size() == chart.before ? 50 : 1;
        rows.push_back({price, price + range, price - range, price, 4, at});
    }
    return rows;
}

// The bar of a week, out of the first `count` rows.
Bar week_bar(const Bars& rows, int week, std::size_t count) {
    Bar held = none;
    for (std::size_t i = 0; i < count; ++i) {
        const Bar& row = rows[i];
        if (week_of(day_of(row.timestamp)) != week) continue;
        if (is_na(held.open)) {
            held = row;
            continue;
        }
        held.high = std::max(held.high, row.high);
        held.low = std::min(held.low, row.low);
        held.close = row.close;
        held.volume += row.volume;
    }
    return held;
}

// Whether the run took every row. A live one begins with the first `known` rows. A row is four trades.
bool play(Requests& host, const CutStart& chart, Way way, std::size_t known) {
    const auto& rows = host.input;
    if (way == Way::whole) {
        host.run(rows.data(), static_cast<int>(rows.size()), chart.input, "3D");
        return host.last_run_status() == 0;
    }
    if (!host.stream_begin(rows.data(), static_cast<int>(known), chart.input, "3D")) return false;
    std::uint64_t number = 0;
    for (std::size_t i = known; i < rows.size(); ++i) {
        const Bar& row = rows[i];
        if (way == Way::bars) {
            if (!host.stream_push_bar(row)) return false;
            continue;
        }
        auto time = row.timestamp;
        for (const double price : {row.open, row.high, row.low, row.close}) {
            if (!host.stream_push_tick({time, ++number, price, row.volume / 4})) return false;
            time += hour / 60;
        }
    }
    return (way == Way::bars || host.stream_advance_time(date(22))) && host.stream_end(false);
}

// The days before the chart's first bar are no chart bar, but a request for weeks counts their rows
// and all that follow. 1.16.0 does so, too: the first week of a market that never closes has seven
// days. A live run that begins among these days or behind them reads and shows the same.
bool every_row_counts(const CutStart& chart, Way way, std::size_t known) {
    const auto rows = rows_of(chart);
    const auto rows_before = [&](int number) {
        return static_cast<std::size_t>(std::lower_bound(rows.begin(), rows.end(), date(number),
            [](const Bar& row, Time at) { return row.timestamp < at; }) - rows.begin());
    };
    const bool live = way != Way::whole;
    Requests host(rows, "1W", !live);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(chart.hours);
    const bool played = play(host, chart, way, known);
    const auto label = std::string("1W on 3D from ") + chart.input + ", " + chart.hours + ", "
        + way_names[static_cast<int>(way)] + (live ? " behind row " + std::to_string(known) : "");
    if (!played || !host.last_error().empty() || host.reads.size() + 1 != chart.opens.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << chart.opens.size() - 1
                  << " bars and no error, got " << host.reads.size() << ", '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < host.reads.size(); ++i) {
        const int opens = chart.opens[i], next = chart.opens[i + 1];
        // With lookahead it is the week that holds the chart bar's first day. A live run knows it
        // up to the chart bar's end. Without lookahead it is the last week that is over by then.
        const Bar ahead = week_bar(rows, week_of(opens), live ? rows_before(next) : rows.size());
        const Bar over = week_bar(rows, week_of(next) - 1, rows.size());
        for (const Site site : {Off, On, Chosen}) {
            if (live && site == Chosen) continue;
            const Bar& want = site == On ? ahead : over;
            const Bar& got = host.reads[i].bars[site];
            if (day_of(host.reads[i].open) == opens && same(got.open, want.open) && same(got.high, want.high)
                && same(got.low, want.low) && same(got.close, want.close) && same(got.volume, want.volume))
                continue;
            std::cerr << "FAIL " << label << ", " << site_names[site] << ": expected the chart bar of day " << opens
                      << " with open/high/low/close/volume " << want.open << '/' << want.high << '/' << want.low
                      << '/' << want.close << '/' << want.volume << ", got that of day "
                      << day_of(host.reads[i].open) << " with " << got.open << '/' << got.high << '/' << got.low
                      << '/' << got.close << '/' << got.volume << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // Wednesday 3 January is the first row. Each week closes on Sunday.
    const Chart weeks{"1D", "1W", days(3, 28),
                      {candle(date(1), 3, 7), candle(date(8), 8, 14),
                       candle(date(15), 15, 21), candle(date(22), 22, 28)}};
    bool ok = check(weeks, "1W", {7, 14, 21, 28}, {7, 14, 21, 28});
    // WeekCount::each_year in pineforge/timeframe.hpp counts from the year's first Monday.
    // That was 1 January 2024, so the pairs open on the 1st and 15th. With lookahead
    // both weeks show the second Sunday's close.
    ok &= check(weeks, "2W", {absent, 14, 14, 28}, {14, 14, 28, 28});

    // January has 31 days, February 29 and March 31. Together they close the quarter.
    const Chart months{"1D", "1M", days(10, 91),
                       {candle(date(1), 10, 31), candle(date(32), 32, 60), candle(date(61), 61, 91)}};
    ok &= check(months, "1M", {31, 60, 91}, {31, 60, 91});
    ok &= check(months, "3M", {absent, absent, 91}, {91, 91, 91});

    // In January the session runs from 23:00 UTC to 22:00 the next day. From Tuesday
    // at midnight there are 22 hours left in the first day, then 23 in the second.
    Chart nights{"60", "1D", {}, {candle(date(2) - hour, 1, 22), candle(date(3) - hour, 23, 45)},
                 "America/New_York", "1800-1700"};
    for (auto t = date(2); t < date(3) + 22 * hour; t += hour) {
        if (t == date(2) + 22 * hour) continue;
        const double price = 1 + static_cast<double>(nights.rows.size());
        nights.rows.push_back(candle(t, price, price));
    }
    ok &= check(nights, "1D", {22, 45}, {22, 45});

    // Pairs count from 1 January. The 2nd alone makes no chart bar. The first whole
    // pair is 3-4 January, and the four days that opened on the 1st stay out too.
    const Chart pairs{"1D", "2D", days(2, 8),
                      {candle(date(3), 3, 4), candle(date(5), 5, 6), candle(date(7), 7, 8)}};
    ok &= check(pairs, "2D", {4, 6, 8}, {4, 6, 8});
    ok &= check(pairs, "4D", {absent, absent, 8}, {absent, 8, 8});

    // Three days count from 1 January, too. The 8th lies in the 7th to the 9th where the market
    // never closes, and in the 4th, the 5th and the 8th where it trades from Monday to Friday.
    const std::vector<CutStart> cut_starts{{"1D", "24x7", 2, {10, 13, 16, 19, 22}},
                                           {"720", "24x7", 4, {10, 13, 16, 19, 22}},
                                           {"1D", "0930-1600", 1, {9, 12, 17, 22}}};
    for (const auto& chart : cut_starts) {
        ok &= every_row_counts(chart, Way::whole, 0);
        for (const std::size_t known : std::set<std::size_t>{1, chart.before, chart.before + 1})
            for (const Way way : {Way::bars, Way::trades}) ok &= every_row_counts(chart, way, known);
    }

    // With Wednesday stated, neither the week nor the pair that opened on Monday counts.
    ok &= check(weeks, "1W", {absent, 14, 21, 28}, {absent, 14, 21, 28}, date(3));
    ok &= check(weeks, "2W", {absent, absent, absent, 28}, {absent, absent, 28, 28}, date(3));
    return ok ? 0 : 1;
}
