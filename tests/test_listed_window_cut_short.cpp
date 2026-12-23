#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/timeframe.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A listed day whose trading stops earlier than usual: its day part, its evening, or
// the first of its two nights. A request for hours ends its bar with the last input
// before that stop, whether the next input is known, as in a run over all bars, or
// not, as in a live run. A pause that the date's own hours join by U and that is over
// before the bar ends doesn't end it. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;
constexpr char with_evening[] = "1500-0500,0845-1345", overnight[] = "1730-1600:23456";

// January 2001 in UTC: the 8th is a Monday.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Row {
    const char* hours;                            // the usual ones
    std::vector<int> off;                         // listed days off
    std::pair<int, const char*> own;              // a date with hours of its own
    std::vector<std::pair<Stamp, Stamp>> pieces;  // first and last bar of each stretch
    Stamp opens;                                  // where the bars of `last` are counted from
    Stamp last;                                   // the input with which a requested bar ends
};

// A requested bar that ended: with which input, its own time and its values.
using Ended = std::tuple<Stamp, Stamp, double, double, double, double, double>;

std::vector<Ended> ended_bars(const Row& row, const std::vector<Bar>& bars, int width, bool next_known) {
    TimeframeAggregator request(std::to_string(width), "15", "UTC", row.hours, native_calendar::as_written);
    std::vector<Ended> ended;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        std::optional<Stamp> next;
        if (next_known && i + 1 < bars.size()) next = bars[i + 1].timestamp;
        const auto result = request.feed(bars[i], next);
        if (!result.is_complete) continue;
        const auto& bar = result.bar;
        ended.emplace_back(bars[i].timestamp, bar.timestamp, bar.open, bar.high, bar.low, bar.close, bar.volume);
    }
    return ended;
}

bool check(const Row& row, int width) {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = row.hours;
    for (const int date : row.off) symbol.session_holidays.push_back(date);
    symbol.session_corrections.emplace_back(row.own.first, row.own.second);
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);

    std::vector<Bar> bars;
    for (const auto& [first, last] : row.pieces)
        for (auto time = first; time <= last; time += step) {
            const double price = 100 + static_cast<double>(bars.size() % 7);
            bars.push_back({price, price + 2, price - 1, price + 1, 1, time});
        }
    // The bar opens on the usual grid and holds every input up to the last one.
    const auto open = row.opens + (row.last - row.opens) / (width * minute) * (width * minute);
    const auto inputs = std::count_if(bars.begin(), bars.end(),
        [&](const Bar& bar) { return open <= bar.timestamp && bar.timestamp <= row.last; });
    const auto known = ended_bars(row, bars, width, true), unknown = ended_bars(row, bars, width, false);
    bool ok = true;
    for (const auto* ended : {&known, &unknown}) {
        const auto found = std::find_if(ended->begin(), ended->end(),
            [&](const Ended& bar) { return std::get<0>(bar) == row.last; });
        if (found != ended->end() && std::get<1>(*found) == open
            && std::get<6>(*found) == static_cast<double>(inputs)) continue;
        std::cerr << "FAIL " << row.own.second << ", " << width << " minutes, next input "
                  << (ended == &known ? "known" : "unknown") << ": expected a bar of " << open << " with " << inputs
                  << " inputs that ends with the one at " << row.last << "; got ";
        if (found == ended->end()) std::cerr << "none\n";
        else std::cerr << "one of " << std::get<1>(*found) << " with " << std::get<6>(*found) << '\n';
        ok = false;
    }
    if (known == unknown) return ok;
    std::cerr << "FAIL " << row.own.second << ", " << width << " minutes: expected the same bars with and without the "
              << "next input; got " << known.size() << " and " << unknown.size() << '\n';
    return false;
}
} // namespace

int main() {
    const std::pair<Stamp, Stamp> evening_10{at(10, 1500), at(11, 445)}, morning_10{at(10, 845), at(10, 1330)},
        short_11{at(11, 845), at(11, 1145)}, morning_11{at(11, 845), at(11, 1330)},
        evening_11{at(11, 1500), at(12, 445)}, morning_12{at(12, 845), at(12, 1330)};
    const Row rows[] = {
        {with_evening, {}, {20010111, "1500-0500,0845-1200"},
         {evening_10, short_11, evening_11, morning_12}, at(11, 845), at(11, 1145)},
        {with_evening, {}, {20010111, "0845-1200"},
         {morning_10, short_11, evening_11, morning_12}, at(11, 845), at(11, 1145)},
        {with_evening, {}, {20010111, "1500-0230"},
         {morning_10, {at(10, 1500), at(11, 215)}, evening_11, morning_12}, at(10, 1500), at(11, 215)},
        // The evening is cut short and the day part trades as usual.
        {with_evening, {}, {20010111, "1500-0230,0845-1345"},
         {morning_10, {at(10, 1500), at(11, 215)}, morning_11, evening_11, morning_12}, at(10, 1500), at(11, 215)},
        // The evening has a pause. Joined by U, the bar of 19:00 to 23:00 goes on behind it. A comma
        // ends that bar: "A comma starts a new count at its window's open" (docs/pages/magnifier.md).
        {with_evening, {}, {20010111, "1500-2000U2100-0500,0845-1345"},
         {morning_10, {at(10, 1500), at(10, 1945)}, {at(10, 2100), at(11, 445)}, morning_11, evening_11, morning_12},
         at(10, 1500), at(10, 2245)},
        {with_evening, {}, {20010111, "1500-2000,2100-0500,0845-1345"},
         {morning_10, {at(10, 1500), at(10, 1945)}, {at(10, 2100), at(11, 445)}, morning_11, evening_11, morning_12},
         at(10, 1500), at(10, 1945)},
        // Monday is off. Its night counts for Tuesday and is cut short at noon.
        {overnight, {20010108}, {20010109, "1730F2-1200F1,1730-1600"},
         {{at(4, 1730), at(5, 1545)}, {at(7, 1730), at(8, 1145)},
          {at(8, 1730), at(9, 1545)}, {at(9, 1730), at(10, 1545)}},
         at(7, 1730), at(8, 1145)},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (const int width : {60, 240}) ok = check(row, width) && ok;
    return ok ? 0 : 1;
}
