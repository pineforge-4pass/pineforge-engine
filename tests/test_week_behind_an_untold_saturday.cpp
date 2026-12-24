#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours that name their days can have a night in front of the day, as 1700-0100,0900-1500:23456 has. A Saturday that
// trades beside them, and of which nobody tells the run, goes on into Monday's `D`, and on a chart of days, weeks or
// months "the chart's own bar goes on into Monday's, too" (docs/pages/mtf.md). In every other week Monday's bar opens
// on Friday's evening as well. So the Saturday moves no week and no month of such a chart: the bar in front of it
// ends with Friday, and the one that holds it opens on that evening and ends with the Friday behind it. A requested
// week with lookahead goes by the same days (the same page).
//
// time_close("W") named the Saturday's close on both of these bars, six days ahead of the end of the second one, and
// time("W") and timeframe.change("W") gave the second one to the week before. On a chart of days Monday's own bar
// closed on the Saturday.
//
// A live run can have such a Saturday in its warmup. The hours and the dates are made up, and the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp day_zero = native_calendar::native_civil_days(2025, 2, 24);  // a Monday
constexpr Stamp at(int day, int hours) { return ((day_zero + day) * 24 + hours) * hour; }
constexpr int weekday(int day) { return (day % 7 + 7) % 7; }  // Monday is 0

std::string told(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto hours = ms / hour - day_zero * 24;
    const auto day = hours >= 0 ? hours / 24 : (hours - 23) / 24;
    return "day " + std::to_string(day) + " " + std::to_string(hours - day * 24) + ":00";
}

struct Market {
    const char* hours;
    int evening, opens, closes;
};
constexpr Market markets[]{{"1700-0100,0900-1500:23456", 17, 9, 15}, {"1800-0200,0800-1400:23456", 18, 8, 14}};

enum Evening { whole, part, none };  // what trades of Friday's evening in front of a Saturday
constexpr const char* evenings[]{"the whole evening", "two hours of the evening", "no evening"};

struct Tape {
    std::vector<Bar> rows;
    std::vector<int> dates;  // the trading date of each row
};
Tape tape_of(const Market& market, const std::vector<int>& saturdays, Evening evening, int last) {
    Tape tape;
    const auto trade = [&](int date, Stamp from, int count) {
        for (int i = 0; i < count; ++i) {
            const auto price = static_cast<double>(tape.rows.size() + 1);
            tape.rows.push_back({price, price, price, price, 1, from + i * hour});
            tape.dates.push_back(date);
        }
    };
    const auto trades = [&](int date) { return std::count(saturdays.begin(), saturdays.end(), date) != 0; };
    for (int date = 0; date <= last; ++date) {
        if (trades(date)) {
            if (evening != none)
                trade(date, at(date - 1, market.evening + (evening == part ? 1 : 0)), evening == part ? 2 : 8);
        } else if (weekday(date) > 4) {
            continue;
        } else if (!trades(date - 2)) {  // this Monday's evening is the Saturday's
            trade(date, at(weekday(date) ? date - 1 : date - 3, market.evening), 8);
        }
        trade(date, at(date, market.opens), market.closes - market.opens);
    }
    return tape;
}

// The first and the last of its dates that the hours name.
struct Period {
    int first, last;
};
Period period_of(const std::string& unit, int date) {
    const int monday = date - weekday(date);
    if (unit == "D") return {date, date};
    if (unit == "W") return {monday, monday + 4};
    if (unit == "2W") {
        // They are counted from the year's first Monday, the 6th of January, 49 days ahead of day 0.
        const int first = monday - (monday + 49) % 14;
        return {first, first + 11};
    }
    const auto month = [](int day) { return native_calendar::native_civil_date(day_zero + day).month; };
    Period period{date, date};
    while (month(period.first - 1) == month(date)) --period.first;
    while (month(period.last + 1) == month(date)) ++period.last;
    while (weekday(period.first) > 4) ++period.first;
    while (weekday(period.last) > 4) --period.last;
    return period;
}

struct Look {
    std::size_t first;  // the number of the chart bar's first row
    Stamp close;        // time_close of the chart bar itself
    std::vector<Stamp> opens, closes;  // time() and time_close() of each unit
    std::vector<bool> changes;         // timeframe.change() of each unit
    Stamp requested;                   // time_close in a request for a week with lookahead
};

struct Script final : source::PineStrategyHost {
    const std::vector<std::string>& units;
    const bool asks_week;
    std::vector<Look> looks;

    Script(const std::vector<std::string>& all, bool asks) : units(all), asks_week(asks) {}

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_week) register_security_eval(0, "W", input_tf_, true, false);
    }
    void evaluate_security(int, const Bar&, bool) override { requested_ = time_close(); }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        Look look{static_cast<std::size_t>(bar.open), time_close(), {}, {}, {}, requested_};
        for (const auto& unit : units) {
            look.opens.push_back(pine_time(bar.timestamp, unit, "", "", script_tf_, zone, hours));
            look.closes.push_back(pine_time_close(bar.timestamp, unit, "", "", script_tf_, zone, hours));
            look.changes.push_back(!looks.empty() && tf_change(before_, bar.timestamp, unit, zone, hours));
        }
        looks.push_back(std::move(look));
        before_ = bar.timestamp;
    }

