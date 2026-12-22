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

// Hours with an evening and a day, and a listed day whose last window ends
// earlier than usual. A request for hours ends its bar with that window's last
// input, whether the next input is known, as in a run over all bars, or not, as
// in a live run. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute;
constexpr char hours[] = "1500-0500,0845-1345";

// January 2001 in UTC: the 8th is a Monday.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Row {
    const char* own;                              // the hours of 11 January
    std::vector<std::pair<Stamp, Stamp>> pieces;  // first and last bar of each stretch
    Stamp last;                                   // the last bar of 11 January
};

// A requested bar that ended: with which input, its own time and its values.
using Ended = std::tuple<Stamp, Stamp, double, double, double, double, double>;

std::vector<Ended> ended_bars(const std::vector<Bar>& bars, const std::string& width, bool next_known) {
    TimeframeAggregator request(width, "15", "UTC", hours);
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

bool check(const Row& row, const std::string& width) {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = hours;
    symbol.session_corrections.emplace_back(20010111, row.own);
    const internal::TradingCalendarScope scope(nullptr, nullptr, &symbol);

    std::vector<Bar> bars;
    for (const auto& [first, last] : row.pieces)
        for (auto time = first; time <= last; time += step) {
            const double price = 100 + static_cast<double>(bars.size() % 7);
            bars.push_back({price, price + 2, price - 1, price + 1, 1, time});
        }
    const auto known = ended_bars(bars, width, true), unknown = ended_bars(bars, width, false);
    bool ok = true;
    for (const auto* ended : {&known, &unknown}) {
        const char* const name = ended == &known ? "known" : "unknown";
        if (std::none_of(ended->begin(), ended->end(),
                [&](const Ended& bar) { return std::get<0>(bar) == row.last; })) {
            std::cerr << "FAIL " << row.own << ", " << width << " minutes, next input " << name
                      << ": expected a bar that ends with the input at " << row.last << "; got none\n";
            ok = false;
        }
    }
    if (known == unknown) return ok;
    std::cerr << "FAIL " << row.own << ", " << width << " minutes: expected the same bars with and without the "
              << "next input; got " << known.size() << " and " << unknown.size() << '\n';
    return false;
}
} // namespace

int main() {
    const std::pair<Stamp, Stamp> evening_10{at(10, 1500), at(11, 445)}, morning_10{at(10, 845), at(10, 1330)},
        short_11{at(11, 845), at(11, 1145)}, evening_11{at(11, 1500), at(12, 445)}, morning_12{at(12, 845), at(12, 1330)};
    const Row rows[] = {
        {"1500-0500,0845-1200", {evening_10, short_11, evening_11, morning_12}, at(11, 1145)},
        {"0845-1200", {morning_10, short_11, evening_11, morning_12}, at(11, 1145)},
        {"1500-0230", {morning_10, {at(10, 1500), at(11, 215)}, evening_11, morning_12}, at(11, 215)},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (const char* width : {"60", "240"}) ok = check(row, width) && ok;
    return ok ? 0 : 1;
}
