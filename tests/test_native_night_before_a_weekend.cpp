// The night before a weekend, as a C++ program meets it.
//
// Source of every expected value: docs/pages/native-engine.md, "Reading the
// run back": "an overnight session is one day across local midnight, and the
// night before a weekend ends its day, though the limits and a daily series
// count it under Monday's date"; and "Hours that name no days mean Monday to
// Friday". Version 1.16.0 gives the same marks over all bars. Live it refused
// Monday's first bar by day where the hours name no days.
//
// Quarter hours in, bars of an hour. The input k stands still at k, an offset
// from 1000, for a short position below it. Orders trade behind the
// calculation, at the bar's own close. Hours of a night and a day part:
//   bars 1 to 5    a day, 08:45 to 13:45          inputs 0 to 19
//   bars 6 to 19   its night, 15:00 to 05:00      inputs 20 to 75
//   bars 20 to 24  the next day that trades       inputs 76 to 95
//   bars 25, 26    two hours of that day's night  inputs 96 to 103
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

constexpr std::int64_t minute = 60000, day = 1440 * minute;
constexpr std::int64_t friday = 1735862400000LL, sunday = friday + 2 * day;  // January 3, 2025
constexpr std::int64_t tuesday = friday + 4 * day;

int failures = 0;

template <typename T>
void same(const std::string& row, const std::vector<T>& got, const std::vector<T>& want) {
    if (got == want) return;
    ++failures;
    std::printf("FAIL %s: got", row.c_str());
    for (const T& value : got) std::printf(" %g", static_cast<double>(value));
    std::printf(", expected");
    for (const T& value : want) std::printf(" %g", static_cast<double>(value));
    std::printf("\n");
}

struct Program final : NativeStrategyHost {
    int way = 1, buy_at = 6, bars = 0, inputs = 0;
    bool once_a_day = false;
    std::vector<int> opening, closing;  // the bars that carry the marks
    std::vector<double> paid;
    std::vector<double> series;  // of each bar the open, the close and the input it comes with

    void on_native_input(const Bar&, const NativeInputContext&) override { ++inputs; }
    void on_native_bar(const Bar&, const NativeDecisionContext& context) override {
        ++bars;
        if (context.opens_session_day) opening.push_back(bars);
        if (context.closes_session_day) closing.push_back(bars);
        if (bars == buy_at || (once_a_day && (bars == 20 || bars == 25)))
            (void)submit({no::Transact{1.0 * way}, "open", ""});
        else if (!once_a_day && context.closes_session_day && physical_position().signed_units != 0)
            (void)submit({no::Flatten{}, "close", ""});
    }
    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        paid.push_back(way * (fill.resolved_price - 1000));
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        series.push_back(way * (bar.open - 1000));
        series.push_back(way * (bar.close - 1000));
        series.push_back(inputs - 1);
    }
};

NativeRunSpec settings(const std::string& hours) {
    NativeRunSpec spec;
    spec.identity = {"night-before-a-weekend", 1};
    spec.input_tf = "15";
    spec.script_tf = "60";
    spec.tickerid = "TEST:NIGHT";
    spec.timezone = "UTC";
    spec.session = hours;
    spec.initial_capital = 100000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 1;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    spec.close_execution = NativeCloseExecution::AfterCalculation;
    return spec;
}

void add(std::vector<std::int64_t>& inputs, std::int64_t date, int from, int to) {
    for (int at = from; at < to; at += 15) inputs.push_back(date + at * minute);
}

std::vector<std::int64_t> a_night_between(std::int64_t date, std::int64_t next) {
    std::vector<std::int64_t> inputs;
    add(inputs, date, 525, 825);
    add(inputs, date, 900, 1740);
    add(inputs, next, 525, 825);
    add(inputs, next, 900, 1020);
    return inputs;
}

void drive(const std::string& row, Program& program, const NativeRunSpec& spec,
           const std::vector<std::int64_t>& inputs, bool live) {
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        const double price = 1000 + program.way * static_cast<double>(k);
        bars.push_back({price, price, price, price, 1, inputs[k]});
    }
    bool ok = program.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ok && !live) program.run(bars.data(), static_cast<int>(bars.size()));
    if (live) {
        ok = ok && program.stream_begin(bars.data(), 1, spec.input_tf, spec.script_tf);
        for (std::size_t k = 1; k < bars.size(); ++k) ok = ok && program.stream_push_bar(bars[k]);
        ok = ok && program.stream_end(false);
    }
    if (ok && program.native_state().kind == NativeLifecycleKind::Completed) return;
    ++failures;
    std::printf("FAIL %s: the run stopped: %s\n", row.c_str(), program.last_error().c_str());
}

