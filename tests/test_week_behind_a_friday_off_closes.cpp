#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// `time_close` is "the end of the bar's last trading" (docs/pages/mtf.md), and a week on a chart of weeks closes with
// its last day. A file can stamp a week ahead of its first session, on the Saturday: so it does in New York's summer if
// it cuts its days at 22:00 by UTC. The run is told that a Friday is off. The week with that Friday closes on Thursday.
// The one behind it has its stamp behind that close and in front of its own Monday, and it closes with its own Friday,
// as every other week does.
//
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2026, month, day); }
constexpr Stamp first_monday = on(4, 13), friday_off = on(5, 15);
constexpr int weeks = 10;

// 17:00 by the exchange's clock on this date, all of them in summer.
constexpr Stamp at_five(Stamp date) { return (date * 24 + 21) * hour; }

struct Script final : source::PineStrategyHost {
    std::vector<Stamp> closes;  // by the chart bar

    Script() {
        set_syminfo_type("forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700");
    }

private:
    void on_source_bar(const Bar&) override { closes.push_back(time_close()); }
};
}  // namespace

int main() {
    std::vector<Bar> rows;
    for (int week = 0; week < weeks; ++week) {
        const Stamp saturday = first_monday + 7 * week - 2;
        const double price = 100 + week;
        rows.push_back({price, price + 2, price - 1, price + 1, 5, (saturday * 24 + 22) * hour});
    }
    Script script;
    const bool told = script.add_session_holiday(20260515);
    script.run(rows.data(), weeks, "1W", "1W");
    if (!told || !script.last_error().empty() || script.closes.size() != rows.size()) {
        std::cerr << "NOT COMPARED: expected " << rows.size() << " chart bars and no error, got "
                  << script.closes.size() << " and '" << script.last_error() << "'\n";
        return 1;
    }
    bool ok = true;
    for (int week = 0; week < weeks; ++week) {
        const Stamp friday = first_monday + 7 * week + 4;
        const Stamp want = at_five(friday == friday_off ? friday - 1 : friday);
        const Stamp got = script.closes[static_cast<std::size_t>(week)];
        if (got == want) continue;
        ok = false;
        std::cerr << "FAIL time_close of week " << week + 1 << ": expected " << want << ", got " << got << ", "
                  << (got - rows[static_cast<std::size_t>(week)].timestamp) / hour << " hours behind its stamp\n";
    }
    return ok ? 0 : 1;
}
