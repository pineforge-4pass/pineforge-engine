#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

// A run can name the days of its market in two ways: every trading day with its open and its
// close, or the usual hours with the days off and the days that have hours of their own. Where
// the input lacks bars, time of another bar reads the same days from both. The dates, hours and
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// Dates of July 2031 as day numbers, times in UTC. The 14th is a Monday.
constexpr Stamp on(int day) { return native_calendar::native_civil_days(2031, 7, day); }
constexpr Stamp at(int day, int hhmm) { return (on(day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute; }

// Bars without a gap, from the one that opens at `first` to the one that opens at `last`.
struct Stretch {
    Stamp first, last;
};

struct ShortDay {
    int day;
    const char* hours;
};

// Asked at the chart bar that opens at `bar`, as time(timeframe, bars_back = ...,
// timeframe_bars_back = ...).
struct Question {
    Stamp bar;
    int bars_back;
    const char* timeframe;
    int timeframe_bars_back;
    Stamp expected;
};

using TradingDays = std::vector<std::pair<Stamp, Stamp>>;

struct Market {
    const char* name;
    const char* hours;
    const char* chart;
    int step;  // from one bar to the next in minutes
    std::vector<Stretch> bars;
    std::vector<int> off;
    std::vector<ShortDay> short_days;
    TradingDays trading_days;  // the same days, listed one by one; empty where only the others are asked
    std::vector<Question> questions;
};

// Wednesday, the 16th, is off, and Thursday trades until 13:00 only. Friday and the next Monday
// are usual days. The list goes on behind the last bar.
const TradingDays listed_days{
    {at(14, 930), at(14, 1600)}, {at(15, 930), at(15, 1600)}, {at(17, 930), at(17, 1300)},
    {at(18, 930), at(18, 1600)}, {at(21, 930), at(21, 1600)}, {at(22, 930), at(22, 1600)},
    {at(23, 930), at(23, 1600)}};

// The input lacks Tuesday's last hour, Thursday's first ten minutes, Friday and Monday.
const std::vector<Stretch> bars_with_holes{
    {at(14, 930), at(14, 1555)}, {at(15, 930), at(15, 1500)}, {at(17, 940), at(17, 1255)},
    {at(22, 930), at(22, 1000)}};

const std::vector<Market> markets{
    {"five minutes", "0930-1600", "5", 5, bars_with_holes, {16}, {{17, "0930-1300"}}, listed_days,
     {
         {at(15, 1500), -1, "", 0, at(15, 1505)},
         // Tuesday has eleven more bars after this one, and Wednesday none.
         {at(15, 1500), -12, "", 0, at(17, 930)},
         {at(17, 1255), -1, "", 0, at(18, 930)},
         {at(17, 940), 0, "", 1, at(17, 935)},
         {at(22, 930), 0, "", 1, at(21, 1555)},
         // Three minutes before 09:30 the market is closed: the bar before it.
         {at(22, 930), 0, "1", 3, at(21, 1555)},
         {at(17, 1000), 0, "D", -1, at(18, 930)},
         {at(22, 930), 0, "D", 1, at(21, 930)},
         {at(17, 1000), 0, "W", -1, at(21, 930)},
     }},
    {"a day", "0930-1600", "1D", 1440,
     {{at(14, 930), at(15, 930)}, {at(17, 930), at(17, 930)}, {at(22, 930), at(22, 930)}},
     {16}, {{17, "0930-1300"}}, listed_days,
     {
         {at(15, 930), -1, "", 0, at(17, 930)},
         {at(17, 930), -1, "", 0, at(18, 930)},
         {at(22, 930), 0, "", 1, at(21, 930)},
     }},
    // Short days alone don't say which other days were off: the bars at hand answer.
    {"five minutes, short days alone", "0930-1600", "5", 5, bars_with_holes, {}, {{17, "0930-1300"}}, {},
     {
         {at(15, 1500), -1, "", 0, at(17, 940)},
         {at(17, 1255), -1, "", 0, at(22, 930)},
     }},
    // Both evenings beside the day off are closed as a whole. No bar is missing there.
    {"evenings beside a day off", "1900-0745,0830-1320", "5", 5,
     {{at(15, 830), at(15, 1315)}, {at(17, 830), at(17, 1315)}}, {16}, {}, {},
     {
         {at(15, 1315), -1, "", 0, at(17, 830)},
         {at(17, 830), 0, "", 1, at(15, 1315)},
     }},
    // Friday, the 18th, is off and trades until noon all the same. Its bars are taken as they come.
    {"trading on a day off", "1700-1600", "30", 30,
     {{at(17, 1700), at(18, 1130)}, {at(20, 1700), at(20, 1900)}}, {18}, {}, {},
     {
         {at(18, 1130), -1, "", 0, at(20, 1700)},
         {at(20, 1700), 0, "", 1, at(18, 1130)},
     }},
    // Thursday, the 17th, is off and trades all the same, in one bar with Friday. An hour before Monday's
    // bar, which opens on Friday, that one is still the last. Asked there and from the bar behind it.
    {"trading on a day off, in one daily bar with the next day", "1500-0500,0845-1345", "1D", 1440,
     {{at(14, 1500), at(16, 1500)}, {at(18, 1500), at(18, 1500)}, {at(21, 1500), at(21, 1500)}}, {17}, {}, {},
     {
         {at(18, 1500), 0, "", 1, at(16, 1500)},
         {at(18, 1500), 0, "60", 1, at(16, 1500)},
         {at(21, 1500), 1, "60", 1, at(16, 1500)},
     }},
    // Wednesday, the 16th, is off and trades its usual hours. The list of all days joins it with
    // Thursday as one long day, and between the two no bar opens.
    {"a day off joined with the next day", "0930-1600", "15", 15,
     {{at(16, 930), at(16, 1545)}, {at(17, 930), at(17, 1545)}, {at(18, 930), at(18, 945)}}, {16}, {},
     {{at(16, 930), at(17, 1600)}, {at(18, 930), at(18, 1600)}, {at(21, 930), at(21, 1600)}},
     {
         {at(16, 1545), -1, "", 0, at(17, 930)},
         {at(16, 1545), -2, "", 0, at(17, 945)},
         {at(16, 1545), 0, "60", -1, at(17, 930)},
         {at(16, 1545), 0, "60", -2, at(17, 1030)},
         {at(17, 930), 0, "60", 1, at(16, 1530)},
         {at(17, 1545), -1, "", 0, at(18, 930)},
     }},
    {"the same with a midday break", "0900-1130,1230-1500", "15", 15,
     {{at(16, 900), at(16, 1115)}, {at(16, 1230), at(16, 1445)}, {at(17, 900), at(17, 1115)},
      {at(17, 1230), at(17, 1445)}},
     {16}, {}, {{at(16, 900), at(17, 1500)}, {at(18, 900), at(18, 1500)}},
     {
         {at(16, 1115), -1, "", 0, at(16, 1230)},
         {at(16, 1445), -1, "", 0, at(17, 900)},
         {at(17, 1230), 0, "", 1, at(17, 1115)},
     }},
    // Saturday, the 19th, trades with Friday's evening ahead of it, and Monday opens on its own evening. The
    // hours name no days and leave the Saturday out by themselves.
    {"a Saturday behind its night", "1700-0100,0900-1500", "60", 60,
     {{at(17, 1700), at(18, 0)}, {at(18, 900), at(18, 1400)}, {at(18, 1700), at(19, 0)},
      {at(19, 900), at(19, 1400)}, {at(19, 1700), at(20, 0)}, {at(21, 900), at(21, 1400)}},
     {}, {{19, "1700-0100,0900-1500"}},
     {{at(17, 1700), at(18, 1500)}, {at(18, 1700), at(19, 1500)}, {at(19, 1700), at(21, 1500)},
      {at(21, 1700), at(22, 1500)}},
     {
         {at(19, 0), -1, "", 0, at(19, 900)},
         {at(18, 2300), -2, "", 0, at(19, 900)},
         {at(19, 1100), 0, "", 1, at(19, 1000)},
         {at(19, 1100), 0, "120", 1, at(19, 900)},
         {at(18, 2300), -2, "D", -2, at(21, 1700)},
     }},
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Stamp> answers;  // 0 where the bar did not come

    explicit Reader(const Market& market) : answers(market.questions.size()), market_(market) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < answers.size(); ++i) {
            const auto& asked = market_.questions[i];
            if (asked.bar != bar.timestamp) continue;
            answers[i] = pine_time_offset(bar.timestamp, asked.bars_back, asked.timeframe, "", "",
                                          asked.timeframe_bars_back, false);
        }
    }

    const Market& market_;
};

