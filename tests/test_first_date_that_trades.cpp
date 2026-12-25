#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Weeks and months open with the first date that trades. Their own first date can be one that
// the hours leave out: a month begins on a weekend, or a week on a Monday and the hours name
// Tuesday to Friday. On an intraday chart they close where the next one opens, on a longer one
// with their last session. docs/pages/public-contract.md: "Weeks and months start at the first
// session that trades, so a week can start on Tuesday after a Monday holiday." Every bar says
// the same, and timeframe.change() is true on the first one: also where the symbol's daily bars
// on file begin inside the month, live, and where the chart's own bars are stamped at midnight,
// before their hours, weeks on a Sunday and months on the 1st. Dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int opens = 570, closes = 960;  // 09:30 and 16:00, in minutes from midnight UTC

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2028, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }

// July 2028 and its quarter begin on a Saturday, October on a Sunday. The 3rd of July is a
// Monday, and since the year's first one, the 3rd of January, 13 times two weeks have gone.
constexpr Stamp july3 = on(7, 3);
constexpr const char* timeframes[]{"W", "2W", "M", "3M"};
constexpr std::size_t count = 4;

// From 0, a Monday, to 6, a Sunday.
constexpr Stamp weekday(Stamp date) { return ((date - july3) % 7 + 7) % 7; }

struct Hours {
    const char* text;
    int first;  // the first weekday that trades; the last one is Friday
};
bool trades(const Hours& hours, Stamp date) { return weekday(date) >= hours.first && weekday(date) < 5; }

// The first date of the period that holds `date`, and that of the next one.
std::array<Stamp, 2> period(std::size_t timeframe, Stamp date) {
    if (timeframe < 2) {
        const Stamp length = timeframe == 0 ? 7 : 14, first = date - (date - july3) % length;
        return {first, first + length};
    }
    const int month = static_cast<int>(native_calendar::native_civil_date(date).month);
    if (timeframe == 2) return {on(month, 1), on(month + 1, 1)};
    return {on(7, 1), on(10, 1)};
}

struct Times {
    Stamp open, close;
    bool changed;
};

// `date` is the first trading date of a bar, `before` that of the bar before it, or 0.
Times expected(const Hours& hours, std::size_t timeframe, Stamp date, Stamp before, bool longer) {
    auto [first, next] = period(timeframe, date);
    const bool changed = before && period(timeframe, before)[0] != first;
    while (!trades(hours, first)) ++first;
    if (longer) {
        for (--next; !trades(hours, next);) --next;
        return {at(first, opens), at(next, closes), changed};
    }
    while (!trades(hours, next)) ++next;
    return {at(first, opens), at(next, opens), changed};
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<std::array<Times, count>> reads;

    explicit Reader(const Hours& hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        std::array<Times, count> row{};
        for (std::size_t i = 0; i < count; ++i)
            row[i] = {pine_time(bar.timestamp, timeframes[i], "", "", session_timeframe(), zone, hours),
                      pine_time_close(bar.timestamp, timeframes[i], "", "", session_timeframe(), zone, hours),
                      tf_change(before_, bar.timestamp, timeframes[i], zone, hours)};
        before_ = bar.timestamp;
        reads.push_back(row);
    }

    Stamp before_ = na<Stamp>();
};

struct Chart {
    const char* name;
    Stamp from;  // the first date with a bar; the last one is the 11th of August
    enum Kind { Hourly, OnFile, Live, Days, Weeks, Months } kind;  // from Days on stamped at midnight
};

