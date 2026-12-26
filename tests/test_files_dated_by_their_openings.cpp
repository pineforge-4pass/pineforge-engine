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
// the month before. The run is told these days off, but nobody tells it when the day behind them opens. It can also be
// told of none. Then the file seems to lack the day behind them, and still this one belongs to the bar of that evening.
//
// Such a day off can also have a short session of its own, and it counts for that day behind it as well.
//
// A Monday can open in the morning, as behind a Saturday that trades, and the run is told the hours of both. Without an
// evening in front of the weekends every Monday does, and without one in front of days off the day behind these.
// Tuesday's day opens on Monday's evening then, and of the two bars with one date the file keeps the later one. The
// date without a bar goes with the bar in front, as in the file. But the week in front is over with its own last day,
// and the next one opens on that Monday, on file as well as where the run makes the weeks and months of the days. These
// close as the last of their days on file does. On a date without a bar nothing here asks for a week or a month with
// `lookahead`.
//
// The hours, the dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr int behind_utc = 6;  // the clock of the exchange, in hours
// No evening trades from the change of the hours on, and until then:
enum Evenings { every_one, none_ahead_of_weekends, none_ahead_of_days_off };  // the last one without that change
constexpr const char* hours[]{"1700F-2300F,0800-1600:3456|1700F3-2300F3,0800-1600:2#20300211/0800-1600:23456",
                              "1700F-2300F,0800-1600:3456|0800-1600:2#20300211/0800-1600:23456",
                              "1700-2300,0800-1600"};
constexpr Stamp first_day = native_calendar::native_civil_days(2030, 1, 1);
constexpr Stamp changes_on = native_calendar::native_civil_days(2030, 2, 11);  // a Monday
constexpr Stamp last_day = native_calendar::native_civil_days(2030, 4, 12);
constexpr int days_off[]{20300110, 20300131, 20300201};  // a Thursday, and a Thursday with its Friday
constexpr Stamp saturday = native_calendar::native_civil_days(2030, 1, 19);  // it trades, from Friday's evening on
constexpr const char* units[]{"1D", "1W", "1M"};
constexpr std::size_t requests = 2 * std::size(units);  // each without lookahead and with it

struct Scene {
    std::size_t files;  // so many of the three are beside the chart
    bool told;          // the run is told the days off and that Saturday. Without a word none trades
    Evenings evenings;
};

Stamp at(Stamp date, int hour_of_day) { return date * whole_day + (behind_utc + hour_of_day) * hour; }

// A day, or the days of a week or of a month.
struct Period {
    Stamp date, opens_on;           // its first day, and the date on which that one opens
    std::size_t first, last, over;  // its rows, and the one with which it is over
};

struct Market {
    std::vector<Bar> rows;
    std::vector<Period> periods[std::size(units)];
};

Stamp named_by(Stamp date, std::size_t unit) {
    if (unit == 0) return date;
    return unit == 1 ? date - (date + 3) % 7 : date - native_calendar::native_civil_date(date).day + 1;
}

bool trades_on(Stamp date, bool with_saturday) {
    const auto civil = native_calendar::native_civil_date(date);
    const auto key = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
    const bool off = std::find(std::begin(days_off), std::end(days_off), key) != std::end(days_off);
    return (with_saturday && date == saturday) || ((date + 3) % 7 < 5 && !off);
}