bool check(const Market& market, bool one_by_one) {
    std::vector<Bar> bars;
    for (const auto& stretch : market.bars)
        for (auto time = stretch.first; time <= stretch.last; time += market.step * minute) {
            const double price = 100 + static_cast<double>(bars.size() % 10);
            bars.push_back({price, price, price, price, 1, time});
        }

    Reader host(market);
    bool ok = true;
    if (one_by_one) {
        ok = host.set_symbol_calendar(market.trading_days);
    } else {
        for (const int day : market.off) ok = host.add_session_holiday(20310700 + day) && ok;
        for (const auto& day : market.short_days)
            ok = host.add_session_correction(20310700 + day.day, day.hours) && ok;
    }
    if (ok) host.run(bars.data(), static_cast<int>(bars.size()), market.chart, market.chart);

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << market.name
                         << (one_by_one ? " [all trading days]: " : " [days off and short days]: ");
    };
    if (!ok || host.last_run_status() || !host.last_error().empty()) {
        say("NOT COMPARED") << "expected a run without an error, got '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < host.answers.size(); ++i) {
        const auto& asked = market.questions[i];
        if (host.answers[i] == asked.expected) continue;
        say(host.answers[i] ? "FAIL" : "NOT COMPARED")
            << "at the bar of " << asked.bar << ", time(\"" << asked.timeframe << "\", bars_back = "
            << asked.bars_back << ", timeframe_bars_back = " << asked.timeframe_bars_back << ") expected "
            << asked.expected << ", got " << host.answers[i] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) {
        ok &= check(market, false);
        if (!market.trading_days.empty()) ok &= check(market, true);
    }
    return ok ? 0 : 1;
}
