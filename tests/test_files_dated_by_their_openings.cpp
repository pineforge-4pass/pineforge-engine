#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// The exchange's daily, weekly and monthly file can date each bar by its opening, the time cut off. With a night in the
// hours that is the evening on which its first day opens, and the prices of the chart's rows tell the run so. From a
// change of the hours on, each day opens in the morning, and its bar has its own date. A request shows a day, a week or
// a month "with the chart bar that ends it" (docs/pages/timeframes.md), on either side of the change. With `lookahead`
// it is the one that holds the chart bar.
//
// The evening in front of days off opens the day behind them. A month begins there, too, though its bar has a date of
// the month before. The run is told these days off, but nobody tells it when the day behind them opens.
//
// The hours, the dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr int behind_utc = 6;  // the clock of the exchange, in hours
constexpr const char* hours = "1700F-2300F,0800-1600:3456|1700F3-2300F3,0800-1600:2#20300211/0800-1600:23456";
constexpr Stamp first_day = native_calendar::native_civil_days(2030, 1, 1);
constexpr Stamp changes_on = native_calendar::native_civil_days(2030, 2, 11);  // a Monday
constexpr Stamp last_day = native_calendar::native_civil_days(2030, 4, 12);
constexpr int days_off[]{20300131, 20300201};  // a Thursday and a Friday
constexpr const char* units[]{"1D", "1W", "1M"};
constexpr std::size_t requests = 2 * std::size(units);  // each without lookahead and with it

Stamp at(Stamp date, int hour_of_day) { return date * whole_day + (behind_utc + hour_of_day) * hour; }

// A day, or the days of a week or of a month.
struct Period {
    Stamp date, opens_on;     // its first day, and the date on which that one opens
    std::size_t first, last;  // its rows
};

struct Market {
    std::vector<Bar> rows;
    std::vector<Period> periods[std::size(units)];
};

Stamp named_by(Stamp date, std::size_t unit) {
    if (unit == 0) return date;
    return unit == 1 ? date - (date + 3) % 7 : date - native_calendar::native_civil_date(date).day + 1;
}

bool trades_on(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    const auto told = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
    return (date + 3) % 7 < 5 && std::find(std::begin(days_off), std::end(days_off), told) == std::end(days_off);
}

Market market() {
    Market made;
    const auto trade = [&made](Stamp date, int from, int to) {
        for (int clock = from; clock < to; ++clock) {
            const auto price = static_cast<double>(made.rows.size() + 1);
            made.rows.push_back({price, price + 0.5, price, price + 0.5, 1, at(date, clock)});
        }
    };
    Stamp evening = first_day - 1;  // of the day in front
    for (Stamp date = first_day; date <= last_day; ++date) {
        if (!trades_on(date)) continue;
        const bool night = date < changes_on;
        const auto first = made.rows.size();
        if (night) trade(evening, 17, 23);
        trade(date, 8, 16);
        for (std::size_t unit = 0; unit < std::size(units); ++unit) {
            auto& periods = made.periods[unit];
            if (periods.empty() || named_by(periods.back().date, unit) != named_by(date, unit))
                periods.push_back({date, night ? evening : date, first, 0});
            periods.back().last = made.rows.size() - 1;
        }
        evening = date;
    }
    return made;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> shown[requests];

    Script() {
        set_syminfo_timezone("Etc/GMT+6");
        set_syminfo_session(hours);
        for (const int date : days_off) add_session_holiday(date);
    }

private:
    double now_[requests]{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests; ++i)
            register_security_eval(static_cast<int>(i), units[i / 2], input_tf_, i % 2 != 0);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole || id % 2) now_[id] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t i = 0; i < requests; ++i) shown[i].push_back(now_[i]);
    }
};
}  // namespace

int main() {
    const auto made = market();
    Script script;
    bool ok = true;
    for (std::size_t unit = 0; unit < std::size(units); ++unit) {
        std::vector<Bar> file;
        for (const Period& period : made.periods[unit]) {
            Bar bar = made.rows[period.first];
            bar.high = bar.close = made.rows[period.last].close;
            bar.volume = static_cast<double>(period.last - period.first + 1);
            bar.timestamp = at(period.opens_on, 0);
            file.push_back(bar);
        }
        ok &= script.set_native_security_feed(units[unit], file.data(), static_cast<int>(file.size()));
    }
    if (ok) script.run(made.rows.data(), static_cast<int>(made.rows.size()), "60", "60");
    if (!ok || !script.last_error().empty() || script.shown[0].size() != made.rows.size()) {
        std::cerr << "NOT COMPARED: " << script.shown[0].size() << " of " << made.rows.size() << " chart bars, '"
                  << script.last_error() << "'\n";
        return 1;
    }
    for (std::size_t i = 0; i < requests; ++i) {
        const auto& periods = made.periods[i / 2];
        std::size_t wrong = 0, over = 0;  // `over`: so many of them have ended
        // Behind the last row nothing says whether the last week and the last month go on.
        for (std::size_t row = 0; row + 1 < made.rows.size(); ++row) {
            const double begun = made.rows[periods[over].last].close;
            if (periods[over].last == row) ++over;
            const double want = i % 2 ? begun : over ? made.rows[periods[over - 1].last].close : 0;
            if (script.shown[i][row] == want || wrong++) continue;
            std::cerr << "FAIL " << units[i / 2] << (i % 2 ? " with lookahead" : "") << " on chart bar " << row + 1
                      << ": expected " << want << ", got " << script.shown[i][row] << '\n';
        }
        if (wrong) std::cerr << "    wrong on " << wrong << " of " << made.rows.size() - 1 << " chart bars\n";
        ok &= !wrong;
    }
    return ok ? 0 : 1;
}