bool check(const Hours& hours, const Chart& chart) {
    const bool longer = chart.kind >= Chart::Days;
    const char* const frame = chart.kind == Chart::Days ? "D" : chart.kind == Chart::Weeks ? "W"
        : chart.kind == Chart::Months ? "M" : "60";
    std::vector<Bar> bars, days;
    std::vector<Stamp> dates;  // the first trading date of each bar
    std::size_t history = 0;   // the bars of the first date
    for (auto date = chart.from; date <= on(8, 11); ++date) {
        const bool begins = chart.kind == Chart::Weeks ? weekday(date) == 6
            : chart.kind == Chart::Months ? date == on(7, 1) || date == on(8, 1) : trades(hours, date);
        if (!begins) continue;
        auto first = date;
        while (!trades(hours, first)) ++first;
        const double price = 100 + static_cast<double>(days.size());
        days.push_back({price, price, price, price, 1, at(date, opens)});
        for (int time = longer ? 0 : opens; time < (longer ? 1 : closes); time += 60) {
            bars.push_back({price, price, price, price, 1, at(date, time)});
            dates.push_back(first);
        }
        if (!history) history = bars.size();
    }

    Reader reader(hours);
    bool ok = chart.kind != Chart::OnFile
        || reader.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    if (ok && chart.kind == Chart::Live) {
        ok = reader.stream_begin(bars.data(), static_cast<int>(history), frame, frame);
        for (auto i = history; ok && i < bars.size(); ++i) ok = reader.stream_push_bar(bars[i]);
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(bars.data(), static_cast<int>(bars.size()), frame, frame);
    }
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << hours.text << ", " << chart.name << ": expected " << bars.size()
                  << " bars without an error, got " << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto wanted = [&](std::size_t bar) {
            return expected(hours, i, dates[bar], bar ? dates[bar - 1] : 0, longer);
        };
        std::size_t wrong = 0, first = 0;
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            const auto want = wanted(bar);
            const auto& got = reader.reads[bar][i];
            if ((got.open != want.open || got.close != want.close || got.changed != want.changed) && !wrong++)
                first = bar;
        }
        if (!wrong) continue;
        ok = false;
        const auto want = wanted(first);
        const auto& got = reader.reads[first][i];
        std::cerr << "FAIL " << hours.text << ", " << chart.name << ", \"" << timeframes[i] << "\": " << wrong << " of "
                  << bars.size() << " bars, first the one of " << bars[first].timestamp << ": expected " << want.open
                  << " to " << want.close << ", change " << want.changed << ", got " << got.open << " to " << got.close
                  << ", change " << got.changed << '\n';
    }
    return ok;
}

// The daily bars of a market that opens at 18:00 are stamped at 17:00. The first one on file
// is that of Monday, the 3rd of July: the week, the month and the quarter open with its session.
// expectation corrected: 17:00 -> 18:00, because a stamp between two sessions stands for the one that
// opens next (docs/pages/mtf.md), and with these hours "the day and every bar count from 18:00, where
// trading starts" (CHANGELOG.md).
bool stamped_before_the_hours() {
    constexpr int evening = -360, stamp = -420;  // from midnight of the trading date
    constexpr Stamp opening = at(july3, evening);
    std::vector<Bar> bars, days;
    for (auto date = july3; date < july3 + 5; ++date) {
        days.push_back({100, 100, 100, 100, 1, at(date, stamp)});
        for (int time = evening; time < 1020; time += 60) bars.push_back({100, 100, 100, 100, 1, at(date, time)});
    }
    const Hours hours{"1800-1700", 0};
    Reader reader(hours);
    const bool taken = reader.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    if (taken) reader.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!taken || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED daily bars stamped before the hours: expected " << bars.size()
                  << " bars without an error, got " << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < count; ++i)
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            if (reader.reads[bar][i].open == opening) continue;
            std::cerr << "FAIL daily bars stamped before the hours, \"" << timeframes[i] << "\" on the bar of "
                      << bars[bar].timestamp << ": expected " << opening << ", got " << reader.reads[bar][i].open
                      << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = stamped_before_the_hours();
    for (const Hours& hours : {Hours{"0930-1600", 0}, Hours{"0930-1600:3456", 1}})
        for (const Chart& chart : {Chart{"hours alone", july3, Chart::Hourly},
                                   Chart{"daily bars on file from a Wednesday on", on(7, 5), Chart::OnFile},
                                   Chart{"live from the second day on", july3, Chart::Live},
                                   Chart{"daily bars stamped at midnight", july3, Chart::Days},
                                   Chart{"weekly bars dated on Sundays", july3 - 1, Chart::Weeks},
                                   Chart{"monthly bars dated on the 1st", on(7, 1), Chart::Months}})
            ok &= check(hours, chart);
    return ok ? 0 : 1;
}
