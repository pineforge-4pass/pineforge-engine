#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A Saturday that the hours leave out can trade. Then "its week and month hold its bars" (docs/pages/mtf.md).
// So on a chart of days a step ahead from its own bar goes to the week or the month right behind it, as it
// does from Friday's bar, and with bars_back = 1 from Monday's bar:
//
//   time("W", "", 0, -1)   time("2W", "", 0, -1)   time("M", "", 0, -1)
//
// time_close("W", "", 0, 0) on that bar and time_close("W", "", 0, 1) in the week behind it lie in the
// Saturday's week, not in the next one. Nobody tells the run of the Saturday, and the recordings don't say
// whether that week closes on Friday or with the Saturday, so either is taken. The chart's days are made of
// half hours or come as days, stamped at the opening or at midnight. Live it is the same.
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
};
constexpr Market markets[]{
    {"0930-1600", 570, 960}, {"0900-1130,1230-1500", 540, 900, 690, 750}, {"1700-1600", -420, 960}};

enum Way { joined, own, midnight, live };
constexpr const char* ways[]{"days made of half hours", "daily bars", "daily bars stamped at midnight",
                             "live, days made of half hours"};

struct Look {
    Time week, week_from_before, weeks, month, close, close_before;
};

struct Reader final : source::PineStrategyHost {
    std::vector<Look> looks;

    void on_source_bar(const Bar& bar) override {
        const auto ahead = [&](const char* timeframe, int bars_back) {
            return pine_time_offset(bar.timestamp, bars_back, timeframe, "", "", -1, false);
        };
        const auto close = [&](int weeks_back) {
            return pine_time_offset(bar.timestamp, 0, "W", "", "", weeks_back, true);
        };
        looks.push_back({ahead("W", 0), ahead("W", 1), ahead("2W", 0), ahead("M", 0), close(0), close(1)});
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
        if (way == own || way == midnight) {
            rows.push_back({price, price, price, price, 1, way == own ? market.opening(date) : date * 1440 * minute});
            continue;
        }
        for (int at = market.opens; at < market.closes; at += 30)
            if (at < market.stops || at >= market.on)
                rows.push_back({price, price, price, price, 1, (date * 1440 + at) * minute});
    }

    const std::string hours = std::string(market.hours) + (named ? ":23456" : "");
    const char* const input = way == own || way == midnight ? "1D" : "30";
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

    bool ok = true;
    const auto compare = [&](const char* what, Time Look::*got, const auto& from, const auto& until) {
        std::size_t wrong = 0, at = 0;
        for (std::size_t i = 0; i < looks.size(); ++i)
            if ((looks[i].*got < from(i) || looks[i].*got > until(i)) && !wrong++) at = i;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL " << name << ", " << what << " on " << wrong << " of " << looks.size()
                  << " chart bars, first bar " << at << ": expected " << from(at) << " to " << until(at) << ", got "
                  << looks[at].*got << '\n';
    };
    using Index = std::size_t;
    const auto week = [&](Index i) { return market.opening(monday(dates[i])); };
    const auto next = [&](Index i) { return market.opening(monday(dates[i]) + 7); };
    const auto next_from_before = [&](Index i) { return i ? next(i - 1) : na<Time>(); };
    // Two weeks are counted from the year's first Monday, the 7th of January: 30 weeks before the 5th of August.
    const auto next_two = [&](Index i) {
        return market.opening(monday(dates[i]) - (monday(dates[i]) - first) % 14 + 14);
    };
    // The first weekdays are the 2nd of September, a Monday, and the 1st of October, a Tuesday.
    const auto next_month = [&](Index i) { return market.opening(dates[i] <= august(31) ? august(33) : august(62)); };
    // Ahead of the data the week before is that of the hours.
    const auto week_before = [&](Index i) {
        return monday(dates[i]) == first ? na<Time>() : market.opening(monday(dates[i]) - 7);
    };
    compare("one week ahead", &Look::week, next, next);
    compare("one bar back and one week ahead", &Look::week_from_before, next_from_before, next_from_before);
    compare("two weeks ahead", &Look::weeks, next_two, next_two);
    compare("one month ahead", &Look::month, next_month, next_month);
    compare("the close of this week", &Look::close, week, next);
    compare("the close of the week before", &Look::close_before, week_before, week);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const bool named : {false, true})
            for (const Way way : {joined, own, midnight}) ok = check(market, named, way) && ok;
        // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
        ok = check(market, false, live) && ok;
    }
    return ok ? 0 : 1;
}