private:
    Stamp before_ = 0, requested_ = 0;
};

struct Chart {
    std::string unit;
    std::vector<std::string> asks;
};

bool check(const Market& market, Evening evening, const Chart& chart, bool live) {
    // The first Saturday lies behind two weeks. The second one, 31 May, ends its month.
    const int last = live ? 39 : 123;
    const auto tape = tape_of(market, live ? std::vector<int>{19} : std::vector<int>{19, 96}, evening, last);
    const auto& rows = tape.rows;
    Script script(chart.asks, chart.unit == "D");
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(market.hours);
    const auto timeframe = (chart.unit == "2W" ? "" : "1") + chart.unit;
    bool taken = true;
    if (live) {
        // It goes on live with the Tuesday behind that Saturday.
        const auto known = static_cast<std::size_t>(std::count_if(tape.dates.begin(), tape.dates.end(),
                                                                  [](int date) { return date < 22; }));
        taken = script.stream_begin(rows.data(), static_cast<int>(known), "60", timeframe);
        for (auto i = known; taken && i < rows.size(); ++i)
            taken = script.stream_advance_time(rows[i].timestamp) && script.stream_push_bar(rows[i]);
        taken = taken && script.stream_end(false);
    } else {
        script.run(rows.data(), static_cast<int>(rows.size()), "60", timeframe);
    }

    const auto date_of = [&](std::size_t row) {
        const int date = tape.dates[row - 1];
        return weekday(date) > 4 ? date + 2 : date;
    };
    std::vector<std::size_t> bars;  // the first row of each chart bar
    for (std::size_t row = 1; row <= rows.size(); ++row)
        if (row == 1 || period_of(chart.unit, date_of(row)).first != period_of(chart.unit, date_of(row - 1)).first)
            bars.push_back(row);
    if (period_of(chart.unit, last).last > last) bars.pop_back();  // it isn't over

    const std::string name = std::string(market.hours) + ", chart " + timeframe + (live ? ", live" : "") + ", "
        + evenings[evening];
    const auto& looks = script.looks;
    if (!taken || !script.last_error().empty() || looks.size() > bars.size()
        || looks.size() + (live ? 1 : 0) < bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars without an error, got "
                  << looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    const auto opening = [&](const Period& period) {
        return at(period.first - (weekday(period.first) ? 1 : 3), market.evening);
    };
    const auto closing = [&](const Period& period) { return at(period.last, market.closes); };
    bool ok = true;
    const auto compare = [&](const std::string& what, const auto& want, const auto& got, const auto& text) {
        std::size_t wrong = 0, first = 0;
        for (std::size_t i = 0; i < looks.size(); ++i)
            if (want(i) != got(looks[i]) && !wrong++) first = i;
        if (!wrong) return;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << what << " on " << wrong << " of " << looks.size()
                  << " chart bars, first on the one of day " << date_of(bars[first]) << ": expected "
                  << text(want(first)) << ", got " << text(got(looks[first])) << '\n';
    };
    const auto date_on = [&](std::size_t i) { return date_of(bars[i]); };
    const auto yes = [](bool changes) { return std::string(changes ? "yes" : "no"); };
    compare("the first row", [&](std::size_t i) { return bars[i]; }, [](const Look& look) { return look.first; },
            [](std::size_t row) { return std::to_string(row); });
    compare("time_close", [&](std::size_t i) { return closing(period_of(chart.unit, date_on(i))); },
            [](const Look& look) { return look.close; }, told);
    for (std::size_t unit = 0; unit < chart.asks.size(); ++unit) {
        const auto& asked = chart.asks[unit];
        const auto period = [&](std::size_t i) { return period_of(asked, date_on(i)); };
        compare("time(\"" + asked + "\")", [&](std::size_t i) { return opening(period(i)); },
                [&](const Look& look) { return look.opens[unit]; }, told);
        compare("time_close(\"" + asked + "\")", [&](std::size_t i) { return closing(period(i)); },
                [&](const Look& look) { return look.closes[unit]; }, told);
        compare("timeframe.change(\"" + asked + "\")",
                [&](std::size_t i) { return i > 0 && period(i).first != period(i - 1).first; },
                [&](const Look& look) { return static_cast<bool>(look.changes[unit]); }, yes);
    }
    if (script.asks_week)
        compare("time_close of a requested week with lookahead",
                [&](std::size_t i) { return closing(period_of("W", date_on(i))); },
                [](const Look& look) { return look.requested; }, told);
    return ok;
}
}  // namespace

int main() {
    const std::vector<Chart> charts{
        {"D", {"D", "W", "2W", "M"}}, {"W", {"W", "2W", "M"}}, {"2W", {"2W", "M"}}, {"M", {"M"}}};
    bool ok = true;
    for (const Market& market : markets)
        for (const Evening evening : {whole, part, none})
            for (const Chart& chart : charts) {
                ok = check(market, evening, chart, false) && ok;
                if (chart.unit == "D" || chart.unit == "W") ok = check(market, evening, chart, true) && ok;
            }
    return ok ? 0 : 1;
}
