#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// A month opens with the first date that trades. The symbol's daily bars on file can begin
// inside the month: its opening is the same as without them. Dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 570, closes = 960;  // 09:30 and 16:00, in minutes from midnight UTC

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2028, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * 60'000; }

// July 2028 begins on a Saturday: Monday, the 3rd, is its first date that trades.
constexpr Stamp july3 = on(7, 3);

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Stamp> reads;

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
    }

private:
    void on_source_bar(const Bar& bar) override {
        reads.push_back(pine_time(bar.timestamp, "M", "", "", script_tf_, syminfo_.timezone, syminfo_.session));
    }
};

// Hourly bars and daily ones, both from Wednesday, the 5th of July, to Friday, the 11th of August.
bool check(const char* name, bool with_daily_bars) {
    std::vector<Bar> bars, days;
    std::vector<Stamp> expected;
    for (auto date = on(7, 5); date <= on(8, 11); ++date) {
        if ((date - july3) % 7 > 4) continue;
        const double price = 100 + static_cast<double>(days.size());
        days.push_back({price, price, price, price, 1, at(date, opens)});
        for (int time = opens; time < closes; time += 60) {
            bars.push_back({price, price, price, price, 1, at(date, time)});
            expected.push_back(at(date < on(8, 1) ? july3 : on(8, 1), opens));
        }
    }
    Reader reader;
    const bool taken = !with_daily_bars
        || reader.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    if (taken) reader.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!taken || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        if (reader.reads[bar] == expected[bar]) continue;
        std::cerr << "FAIL " << name << ", on the bar of " << bars[bar].timestamp << ": expected " << expected[bar]
                  << ", got " << reader.reads[bar] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    const bool alone = check("by the hours alone", false);
    return check("with daily bars that begin inside the month", true) && alone ? 0 : 1;
}
