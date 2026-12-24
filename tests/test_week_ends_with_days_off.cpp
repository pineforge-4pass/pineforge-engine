#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A week, a month or several days can end with days off that the run lists. Trading on one of them
// counts for the next trading date (docs/pages/timeframes.md, "Holidays and dates with hours of
// their own"), so the bar ends as the first of them opens, whether it trades or not. A program that
// trades at the bar's close finds that time in its trade, in a run over all bars and in a live one.
// The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;

// Midnight of a date in UTC, as a run lists it: 20010119 is the 19th of January 2001, a Friday.
constexpr Stamp midnight(int date) {
    return native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100) * day;
}
constexpr Stamp at(int date, int hhmm = 930) { return midnight(date) + (hhmm / 100 * 60 + hhmm % 100) * minute; }

struct Row {
    const char* name;
    const char *hours, *chart;
    int first, last;          // the weekdays between them trade, unless they are listed
    std::vector<int> off;     // the days off that the run lists
    std::vector<Stamp> ends;  // of the chart's bars
};

constexpr char by_day[] = "0930-1600", from_evening[] = "1800-1700";

// The 1st, 8th, 15th, 22nd and 29th of January 2001 are Mondays.
const std::vector<Row> rows{
    {"a week that ends with a day off", by_day, "W", 20010108, 20010126, {20010119},
     {at(20010115), at(20010119), at(20010129)}},
    {"a week that ends with two days off", by_day, "W", 20010108, 20010126, {20010118, 20010119},
     {at(20010115), at(20010118), at(20010129)}},
    // The evening before a day off is a part of it.
    {"a week that ends with the evening of a day off", from_evening, "W", 20010108, 20010126, {20010119},
     {at(20010114, 1800), at(20010118, 1800), at(20010128, 1800)}},
    {"a month that ends with a day off", by_day, "M", 20001201, 20010228, {20010131},
     {at(20010101), at(20010131), at(20010301)}},
    // Trading goes on behind this one.
    {"a week with a day off inside", by_day, "W", 20010108, 20010126, {20010117},
     {at(20010115), at(20010122), at(20010129)}},
    // Counted from 1 January: the 9th and 10th, the 11th and 12th, and so on.
    {"two days that end with a day off", by_day, "2D", 20010109, 20010118, {20010112},
     {at(20010111), at(20010112), at(20010117), at(20010119)}},
};

// How the bars come: all of them at once, or live behind the chart's first bar. Of trades there
// is one a day, and the time without them can make bars of its own.
enum class Way { AtOnce, Bars, Trades, TradesAndQuietBars };
constexpr const char* words[] = {"all bars at once", "live bars", "live trades", "live trades and quiet bars"};

// Buys one unit at the close of every bar of the chart.
class Program final : public NativeStrategyHost {
public:
    std::vector<Stamp> bought;

    Program(const Row& row, const std::string& input, Way way) {
        NativeRunSpec spec;
        spec.identity = {"week-ends-with-days-off", 1};
        spec.input_tf = input;
        spec.script_tf = row.chart;
        spec.tickerid = "TEST:WEEKEND";
        spec.timezone = "UTC";
        spec.session = row.hours;
        spec.session_holidays.assign(row.off.begin(), row.off.end());
        spec.initial_capital = 10000;
        spec.point_value = 1;
        spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        spec.fee_value = 0;
        spec.close_execution = NativeCloseExecution::AfterCalculation;
        spec.quiet_interval_bars = way == Way::TradesAndQuietBars;
        (void)configure_native(spec);
    }

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        (void)submit(native_order::Request{native_order::Transact{1.0}, "buy", ""});
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        bought.push_back(fill.effective_time_ms());
    }
};

// The opening of each day that trades.
std::vector<Stamp> days_of(const Row& row) {
    const bool evening = row.hours == from_evening;
    std::vector<Stamp> days;
    for (auto date = midnight(row.first); date <= midnight(row.last); date += day) {
        const auto weekday = (date / day + 3) % 7;  // 0 is Monday
        bool trades = weekday < 5;
        for (const int off : row.off) trades &= date != midnight(off);
        if (trades) days.push_back(evening ? date - 360 * minute : date + 570 * minute);
    }
    return days;
}

// Whether the program bought at the end of each bar, and nowhere else.
bool check(const Row& row, const std::string& input, Way way) {
    const auto days = days_of(row);
    const Stamp hours = (row.hours == from_evening ? 1380 : 390) * minute;
    // The input's bars: half hours, days, or the chart's own bars.
    std::vector<Bar> bars;
    std::size_t known = 0;
    for (std::size_t i = 0, chart = 0; i < days.size(); ++i) {
        const bool opens = i == 0 || days[i] >= row.ends[chart];
        if (opens && i) ++chart;
        for (Stamp time = days[i]; time < days[i] + hours; time += input == "30" ? 30 * minute : day)
            if (input != row.chart || opens) bars.push_back({100, 100, 100, 100, 1, time});
        if (chart == 0) known = bars.size();
    }
    Program run(row, input, way);
    bool taken = true;
    if (way == Way::AtOnce) {
        run.run(bars.data(), static_cast<int>(bars.size()));
    } else {
        taken = run.stream_begin(bars.data(), static_cast<int>(known), input, row.chart);
        for (auto i = known; way == Way::Bars && taken && i < bars.size(); ++i) taken = run.stream_push_bar(bars[i]);
        std::uint64_t number = 0;
        for (const auto open : days)  // a trade, and the time of the day's close
            if (way != Way::Bars && open >= row.ends[0])
                taken = taken && run.stream_push_tick({open + 60 * minute, ++number, 100, 1})
                    && run.stream_advance_time(open + hours);
        taken = taken && run.stream_end(false);
    }
    if (taken && run.last_error().empty() && run.bought == row.ends) return true;
    std::cerr << "FAIL " << row.name << " from \"" << input << "\", " << words[static_cast<int>(way)]
              << ": expected trades at";
    for (const auto end : row.ends) std::cerr << ' ' << end;
    std::cerr << ", got";
    for (const auto time : run.bought) std::cerr << ' ' << time;
    std::cerr << ", '" << run.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const std::string input : {"30", "1D", row.chart})
            for (const auto way : {Way::AtOnce, Way::Bars, Way::Trades, Way::TradesAndQuietBars})
                if (input != "2D") ok &= check(row, input, way);  // own bars of days stay with their dates
    return ok ? 0 : 1;
}