Market market(const Scene& scene) {
    Market made;
    const auto trade = [&made](Stamp date, int from, int to) {
        for (int clock = from; clock < to; ++clock) {
            const auto price = static_cast<double>(made.rows.size() + 1);
            made.rows.push_back({price, price + 0.5, price, price + 0.5, 1, at(date, clock)});
        }
    };
    Stamp evening = first_day - 1;  // of the day in front
    for (Stamp date = first_day; date <= last_day; ++date) {
        if (!trades_on(date, scene.told)) continue;
        const bool monday = (date + 3) % 7 == 0, behind_days_off = date - evening > (monday ? 3 : 1);
        bool night = !(scene.told && date == saturday + 2);
        if (scene.evenings != none_ahead_of_days_off) night = night && date < changes_on;
        if (scene.evenings == none_ahead_of_weekends) night = night && !monday;
        if (scene.evenings == none_ahead_of_days_off) night = night && !behind_days_off;
        const Stamp opens_on = night ? evening : date;
        const auto first = made.rows.size();
        if (night) trade(evening, 17, 23);
        if (night && monday && behind_days_off) {  // the Friday off trades for this Monday
            trade(date - 3, 10, 12);
            trade(date - 3, 17, 23);
        }
        trade(date, 8, 16);
        auto& days = made.periods[0];
        if (!days.empty() && days.back().opens_on == opens_on) {
            days.pop_back();
            days.back().over = first - 1;
        }
        for (std::size_t unit = 0; unit < std::size(units); ++unit) {
            auto& periods = made.periods[unit];
            if (periods.empty() || named_by(periods.back().date, unit) != named_by(date, unit)) {
                // The first row behind days off that nobody has told shows that the week or the month is over.
                if (unit && !scene.told && !night && date - evening > 3) periods.back().over = first;
                periods.push_back({date, opens_on, first, 0, 0});
            }
            periods.back().last = periods.back().over = made.rows.size() - 1;
        }
        evening = date;
    }
    return made;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> shown[requests];

    explicit Script(const Scene& scene) {
        set_syminfo_timezone("Etc/GMT+6");
        set_syminfo_session(hours[scene.evenings]);
        if (!scene.told) return;
        for (const int date : days_off) add_session_holiday(date);
        add_session_correction(20300119, "1700F-2300F,0800-1600");
        add_session_correction(20300121, "0800-1600");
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

bool check(const Scene& scene) {
    const auto made = market(scene);
    Script script(scene);
    bool ok = true;
    for (std::size_t unit = 0; unit < scene.files; ++unit) {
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
        return false;
    }
    std::vector<bool> without_bar(made.rows.size());  // the rows of a date that the file of days lacks
    for (const Period& day : made.periods[0])
        for (auto row = day.last + 1; row <= day.over; ++row) without_bar[row] = true;
    for (std::size_t i = 0; i < requests; ++i) {
        const bool of_days = i / 2 >= scene.files;
        if (of_days && i % 2) continue;
        const auto& periods = made.periods[i / 2];
        const auto close_of = [&](const Period& period) {
            auto last = period.last;
            for (const Period& day : made.periods[0])
                if (of_days && period.first <= day.first && day.first <= period.last) last = day.last;
            return made.rows[last].close;
        };
        std::size_t wrong = 0, begun = 0, over = 0;  // so many of them have begun, and so many have ended
        // Behind the last row nothing says whether the last week and the last month go on.
        for (std::size_t row = 0; row + 1 < made.rows.size(); ++row) {
            if (begun < periods.size() && periods[begun].first == row) ++begun;
            if (periods[over].over == row) ++over;
            const auto shows = i % 2 ? begun : over;
            const double want = shows ? close_of(periods[shows - 1]) : 0;
            if (i % 2 && i / 2 && without_bar[row]) continue;
            if (script.shown[i][row] == want || wrong++) continue;
            std::cerr << "FAIL " << units[i / 2] << (i % 2 ? " with lookahead" : of_days ? " made of the days" : "")
                      << (scene.told ? "" : ", nothing told") << ", files: " << scene.files
                      << ", hours: " << hours[scene.evenings]
                      << ", on chart bar " << row + 1 << ": expected " << want << ", got " << script.shown[i][row]
                      << '\n';
        }
        if (wrong) std::cerr << "    wrong on " << wrong << " of " << made.rows.size() - 1 << " chart bars\n";
        ok &= !wrong;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const std::size_t files : {std::size(units), std::size_t{1}})
        for (const bool told : {true, false})
            for (const auto evenings : {every_one, none_ahead_of_weekends, none_ahead_of_days_off})
                ok &= check({files, told, evenings});
    return ok ? 0 : 1;
}
