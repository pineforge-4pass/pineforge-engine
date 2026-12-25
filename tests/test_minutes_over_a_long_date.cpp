#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Where the hours put the night of a Monday on Friday's evening, that Monday lasts longer than 24 hours. So does
// the date behind a day off that trades, since this trading counts for it. On a shorter chart time_close("1440")
// and time_close("420") are counted on from the opening of such a date: 24 or 7 hours each time, over the weekend
// and the day off, and only the date's own close cuts them. With bars_back the call speaks of an earlier chart bar
// and gives what that bar has read, or with 0 what the call alone gives.
//
// Recorded on TradingView on a chart of 15 minutes of an index future with a night and a day in one piece: 349 bars
// around three days off that trade. On a Friday's evening "1440" ends 24 hours behind the opening, on the day off
// 72 hours behind it, and "420" ends 70 hours behind it on an ordinary Monday's morning. What divides a day, such
// as "60" and "240", ends at the same times either way. The hours, the dates and the prices here are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr const char* hours = "1600F-0500U0900-1500:3456|1600F3-0500F2U0900-1500:2";

// An hour of a day from Monday, 3 March 2031 on.
constexpr Stamp at(int day, int at_hour) {
    return ((native_calendar::native_civil_days(2031, 3, 3) + day) * 24 + at_hour) * hour;
}

// The trading dates and the days on whose evenings they open. Monday, day 14, is off and trades for Tuesday, whose
// date opens with the night in front of it.
struct Date {
    int day, evening;
    std::vector<int> nights, mornings;  // the days on whose evenings it trades, and by day
};
const std::vector<Date> dates{{1, 0, {0}, {1}},    {2, 1, {1}, {2}},   {3, 2, {2}, {3}},
                              {4, 3, {3}, {4}},    {7, 4, {4}, {7}},   {8, 7, {7}, {8}},
                              {9, 8, {8}, {9}},    {10, 9, {9}, {10}}, {11, 10, {10}, {11}},
                              {15, 11, {11, 14}, {14, 15}},            {16, 15, {15}, {16}},
                              {17, 16, {16}, {17}}};
constexpr std::int32_t day_off = 20310317;
constexpr std::size_t live_from = 4;  // the date that begins a live run

struct Asked {
    const char* timeframe;
    int hours;
};
constexpr Asked asked[]{{"1440", 24}, {"420", 7}};

struct Call {
    const char* text;
    std::size_t back;  // the chart bars that it steps back
};
constexpr Call calls[]{{"", 0}, {", bars_back = 0", 0}, {", bars_back = 1", 1}};

struct Read {
    Stamp bar, closes[std::size(asked)][std::size(calls)];
};

struct Chart final : source::PineStrategyHost {
    std::vector<Read> reads;

private:
    void on_source_bar(const Bar& bar) override {
        Read read{bar.timestamp, {}};
        for (std::size_t i = 0; i < std::size(asked); ++i) {
            auto& closes = read.closes[i];
            closes[0] = pine_time_close(bar.timestamp, asked[i].timeframe, "", "", session_timeframe(),
                                        syminfo_.timezone, syminfo_.session);
            for (std::size_t call = 1; call < std::size(calls); ++call)
                closes[call] = pine_time_offset(bar.timestamp, static_cast<int>(calls[call].back),
                                                asked[i].timeframe, "", "", 0, true);
        }
        reads.push_back(read);
    }
};

// How the run hears of the day off: it is listed as one, alone or with hours of the date for which it trades, or
// the list of all trading days has it as a part of that date.
constexpr const char* ways[]{"the day off listed", "the day off and hours of the next date listed",
                             "all trading days listed"};
constexpr std::int32_t next_date = 20310318;
constexpr const char* its_hours = "1600F4-0500F3U0900F-1500FU1600F-0500U0900-1500";

bool check(std::size_t way, bool live) {
    std::vector<Bar> bars;
    std::vector<std::size_t> date_of;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::size_t known = 0;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        if (i == live_from) known = bars.size();
        std::vector<Stamp> times;
        for (const int day : dates[i].nights)
            for (int from = 16; from < 29; ++from) times.push_back(at(day, from));
        for (const int day : dates[i].mornings)
            for (int from = 9; from < 15; ++from) times.push_back(at(day, from));
        std::sort(times.begin(), times.end());
        for (const Stamp time : times) {
            const double price = 100 + static_cast<double>(bars.size() % 50);
            bars.push_back({price, price, price, price, 1, time});
            date_of.push_back(i);
        }
        list.emplace_back(at(dates[i].evening, 16), at(dates[i].day, 15));
    }

    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(hours);
    chart.set_syminfo_type("futures");
    bool ready = way == 2 ? chart.set_symbol_calendar(list)
        : chart.add_session_holiday(day_off) && (way == 0 || chart.add_session_correction(next_date, its_hours));
    if (live) {
        ready = ready && chart.stream_begin(bars.data(), static_cast<int>(known), "60", "60");
        for (auto i = known; ready && i < bars.size(); ++i) ready = chart.stream_push_bar(bars[i]);
        ready = ready && chart.stream_end(false);
    } else if (ready) {
        chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
        ready = !chart.last_run_status();
    }
    const auto name = std::string(ways[way]) + (live ? ", live" : "");
    if (!ready || !chart.last_error().empty() || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i)
        for (std::size_t call = 0; call < std::size(calls); ++call)
            for (std::size_t bar = calls[call].back; bar < bars.size(); ++bar) {
                const auto spoken_of = bar - calls[call].back;
                const auto& date = dates[date_of[spoken_of]];
                const Stamp opens = at(date.evening, 16), closes = at(date.day, 15), step = asked[i].hours * hour;
                const Stamp time = bars[spoken_of].timestamp;
                const Stamp want = std::min(closes, opens + ((time - opens) / step + 1) * step);
                const Stamp got = chart.reads[bar].closes[i][call];
                if (got == want) continue;
                std::cerr << "FAIL " << name << ", time_close(\"" << asked[i].timeframe << '"' << calls[call].text
                          << ") for the bar of hour " << (time - opens) / hour << " of the date of day "
                          << date.day << ": expected its hour " << (want - opens) / hour << ", got "
                          << (got - opens) / hour << '\n';
                ok = false;
                break;
            }
    return ok;
}

// A day on which the exchange's clock is set back has 25 hours and is no long date: "1440" ends with it. In New
// York that is Sunday, 2 November 2031. Its midnight is 04:00 UTC, and the next one 05:00 UTC.
bool a_day_of_25_hours() {
    constexpr Stamp midnight = (native_calendar::native_civil_days(2031, 11, 2) * 24 + 4) * hour;
    std::vector<Bar> bars;
    for (int at_hour = -24; at_hour < 49; ++at_hour) bars.push_back({100, 100, 100, 100, 1, midnight + at_hour * hour});
    Chart chart;
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session("24x7");
    chart.set_syminfo_type("crypto");
    chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED a day of 25 hours: got " << chart.reads.size() << " bars and '"
                  << chart.last_error() << "'\n";
        return false;
    }
    for (std::size_t bar = 24; bar < 49; ++bar) {
        const Stamp got = chart.reads[bar].closes[0][0];
        if (got == midnight + 25 * hour) continue;
        std::cerr << "FAIL a day of 25 hours, time_close(\"1440\") on its bar " << bar - 24
                  << ": expected its hour 25, got " << (got - midnight) / hour << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (std::size_t way = 0; way < std::size(ways); ++way)
        for (const bool live : {false, true}) ok &= check(way, live);
    ok &= a_day_of_25_hours();
    return ok ? 0 : 1;
}
