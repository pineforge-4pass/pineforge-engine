// Session-anchored values restart where the trading day changes. A made-up
// symbol calendar opens each trading day at 22:00 UTC on the evening before
// its date and closes it at 21:00 UTC on its date. The chart's session text
// gives no hours ("24x7" in UTC), so without the calendar every value restarts
// at midnight. Where a calendar day holds the bar, ta.vwap's default anchor,
// timeframe.change("D") and session.isfirstbar restart on the evening bar
// together with time_tradingday, and not at midnight. A bar no calendar day
// holds keeps the midnight boundary the session text gives it. Where the text
// gives hours, a bar that a shorter calendar day leaves out is in no day:
// timeframe.change("D") waits for the listed opening, and behind an early close
// time_tradingday is na and the next day begins without a change. ta.vwap
// restarts with the first bar of each date.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Days = std::vector<std::pair<std::int64_t, std::int64_t>>;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t day = 24 * hour;
// Day 0 of the made-up chart, in days since the epoch (a Monday).
constexpr std::int64_t day_zero = 20'458;

constexpr std::int64_t at(int d, int h) { return (day_zero + d) * day + h * hour; }

// Trading days 1 to 3: each opens at 22:00 on the day before and closes at
// 21:00 on its own date. No day is listed after the third.
Days made_up_calendar() {
    Days days;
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
std::vector<std::int64_t> round_the_clock() {
    std::vector<std::int64_t> stamps;
    for (std::int64_t t = at(0, 22); t <= at(4, 20); t += hour)
        if ((t / hour) % 24 != 21) stamps.push_back(t);
    return stamps;
}

// Hourly bars from 09:30 to 16:00 on days 1 to 4.
std::vector<std::int64_t> stock_hours() {
    std::vector<std::int64_t> stamps;
    for (int d = 1; d <= 4; ++d)
        for (int h = 9; h <= 15; ++h) stamps.push_back(at(d, h) + hour / 2);
    return stamps;
}

// Each bar's typical price is above every earlier one, so the average equals
// the bar's own typical price exactly on the bar where it restarts. `others`
// are the bars whose values do not all follow their date.
bool check(const char* label, const char* hours, const Days& days,
           const std::vector<std::int64_t>& stamps, bool first_bars, const std::vector<Read>& others = {}) {
    std::vector<Bar> bars;
    std::vector<std::int64_t> dates;
    for (const std::int64_t t : stamps) {
        const double price = 100.0 + static_cast<double>(bars.size());
        bars.push_back({price, price + 1.0, price - 1.0, price, 1.0, t});
        // Midnight of the bar's date, or of the listed day's date when a
        // listed day holds the bar.
        std::int64_t date = t / day * day;
        for (const auto& listed : days) {
            if (listed.first <= t && t < listed.second)
                date = (listed.second - 1) / day * day;
        }
        dates.push_back(date);
    }
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session(hours);
    if (!days.empty() && !chart.set_symbol_calendar(days)) {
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
        Read want{a.stamp, dates[i], opens, i > 0 && opens, opens};
        for (const auto& other : others)
            if (other.stamp == a.stamp) want = other;
        if (a.date != want.date || a.vwap_restarts != want.vwap_restarts || a.day_changes != want.day_changes
            || (first_bars && a.first_bar != want.first_bar)) {
            std::fprintf(stderr, "FAIL %s at %lld: trading day/vwap restarts/day changes/"
                         "first bar expected %lld/%d/%d/%d got %lld/%d/%d/%d\n", label,
                         (long long)a.stamp, (long long)want.date, want.vwap_restarts, want.day_changes,
                         want.first_bar, (long long)a.date, a.vwap_restarts, a.day_changes, a.first_bar);
            return false;
        }
    }
    return true;
}

// A daily chart in New York whose bars are stamped at midnight there (5:00 UTC) or in UTC. The
// days go from 9:30 to 16:00. Day 2 is a day off that traded: it counts for day 3, and one bar
// holds both. The stamp of that bar lies inside the listed day, each other one beside its day.
// Every bar behind the first changes the day.
bool check_daily_bars(int stamped) {
    const auto opens = [](int d) { return at(d, 14) + hour / 2; };
    const Days days{{opens(1), at(1, 21)}, {opens(2), at(3, 21)}, {opens(4), at(4, 21)}};
    std::vector<Bar> bars;
    for (const int d : {1, 3, 4}) bars.push_back({100.0, 100.0, 100.0, 100.0, 1.0, at(d, stamped)});
    Chart chart;
    chart.set_syminfo_timezone("America/New_York");
    chart.set_syminfo_session("0930-1600:23456");
    const bool told = chart.set_symbol_calendar(days);
    chart.run(bars.data(), static_cast<int>(bars.size()), "1D", "1D");
    std::string changes;
    for (const auto& read : chart.reads) changes += read.day_changes ? '1' : '0';
    if (told && chart.last_error().empty() && changes == "011") return true;
    std::fprintf(stderr, "FAIL daily bars stamped at %d:00 UTC: day changes expected 011 got %s '%s'\n",
                 stamped, changes.c_str(), chart.last_error().c_str());
    return false;
}
}  // namespace

int main() {
    // Listed days restart every value on the evening bar; the bars after the
    // last listed day restart at midnight.
    const bool listed = check("with the calendar", "24x7", made_up_calendar(), round_the_clock(), true);
    // No calendar: every value keeps the midnight boundary.
    const bool plain = check("without a calendar", "24x7", {}, round_the_clock(), true);
    // The second day opens an hour later than usual and closes two and a half
    // hours earlier. Its session begins with the listed opening, its date does not.
    const Days shorter{{at(1, 9) + hour / 2, at(1, 16)}, {at(2, 10) + hour / 2, at(2, 13) + hour / 2},
                       {at(3, 9) + hour / 2, at(3, 16)}};
    // expectation corrected: the second day changed the day at 09:30 -> at 10:30, because a bar
    // beside the listed hours is in no day (docs/pages/mtf.md: a bar outside the hours has no
    // time("D"), and the first bar inside them begins the day). The date from 13:30 on -> na, and
    // a change at 09:30 of the third day -> none, because TradingView shows it so behind the early
    // closes of five days of two American shares, on 15-minute charts.
    const auto half = hour / 2, none = na<std::int64_t>();
    const std::vector<Read> beside{
        {at(2, 9) + half, at(2, 0), true, false, false}, {at(2, 10) + half, at(2, 0), false, true, true},
        {at(2, 13) + half, none, false, false, false}, {at(2, 14) + half, none, false, false, false},
        {at(2, 15) + half, none, false, false, false}, {at(3, 9) + half, at(3, 0), true, false, true}};
    const bool left_out = check("with bars beside a listed day", "0930-1600", shorter, stock_hours(), false, beside);
    const bool at_midnight = check_daily_bars(5), at_midnight_utc = check_daily_bars(0);
    return listed && plain && left_out && at_midnight && at_midnight_utc ? 0 : 1;
}
