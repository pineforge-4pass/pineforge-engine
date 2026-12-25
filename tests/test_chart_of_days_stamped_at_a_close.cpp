#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A chart of several days that a run joins from daily bars which are stamped at the end of their day, as at 16:00
// beside 0930-1600 and at 13:00 on a short day. Its bars don't depend on the day with which the data begin, nor
// on the one with which they end: a run over fewer days shows the same bars as one over more. Only one that
// opened before the data is no bar of the chart (docs/pages/streaming.md), nor is one that their end cuts short.
// One that opens with the first day of the data is, as with "each day stamped at its opening"
// (docs/pages/mtf.md). So it is where the run is told of the short day and of the day off behind it, by entries
// or by the list of all trading days, and then each bar holds as many days as its timeframe says. And so it is
// where the run is told nothing.
//
// TradingView has no such stamps. The dates are made up, and each day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* hours = "0930-1600";
constexpr int opening = 570, closing = 960, early = 780;  // these hours and the short day's end, in minutes

// Day 1 is Monday, 8 January 2029. The short day is Wednesday of the third week, and the Thursday behind it is off.
constexpr int short_day = 17, day_off = 18, last_day = 33;
constexpr Stamp midnight(int day) { return (native_calendar::native_civil_days(2029, 1, 7) + day) * 1440 * minute; }
constexpr bool trades(int day) { return (day - 1) % 7 < 5 && day != day_off; }
std::int32_t date_of(int day) {
    const auto civil = native_calendar::native_civil_date(midnight(day) / (1440 * minute));
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

enum class Told { nothing, by_entries, by_list };
constexpr const char* told_names[]{"nothing told", "told by entries", "told by the list of all days"};

struct Market {
    int days;  // of a chart's bar
    const char* type;
    Told told;
};

// A bar of the chart: its first and its last day, and how many it holds.
struct Held {
    int first, last, count;
    bool operator==(const Held& other) const {
        return first == other.first && last == other.last && count == other.count;
    }
};

struct Chart final : source::PineStrategyHost {
    std::vector<Held> bars;
    void on_source_bar(const Bar& bar) override {
        bars.push_back({static_cast<int>(bar.open), static_cast<int>(bar.close), static_cast<int>(bar.volume)});
    }
};

struct Shown {
    std::vector<Held> bars;
    std::string error;
};

// The run over the days from `from` to `until`.
Shown play(const Market& market, int from, int until) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> listed;
    for (int day = 1; day <= last_day; ++day) {
        if (!trades(day)) continue;
        const auto ends = midnight(day) + (day == short_day ? early : closing) * minute;
        listed.emplace_back(midnight(day) + opening * minute, ends);
        const double price = day;
        if (day >= from && day <= until) rows.push_back({price, price, price, price, 1, ends});
    }

    Chart chart;
    chart.set_syminfo_type(market.type);
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(hours);
    bool ready = true;
    if (market.told == Told::by_entries)
        ready = chart.add_session_correction(date_of(short_day), "0930-1300")
            && chart.add_session_holiday(date_of(day_off));
    if (market.told == Told::by_list) ready = chart.set_symbol_calendar(listed);
    if (!ready) return {{}, "the days were refused"};
    chart.run(rows.data(), static_cast<int>(rows.size()), "1D", std::to_string(market.days) + "D");
    return {chart.bars, chart.last_error()};
}

std::string words(const std::vector<Held>& bars) {
    std::string text;
    for (const Held& bar : bars)
        text += (text.empty() ? "" : ", ") + std::to_string(bar.first) + "-" + std::to_string(bar.last) + " ("
            + std::to_string(bar.count) + ")";
    return text.empty() ? "none" : text;
}

bool check(const Market& market) {
    const std::string name = "a chart of " + std::to_string(market.days) + "D for " + market.type + ", "
        + told_names[static_cast<int>(market.told)];
    // The bars over all days. A run that begins a day later has the same ones.
    Shown whole;
    int begins = 1;
    for (; begins <= market.days; ++begins) {
        whole = play(market, begins, last_day);
        if (whole.error.empty()) break;
    }
    if (!whole.error.empty() || whole.bars.size() < 4) {
        std::cerr << "NOT COMPARED [" << name << "]: no run over all days, error '" << whole.error << "'\n";
        return false;
    }

    bool ok = true;
    const auto fail = [&](int from, int until, const std::string& want, const Shown& got) {
        std::cerr << "FAIL [" << name << "] over the days " << from << " to " << until << ": expected " << want
                  << ", got the bars " << words(got.bars) << (got.error.empty() ? "" : ", and it stopped: ")
                  << got.error << '\n';
        ok = false;
    };
    if (market.told != Told::nothing)
        for (std::size_t i = 1; i + 1 < whole.bars.size(); ++i)
            if (whole.bars[i].count != market.days) {
                fail(begins, last_day, std::to_string(market.days) + " days in each bar", whole);
                break;
            }
    // Without a word about the days the hours tell those of forex and the bars those of a stock. So there a day
    // off ahead of the bars counts, and the short day behind which none comes ends as any other.
    const bool any_day = market.told != Told::nothing || market.type == std::string("forex");
    const auto compare = [&](int from, int until) {
        std::vector<Held> want;
        for (const Held& bar : whole.bars) {
            // One that the day off opens has begun before the data of the next day.
            const bool before = market.told == Told::nothing && any_day && from == day_off + 1 && bar.first == from
                && bar.count < market.days;
            if (bar.first >= from && bar.last <= until && !before) want.push_back(bar);
        }
        const auto got = play(market, from, until);
        if (!got.error.empty() || !(got.bars == want)) fail(from, until, "the bars " + words(want), got);
    };
    for (int day = begins; day < last_day - 7; ++day)
        if (trades(day) && (any_day || day <= short_day)) compare(day, last_day);
    for (const int until : {short_day - 1, short_day, day_off + 1, day_off + 4})
        if (any_day || until != short_day) compare(begins, until);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int days : {2, 3})
        for (const char* type : {"stock", "forex"})
            for (const Told told : {Told::nothing, Told::by_entries, Told::by_list}) ok &= check({days, type, told});
    return ok ? 0 : 1;
}
