#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A Saturday that the hours leave out can trade. Then "the date is a day like the others", and "its week and
// month hold its bars" (docs/pages/mtf.md). On a chart of days a week and a month end with their last trading
// day. So on the Saturday's own bar these end with it, and so do two weeks if it lies in the second one:
//
//   time_close("W")   time_close("2W")   time_close("M")
//
// Nobody tells the run of the Saturday, so on the bars before it they end on Friday. A step of a week ahead
// starts from that end: time("W", timeframe_bars_back = -1) on the Saturday's bar is the Monday behind it, and
// so it is with bars_back = 1 on Monday's bar. Live it is the same.
// The markets and their dates are made up.

namespace {
using namespace pineforge;
using Time = std::int64_t;

constexpr Time minute = 60'000;

// A date in days since 1970: the 5th of August 2030 is a Monday, the 33rd stands for the 2nd of September.
constexpr Time august(int number) { return native_calendar::native_civil_days(2030, 8, 1) + number - 1; }
constexpr Time first = august(5), last = august(44);
constexpr Time weekday(Time date) { return (date - first) % 7; }  // from Monday, 0
constexpr Time monday(Time date) { return date - weekday(date); }
// Three Saturdays trade: one in the second of two weeks, one in the first, and the last day of the month,
// which lies in a second week again.
constexpr bool trades(Time date) {
    return weekday(date) < 5 || date == august(17) || date == august(24) || date == august(31);
}

struct Market {
    const char* hours;
    int opens, closes;      // in minutes from the midnight with which the trading date begins
    int stops = 0, on = 0;  // a break
    Time opening(Time date) const { return (date * 1440 + opens) * minute; }
    Time closing(Time date) const { return (date * 1440 + closes) * minute; }
};
constexpr Market markets[]{
    {"0930-1600", 570, 960}, {"0900-1130,1230-1500", 540, 900, 690, 750}, {"1700-1600", -420, 960}};

enum Way { joined, own, live };
constexpr const char* ways[]{"days made of half hours", "daily bars", "live, days made of half hours"};

struct Look {
    Time week, weeks, month, next_week, next_week_from_before;
};

struct Reader final : source::PineStrategyHost {
    std::vector<Look> looks;

    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        const auto close = [&](const char* timeframe) {
            return pine_time_close(now, timeframe, "", "", session_timeframe(), syminfo_.timezone, syminfo_.session);
        };
        looks.push_back({close("W"), close("2W"), close("M"), pine_time_offset(now, 0, "W", "", "", -1, false),
                         pine_time_offset(now, 1, "W", "", "", -1, false)});
    }
};

bool check(const Market& market, bool named, Way way) {
    std::vector<Bar> rows;
    std::vector<Time> dates;  // of each chart bar
    std::size_t known = 0;    // the rows from which a live run begins, on a Thursday
    for (Time date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        if (date == august(15)) known = rows.size();
        const double price = 100 + static_cast<double>(dates.size());
        dates.push_back(date);
        if (way == own) {
            rows.push_back({price, price, price, price, 1, market.opening(date)});
            continue;
        }
        for (int at = market.opens; at < market.closes; at += 30)
            if (at < market.stops || at >= market.on)
                rows.push_back({price, price, price, price, 1, (date * 1440 + at) * minute});
    }

    const std::string hours = std::string(market.hours) + (named ? ":23456" : "");
    const char* const input = way == own ? "1D" : "30";
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(hours);
    reader.set_syminfo_type("futures");
    bool taken = true;
    if (way == live) {
        taken = reader.stream_begin(rows.data(), static_cast<int>(known), input, "1D");
        for (auto i = known; taken && i < rows.size(); ++i)
            taken = reader.stream_advance_time(rows[i].timestamp) && reader.stream_push_bar(rows[i]);
    } else {
        reader.run(rows.data(), static_cast<int>(rows.size()), input, "1D");
    }
    const auto& looks = reader.looks;
    const std::string name = hours + ", " + ways[way];
    // Live no row follows the last bar yet.
    if (!taken || !reader.last_error().empty() || looks.size() > dates.size()
        || looks.size() + (way == live ? 1 : 0) < dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " chart bars without an error, got "
                  << looks.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }

    // The last trading dates of the periods that hold `date`, as its own bar knows them.
    const auto week_end = [](Time date) { return weekday(date) == 5 ? date : monday(date) + 4; };
    // Two weeks are counted from the year's first Monday, the 7th of January: 31 weeks before the 12th of August.
    const auto weeks_end = [&](Time date) {
        const bool second = (monday(date) - august(12)) % 14 == 0;
        return second ? week_end(date) : monday(date) + 11;
    };
    // The last weekdays are the 30th of August, a Friday, and the 30th of September, a Monday.
    const auto month_end = [](Time date) {
        return date == august(31) ? date : date < august(31) ? august(30) : august(61);
    };
    bool ok = true;
    const auto compare = [&](const char* what, Time Look::*got, const auto& want) {
        std::size_t wrong = 0, at = 0;
        for (std::size_t i = 0; i < looks.size(); ++i)
            if (looks[i].*got != want(i) && !wrong++) at = i;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL " << name << ", " << what << " on " << wrong << " of " << looks.size()
                  << " chart bars, first bar " << at << ": expected " << want(at) << ", got " << looks[at].*got << '\n';
    };
    using Index = std::size_t;
    compare("time_close(\"W\")", &Look::week, [&](Index i) { return market.closing(week_end(dates[i])); });
    compare("time_close(\"2W\")", &Look::weeks, [&](Index i) { return market.closing(weeks_end(dates[i])); });
    compare("time_close(\"M\")", &Look::month, [&](Index i) { return market.closing(month_end(dates[i])); });
    compare("time(\"W\") one week ahead", &Look::next_week,
            [&](Index i) { return market.opening(monday(dates[i]) + 7); });
    compare("time(\"W\") one bar back and one week ahead", &Look::next_week_from_before,
            [&](Index i) { return i ? market.opening(monday(dates[i - 1]) + 7) : na<Time>(); });
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const bool named : {false, true})
            for (const Way way : {joined, own}) ok = check(market, named, way) && ok;
        // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
        ok = check(market, false, live) && ok;
    }
    return ok ? 0 : 1;
}