// A program buys on the sixth bar and is out where the marks say that the day
// ends: before the weekend, or before a Wednesday without trading, whether the
// bars lack that day or the hours leave it out.
void a_program_goes_flat_with_the_day() {
    const auto weekend = a_night_between(friday, friday + 3 * day);
    const auto wednesday_off = a_night_between(tuesday, tuesday + 2 * day);
    std::vector<std::int64_t> one_window;
    add(one_window, friday, 900, 960);
    add(one_window, sunday, 1020, 1140);
    struct Row {
        std::string hours;
        const std::vector<std::int64_t>& inputs;
        bool live;
        int buy_at;
        std::vector<int> opening, closing;
        std::vector<double> paid;
    };
    const Row rows[] = {
        {"1500-0500,0845-1345:23456", weekend, false, 6, {1, 6, 20, 25}, {5, 19, 24, 26}, {23, 75}},
        {"1500-0500,0845-1345", weekend, false, 6, {1, 6, 20, 25}, {5, 19, 24, 26}, {23, 75}},
        // A stream goes on, so its last bar ends nothing.
        {"1500-0500,0845-1345:23456", weekend, true, 6, {1, 6, 20, 25}, {5, 19, 24}, {23, 75}},
        // Sunday's evening is open and has no bar, so Monday by day opens the day.
        {"1500-0500,0845-1345", weekend, true, 6, {1, 6, 20, 25}, {5, 19, 24}, {23, 75}},
        // The day part first in the text. expectation corrected: a day opens with bars 1 and 20 and closes with 19 and
        // 26 -> as in the first row, because "a part over midnight ends on its trading date, wherever it stands in the
        // text" (docs/pages/native-engine.md, "Session strings").
        {"0845-1345,1500-0500:23456", weekend, false, 6, {1, 6, 20, 25}, {5, 19, 24, 26}, {23, 75}},
        // One window from 17:00: Friday's last hour, then Sunday's evening.
        {"1700-1600:23456", one_window, false, 2, {1, 2}, {1, 3}, {7, 11}},
        {"1500-0500,0845-1345:23456", wednesday_off, false, 6, {1, 6, 20, 25}, {5, 19, 24, 26}, {23, 75}},
        {"1500-0500,0845-1345:2356", wednesday_off, false, 6, {1, 6, 20, 25}, {5, 19, 24, 26}, {23, 75}},
        {"1500-0500,0845-1345:2356", wednesday_off, true, 6, {1, 6, 20, 25}, {5, 19, 24}, {23, 75}},
    };
    for (const Row& row : rows) {
        for (const int way : {1, -1}) {
            const auto name = row.hours + (&row.inputs == &wednesday_off ? ", no Wednesday" : "")
                + (row.live ? ", stream" : ", batch") + (way > 0 ? ", long" : ", short");
            Program program;
            program.way = way;
            program.buy_at = row.buy_at;
            drive(name, program, settings(row.hours), row.inputs, row.live);
            same(name + ", bars that open a day", program.opening, row.opening);
            same(name + ", bars that close a day", program.closing, row.closing);
            same(name + ", paid", program.paid, row.paid);
        }
    }
}

// Friday's night and Monday by day are one day of the limits and of a daily
// series. With one fill a day the order of the twentieth bar does not trade,
// that of the next night does.
void the_date_of_that_night_is_mondays() {
    for (const char* hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"}) {
        for (const int way : {1, -1}) {
            const auto name = std::string(hours) + (way > 0 ? ", long" : ", short");
            auto spec = settings(hours);
            NativeRiskLimits limits;
            limits.max_fills_per_day = 1;
            spec.risk = limits;
            NativeTimeframeSubscription daily;
            daily.tf = "1D";
            spec.subscriptions.push_back(daily);
            Program program;
            program.way = way;
            program.once_a_day = true;
            drive(name, program, spec, a_night_between(friday, friday + 3 * day), false);
            same(name + ", one fill a day", program.paid, {23, 99});
            same(name + ", daily bars", program.series, {0, 19, 19, 20, 95, 95});
        }
    }
}

// A week and a month hold whole days, and each is handed out once, with its own
// last input (docs/pages/native-engine.md, "Every calendar series also closes each
// bucket once"). Friday's night or evening counts under Monday's date and begins a
// week, also where the text has the day part first. Two weeks from Monday, January
// 20, and the day behind them. expectation corrected: with the day part first a week
// ends with Friday's night and January with the 30th -> with the day parts of Friday
// and of the 31st, because of the sentence in the first table.
void weeks_and_months_hold_whole_days() {
    const std::int64_t monday = friday + 17 * day;
    std::vector<std::int64_t> day_first, evening_first;
    for (const int at : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14}) {
        const auto date = monday + at * day;
        add(day_first, date, 525, 825);
        add(day_first, date, 900, 1740);
        add(evening_first, date - (at % 7 ? 1 : 3) * day, 1140, 1380);
        add(evening_first, date, 540, 900);
    }
    struct Row {
        const char* hours;
        const std::vector<std::int64_t>& inputs;
        std::vector<double> weeks, months;
    };
    const Row rows[] = {
        {"0845-1345,1500-0500", day_first, {0, 323, 323, 324, 703, 703}, {0, 703, 703}},
        {"0845-1345,1500-0500:23456", day_first, {0, 323, 323, 324, 703, 703}, {0, 703, 703}},
        {"1900-2300,0900-1500", evening_first, {0, 199, 199, 200, 399, 399}, {0, 399, 399}},
    };
    for (const Row& row : rows) {
        for (const char* period : {"W", "M"}) {
            const auto name = std::string(row.hours) + ", series of " + period;
            auto spec = settings(row.hours);
            NativeTimeframeSubscription series;
            series.tf = period;
            spec.subscriptions.push_back(series);
            Program program;
            program.buy_at = 0;
            drive(name, program, spec, row.inputs, false);
            same(name, program.series, *period == 'W' ? row.weeks : row.months);
        }
    }
}

}  // namespace

int main() {
    a_program_goes_flat_with_the_day();
    the_date_of_that_night_is_mondays();
    weeks_and_months_hold_whole_days();
    if (!failures) std::printf("test_native_night_before_a_weekend: ok\n");
    return failures ? 1 : 0;
}
