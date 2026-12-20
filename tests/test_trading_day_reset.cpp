// Session-anchored values restart where the trading day changes. A made-up
// symbol calendar opens each trading day at 22:00 UTC on the evening before
// its date and closes it at 21:00 UTC on its date. The chart's session text
// gives no hours ("24x7" in UTC), so without the calendar every value restarts
// at midnight. Where a calendar day holds the bar, ta.vwap's default anchor,
// timeframe.change("D") and session.isfirstbar restart on the evening bar
// together with time_tradingday, and not at midnight. A bar no calendar day
// holds keeps the midnight boundary the session text gives it.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t day = 24 * hour;
// Day 0 of the made-up chart, in days since the epoch (a Monday).
constexpr std::int64_t day_zero = 20'458;

constexpr std::int64_t at(int d, int h) { return (day_zero + d) * day + h * hour; }

// Trading days 1 to 3: each opens at 22:00 on the day before and closes at
// 21:00 on its own date. No day is listed after the third.
std::vector<std::pair<std::int64_t, std::int64_t>> made_up_calendar() {
    std::vector<std::pair<std::int64_t, std::int64_t>> days;
    for (int k = 1; k <= 3; ++k) days.emplace_back(at(k - 1, 22), at(k, 21));
    return days;
}

struct Read {
    std::int64_t stamp, date;
    bool vwap_restarts, day_changes, first_bar;
};

// Reads each value as the generated code reads it: the default ta.vwap on the
// symbol's clock, timeframe.change("D"), session.isfirstbar and time_tradingday.
struct Chart final : source::PineStrategyHost {
    std::vector<Read> reads;
    ta::VWAP vwap;
    std::int64_t previous = 0;
    void on_source_bar(const Bar& bar) override {
        const double typical = (bar.high + bar.low + bar.close) / 3.0;
        const double value = vwap.compute(typical, bar.volume, bar.timestamp,
                                          syminfo_.timezone, syminfo_.session);
        reads.push_back({bar.timestamp, pine_time_tradingday_calendar(bar.timestamp),
                         value == typical,
                         tf_change(previous, bar.timestamp, "D", syminfo_.timezone,
                                   syminfo_.session),
                         session_isfirstbar_});
        previous = bar.timestamp;
    }
};

// Hourly bars from 22:00 on day 0 to 20:00 on day 4, none in the 21:00 hour.
// Each bar's typical price is above every earlier one, so the average equals
// the bar's own typical price exactly on the bar where it restarts.
bool check(bool with_calendar) {
    const char* label = with_calendar ? "with the calendar" : "without a calendar";
    const auto days = made_up_calendar();
    std::vector<Bar> bars;
    std::vector<std::int64_t> dates;
    for (std::int64_t t = at(0, 22); t <= at(4, 20); t += hour) {
        if ((t / hour) % 24 == 21) continue;
        const double price = 100.0 + static_cast<double>(bars.size());
        bars.push_back({price, price + 1.0, price - 1.0, price, 1.0, t});
        // Midnight of the bar's date, or of the listed day's date when a
        // listed day holds the bar.
        std::int64_t date = t / day * day;
        for (const auto& listed : days) {
            if (with_calendar && listed.first <= t && t < listed.second)
                date = (listed.second - 1) / day * day;
        }
        dates.push_back(date);
    }
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("24x7");
    if (with_calendar && !chart.set_symbol_calendar(days)) {
        std::fprintf(stderr, "NOT COMPARED %s: expected the calendar accepted, got rejected\n",
                     label);
        return false;
    }
    chart.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!chart.last_error().empty() || chart.reads.size() != bars.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu bars and no error, got %zu '%s'\n",
                     label, bars.size(), chart.reads.size(), chart.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& a = chart.reads[i];
        if (a.stamp != bars[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: bar %zu expected %lld got %lld\n", label, i,
                         (long long)bars[i].timestamp, (long long)a.stamp);
            return false;
        }
        // The first bar opens the run's first day; every later bar opens a
        // day exactly where its date differs from the bar before.
        const bool opens = i == 0 || dates[i] != dates[i - 1];
        const bool changes = i > 0 && opens;
        if (a.date != dates[i] || a.vwap_restarts != opens || a.day_changes != changes
            || a.first_bar != opens) {
            std::fprintf(stderr, "FAIL %s at %lld: trading day/vwap restarts/day changes/"
                         "first bar expected %lld/%d/%d/%d got %lld/%d/%d/%d\n", label,
                         (long long)a.stamp, (long long)dates[i], opens, changes, opens,
                         (long long)a.date, a.vwap_restarts, a.day_changes, a.first_bar);
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    // Listed days restart every value on the evening bar; the bars after the
    // last listed day restart at midnight.
    const bool listed = check(true);
    // No calendar: every value keeps the midnight boundary.
    const bool plain = check(false);
    return listed && plain ? 0 : 1;
}
