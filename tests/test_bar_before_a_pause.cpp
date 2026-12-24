#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

// Where U joins a night and a day, the hours of a trading date can go back over a
// holiday that trades. A bar in front of a pause of that long day keeps its full
// length. Only the end of the trading day cuts one, here after a single minute.
// Recorded on TradingView. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// In January 2030, in UTC. Monday the 7th is the holiday.
constexpr Stamp at(int day, int hhmm) {
    return (native_calendar::native_civil_days(2030, 1, day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<std::pair<Stamp, Stamp>> ends;  // of every bar: its opening and time_close

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1830F-0316U1015-1431:23456");
    }

private:
    void on_source_bar(const Bar& bar) override { ends.emplace_back(bar.timestamp, time_close()); }
};

// The run gets the long day as Tuesday's own hours, or in the list of all trading days.
bool check(bool all_days) {
    const std::vector<std::pair<Stamp, Stamp>> trading{
        {at(4, 1015), at(4, 1431)}, {at(4, 1830), at(5, 316)}, {at(7, 1015), at(7, 1431)},
        {at(7, 1830), at(8, 316)}, {at(8, 1015), at(8, 1431)}, {at(8, 1830), at(9, 316)}};
    const std::vector<std::pair<Stamp, Stamp>> days{
        {at(3, 1830), at(4, 1431)}, {at(4, 1830), at(8, 1431)}, {at(8, 1830), at(9, 1431)}};
    std::vector<Bar> bars;
    for (const auto& piece : trading)
        for (auto time = piece.first; time < piece.second; time += 15 * minute)
            bars.push_back({100, 100, 100, 100, 1, time});

    Reader host;
    const bool listed = all_days ? host.set_symbol_calendar(days)
        : host.add_session_holiday(20300107)
            && host.add_session_correction(20300108, "1830F4-0316F3U1015F-1431FU1830F-0316U1015-1431");
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");

    const char* lists = all_days ? "all trading days" : "a holiday and hours of the next date";
    if (!listed || host.last_run_status() || !host.last_error().empty() || host.ends.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << lists << "]: expected " << bars.size() << " bars without an error, got "
                  << host.ends.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto& bar : host.ends) {
        const bool ends_day = bar.first == at(4, 1430) || bar.first == at(8, 1430);
        const auto want = bar.first + (ends_day ? 1 : 15) * minute;
        if (bar.second == want) continue;
        std::cerr << "FAIL [" << lists << "]: the bar of " << bar.first << " expected the end " << want << ", got "
                  << bar.second << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = check(false);
    ok &= check(true);
    return ok ? 0 : 1;
}
