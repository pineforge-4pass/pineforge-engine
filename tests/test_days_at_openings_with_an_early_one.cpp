#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A day can open early, at the very time at which the day before it closes. In a file that stamps each day at its
// opening that one bar has the stamp of a close. The others stand where a day opens and none closes, so the file stays
// one of openings. "On a chart that is run from daily bars, or that the run joins from them, their stamps never change
// which dates stand together in a bar" (docs/pages/mtf.md), and a chart of several days "that the run joins from daily
// ones opens each day where the list does" (docs/pages/timeframes.md). So each bar of such a chart opens with its first
// date, and it holds as many dates as its timeframe says. A file of weeks stays what it is, too, and so does one of
// closes with a day that closes late, where the next one opens. The dates and the prices are made up: the k-th day on
// file trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp new_year = on(1, 1), last_date = on(2, 28);                     // a Wednesday and a Friday
// A Thursday, the last one of its two and of its three days, and a Monday.
constexpr Stamp odd_day = on(1, 16), odd_week = on(1, 13);

// The trading date in front of this one, and the one behind it.
constexpr Stamp before(Stamp date) { return date - (weekday(date) == 0 ? 3 : 1); }
constexpr Stamp behind(Stamp date) { return date + (weekday(date) == 4 ? 3 : 1); }

struct Market {
    const char* hours;
    int evening, closes;  // in minutes of a date

    // A day opens on the evening of the trading date before.
    Stamp opening(Stamp date) const { return (before(date) * 1440 + evening) * 60'000; }
    Stamp close(Stamp date) const { return (date * 1440 + closes) * 60'000; }
};
constexpr Market markets[]{{"1700-0100,0900-1500:23456", 1020, 900}, {"1500-0500,0845-1345", 900, 825}};

struct Chart final : source::PineStrategyHost {
    std::vector<Bar> bars;

    explicit Chart(const char* hours) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }

private:
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

// A chart of `count` days each, which count from the year's first trading date.
bool holds_its_dates(const Market& market, int count) {
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<Bar> rows, wanted;
    int held = 0;
    for (Stamp date = new_year; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        const Stamp opens = date == odd_day ? market.close(before(date)) : market.opening(date);
        list.emplace_back(opens, market.close(date));
        const auto number = static_cast<double>(list.size());
        rows.push_back({number, number, number, number, 1, opens});
        if (held++ % count == 0) wanted.push_back(rows.back());
        wanted.back().close = number;
    }
    if (held % count != 0) wanted.pop_back();  // the data end inside it

    Chart chart(market.hours);
    const auto timeframe = std::to_string(count) + 'D';
    const auto name = std::string("[") + market.hours + ", a chart of " + timeframe + "] ";
    if (chart.set_symbol_calendar(list)) chart.run(rows.data(), static_cast<int>(rows.size()), "1D", timeframe);
    if (!chart.last_error().empty() || chart.bars.size() < wanted.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << wanted.size() << " whole bars, got "
                  << chart.bars.size() << ", '" << chart.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const Bar &want = wanted[i], &got = chart.bars[i];
        if (got.timestamp == want.timestamp && got.open == want.open && got.close == want.close) continue;
        std::cerr << "FAIL " << name << "bar " << i + 1 << ": expected the days " << want.open << " to " << want.close
                  << " from " << want.timestamp << " on, got " << got.open << " to " << got.close << " from "
                  << got.timestamp << " on\n";
        return false;
    }
    return true;
}

// Asks a file of which one bar has a stamp of the other kind.
bool keeps_its_kind(const Market& market, bool weeks, bool openings) {
    std::vector<Bar> bars;
    for (Stamp date = on(1, 6); date <= last_date; ++date) {
        if (weekday(date) > 4 || (weeks && weekday(date) != (openings ? 0 : 4))) continue;
        const bool odd = weeks ? date - weekday(date) == odd_week : date == odd_day;
        const Stamp opens = odd ? market.close(before(date)) : market.opening(date);
        const Stamp closes = odd ? market.opening(behind(date)) : market.close(date);
        bars.push_back({1, 1, 1, 1, 1, openings ? opens : closes});
    }
    const auto unit = weeks ? CalendarPeriod::WEEK : CalendarPeriod::DAY;
    const auto kind = internal::row_stamps(bars.data(), bars.size(), unit, "UTC", market.hours);
    if (kind == (openings ? internal::RowStamps::plain : internal::RowStamps::own_close)) return true;
    std::cerr << "FAIL [" << market.hours << "] expected a file of " << (weeks ? "weeks" : "days") << " at their "
              << (openings ? "openings" : "closes") << " to stay one\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const int count : {2, 3}) ok &= holds_its_dates(market, count);
        for (const bool weeks : {false, true})
            for (const bool openings : {false, true}) ok &= keeps_its_kind(market, weeks, openings);
    }
    return ok ? 0 : 1;
}
