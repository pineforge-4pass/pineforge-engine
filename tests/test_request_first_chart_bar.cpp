// The first chart bar can open before its first row. Requests see the same closes
// whether the run joins those rows or takes the chart bars themselves.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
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
using Prices = std::array<double, Sites>;

struct Requests final : source::PineStrategyHost {
    const Bars& input;
    const std::string timeframe;
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    std::size_t next = 0;
    Prices shown{absent, absent, absent};
    struct Read {
        Time open;
        double close;
        Prices prices;
    };
    std::vector<Read> reads;

    Requests(const Bars& rows, const char* tf) : input(rows), timeframe(tf) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Off, timeframe, input_tf_, false, false);
        register_security_eval(On, timeframe, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == On) shown[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int id) override { shown[static_cast<std::size_t>(id)] = absent; }
    void on_source_bar(const Bar& bar) override {
        // A request chosen during the run takes the input up to this chart bar's end.
        if (!cursor) cursor.emplace(make_runtime_security_cursor(timeframe, false, false, false, false));
        const auto end = chart_time_close();
        for (; next < input.size() && input[next].timestamp < end; ++next) {
            const auto at = static_cast<std::uint64_t>(next);
            cursor->feed({input[next], at, at + 1}, [&](const Bar& value, bool complete) {
                if (complete) shown[Chosen] = value.close;
            }, [] {});
        }
        reads.push_back({bar.timestamp, bar.close, shown});
    }
};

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
            constexpr const char* names[]{"lookahead off", "lookahead on", "chosen during the run"};
            for (std::size_t site = 0; site < Sites; ++site) {
                const double want = (site == On ? on : off).at(i);
                const double got = read.prices[site];
                if (got == want || (is_na(got) && is_na(want))) continue;
                std::cerr << "FAIL " << label << ", " << names[site] << ", chart bar " << i
                          << " at " << read.open << ": expected " << want << ", got " << got << '\n';
                ok = false;
            }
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

    // With Wednesday stated, neither the week nor the pair that opened on Monday counts.
    ok &= check(weeks, "1W", {absent, 14, 21, 28}, {absent, 14, 21, 28}, date(3));
    ok &= check(weeks, "2W", {absent, absent, absent, 28}, {absent, absent, 28, 28}, date(3));
    return ok ? 0 : 1;
}
