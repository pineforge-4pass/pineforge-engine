#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file can stamp weeks and months with their first date alone, a Monday or the 1st. If the market was shut on that
// date, such a bar opens with the first date that trades, and a request with lookahead may not show it earlier. The run
// learns of the day off by its name (session_holidays) or from the list of all trading days (session_calendar): "Name
// the days off of that symbol, too, in its own session_holidays, or give it the list of all its trading days"
// (docs/pages/mtf.md). Both have to give the same bar at the same time. The same holds for a chart of such weeks or
// months that looks into another symbol: it sees what trades there when its own bar opens.
//
// The other symbol's days can be on file, too, each with its date for a stamp and with its true end. "Days that end
// ahead of the next opening are whole ones, and each then opens with the trading of its date", also on the evening
// before it, and a week or a month opens "with the first of its days there" (the same page). The stamp of such a day is
// no opening, also beside the list: a share's week opens in the morning and not at midnight.
//
// A list can begin in the middle of a week. It says nothing about the dates in front of it, so the hours open that week
// and those before it. They also open a week that the list leaves out whole though the file has a bar for it.
//
// The dates and the prices are made up. The k-th bar of the other symbol opens at the price k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* other = "TEST:OTHER";
constexpr Stamp minute = 60'000, hour = 60 * minute;
// Date 0 is Monday, 1 January 2029. The 1st of February and of March are Thursdays, that of April is a Sunday.
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int february = 31, march = 59, april = 90, may = 120, nine_weeks = 62;
constexpr int weekday(int date) { return date % 7; }  // Monday is 0

struct Market {
    const char *name, *hours, *zone, *type;
    int ahead_of_utc, opens, closes;  // in minutes, the last two from midnight of the trading date
    bool night_apart = false;         // then the evening of the trading date before opens it, but not behind a day off
};
constexpr Market share{"a share", "0830-1500", "Etc/GMT+6", "stock", -360, 510, 900};
constexpr Market future{"a future", "1700-1600", "Etc/GMT+6", "futures", -360, -420, 960};
constexpr Market with_a_night{"a night apart", "1500-0500,0845-1345", "Etc/GMT-8", "futures", 480, 525, 825, true};

struct Scene {
    const char* name;
    const Market& market;
    char unit;
    std::vector<int> off;                    // the dates without a trade
    bool by_name = false;                    // each day off is named, else the run gets the list
    int listed_from = 0;                     // the date with which that list begins
    std::vector<int> bar_all_the_same = {};  // the first date of a week that has a bar though all of it is off
    bool beside_days = false;                // the file of its whole days is there, too

    Stamp at(int date, int minutes) const {
        return ((first_date + date) * 1440 + minutes - market.ahead_of_utc) * minute;
    }
    Stamp midnight(int date, bool utc) const { return utc ? (first_date + date) * 24 * hour : at(date, 0); }
    bool trades(int date) const {
        return weekday(date) < 5 && std::find(off.begin(), off.end(), date) == off.end();
    }
    Stamp opening(int date) const {
        const int before = weekday(date) ? date - 1 : date - 3;
        return market.night_apart && trades(before) ? at(before, 900) : at(date, market.opens);
    }
    int last_date() const { return unit == 'M' ? may : nine_weeks; }
    std::vector<std::pair<Stamp, Stamp>> trading_days() const {
        std::vector<std::pair<Stamp, Stamp>> days;
        for (int date = listed_from; date <= last_date(); ++date)
            if (trades(date)) days.emplace_back(opening(date), at(date, market.closes));
        return days;
    }
};

std::int32_t number(int date) {
    const auto day = native_calendar::native_civil_date(first_date + date);
    return static_cast<std::int32_t>(day.year * 10000 + day.month * 100 + day.day);
}

// The bars of the scene's file: each with the date that its stamp names, its first date that trades and its end.
struct Filed {
    int date, first;
    Bar bar;
    Stamp end;
};
std::vector<Filed> bars_of(const Scene& scene, bool utc) {
    std::vector<int> firsts;
    if (scene.unit == 'M') {
        firsts = {0, february, march, april};
    } else {
        for (int date = 0; date < nine_weeks; date += scene.unit == 'W' ? 7 : 1) firsts.push_back(date);
    }
    std::vector<Filed> bars;
    for (std::size_t i = 0; i < firsts.size(); ++i) {
        const int until = i + 1 < firsts.size() ? firsts[i + 1] : scene.last_date();
        int first = firsts[i], last = until - 1;
        while (first < until && !scene.trades(first)) ++first;
        while (last > first && !scene.trades(last)) --last;
        if (first == until) {
            const auto& kept = scene.bar_all_the_same;
            if (std::find(kept.begin(), kept.end(), firsts[i]) == kept.end()) continue;
            first = firsts[i];
            last = first + 4;
        }
        const auto price = static_cast<double>(bars.size() + 1);
        bars.push_back({firsts[i], first, {price, price, price, price, 1, scene.midnight(firsts[i], utc)},
                        scene.at(last, scene.market.closes)});
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> prices;  // what each chart bar shows of the other symbol

    Script(const char* zone, const char* hours, std::string unit) : unit_(std::move(unit)) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    bool tell_other(const Market& market) {
        return set_symbol_facts(other, "timezone", market.zone) && set_symbol_facts(other, "session", market.hours)
            && set_symbol_facts(other, "type", market.type);
    }
    // Runs these bars. False if the run doesn't take them.
    bool plays(const std::string& name, const std::vector<Bar>& chart, const std::string& timeframe, bool told) {
        if (told) run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
        if (told && last_error().empty() && prices.size() == chart.size()) return true;
        std::cerr << "NOT COMPARED " << name << prices.size() << " of " << chart.size() << " calculations, '"
                  << last_error() << "'\n";
        return false;
    }

private:
    const std::string unit_;
    double price_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(1, std::string(other), unit_, input_tf_, true, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { price_ = bar.open; }
    void on_source_bar(const Bar&) override { prices.push_back(price_); }
};

std::string name_of(const Scene& scene, bool utc) {
    return std::string("[") + scene.market.name + ", " + scene.name
        + (scene.beside_days ? ", its days beside them" : "") + ", stamped at the midnight of "
        + (utc ? "UTC" : "its exchange") + (scene.by_name ? ", days off by name] " : ", the list] ");
}

// Another symbol's bars on a chart of hours round the clock.
bool check(const Scene& scene, bool utc) {
    const auto filed = bars_of(scene, utc);
    std::vector<Bar> chart, bars;
    std::vector<Stamp> ends;
    for (Stamp at = first_date * 24; at < (first_date + scene.last_date()) * 24; ++at)
        chart.push_back({1, 1, 1, 1, 1, at * hour});
    for (const auto& one : filed) {
        bars.push_back(one.bar);
        ends.push_back(one.end);
    }
    Script script("UTC", "24x7", std::string(1, scene.unit));
    bool told = script.tell_other(scene.market);
    if (scene.by_name) {
        for (const int date : scene.off)
            told = told && script.set_symbol_facts(other, "session_holidays", std::to_string(number(date)));
    } else {
        std::string list;
        for (const auto& day : scene.trading_days())
            list += (list.empty() ? "" : "\n") + std::to_string(day.first) + ',' + std::to_string(day.second);
        told = told && script.set_symbol_facts(other, "session_calendar", list);
    }
    told = told && script.set_symbol_feed(other, std::string("1") + scene.unit, bars.data(), ends.data(),
                                          static_cast<int>(bars.size()));
    // Each of the days beside them trades at the price of its week or month.
    std::vector<Bar> days;
    std::vector<Stamp> day_ends;
    for (int date = 0; scene.beside_days && date < scene.last_date(); ++date) {
        if (!scene.trades(date)) continue;
        const auto price = static_cast<double>(std::count_if(
            filed.begin(), filed.end(), [date](const Filed& one) { return one.date <= date; }));
        days.push_back({price, price, price, price, 1, scene.midnight(date, utc)});
        day_ends.push_back(scene.at(date, scene.market.closes));
    }
    if (scene.beside_days)
        told = told && script.set_symbol_feed(other, "1D", days.data(), day_ends.data(), static_cast<int>(days.size()));
    const auto name = name_of(scene, utc);
    if (!script.plays(name, chart, "60", told)) return false;
    bool ok = true;
    // A week or a month alone can be cut at its stamp, and shows from there on at the earliest. Whole days show that
    // they aren't, nor are the bars beside them.
    const bool whole = scene.unit == 'D' || scene.beside_days;
    // The chart begins inside the first bar. The night of an ordinary Monday can lie on two evenings, and which of them
    // the stamp of a week or a month means is asked elsewhere, so there the ones behind a day off count alone.
    for (std::size_t i = 1; i < filed.size(); ++i) {
        const bool behind_day_off = weekday(filed[i].date) < 5 && filed[i].first != filed[i].date;
        if (scene.market.night_apart && scene.unit != 'D' && !behind_day_off) continue;
        const auto shows = static_cast<std::size_t>(
            std::find_if(script.prices.begin(), script.prices.end(), [&](double price) {
                return price >= filed[i].bar.open; }) - script.prices.begin());
        const auto opens = scene.opening(filed[i].first);
        const auto trades = whole ? opens : std::max(opens, filed[i].bar.timestamp);
        const auto from = static_cast<std::size_t>((trades + hour - 1) / hour - first_date * 24);
        if (shows == from) continue;
        ok = false;
        std::cerr << "FAIL " << name << "the bar of " << number(filed[i].date) << " shows from hour " << shows
                  << " of the chart on, expected hour " << from << '\n';
    }
    return ok;
}

// The scene's bars as the chart, beside the days of a share that trades on every weekday, stamped at their openings.
bool check_chart(const Scene& scene, bool utc) {
    const auto filed = bars_of(scene, utc);
    std::vector<Bar> chart, days;
    std::vector<Stamp> ends;
    for (const auto& one : filed) chart.push_back(one.bar);
    for (int date = 0; date < scene.last_date(); ++date) {
        if (weekday(date) > 4) continue;
        const double price = number(date);
        days.push_back({price, price, price, price, 1, scene.at(date, share.opens)});
        ends.push_back(scene.at(date, share.closes));
    }
    Script script(scene.market.zone, scene.market.hours, "D");
    script.set_syminfo_type(scene.market.type);
    bool told = script.tell_other(share)
        && script.set_symbol_feed(other, "1D", days.data(), ends.data(), static_cast<int>(days.size()));
    if (scene.by_name) {
        for (const int date : scene.off) told = told && script.add_session_holiday(number(date));
    } else {
        told = told && script.set_symbol_calendar(scene.trading_days());
    }
    const auto name = "the chart's own: " + name_of(scene, utc);
    if (!script.plays(name, chart, std::string("1") + scene.unit, told)) return false;
    bool ok = true;
    for (std::size_t i = 0; i < filed.size(); ++i) {
        if (script.prices[i] == number(filed[i].first)) continue;
        ok = false;
        std::cerr << "FAIL " << name << "the bar of " << number(filed[i].date) << " shows the other symbol's day "
                  << static_cast<long long>(script.prices[i]) << ", expected " << number(filed[i].first) << '\n';
    }
    return ok;
}

std::vector<Scene> scenes() {
    const std::vector<int> mondays{7, 14, 28, 35, 42, 49}, firsts{february, march, april + 1};
    const std::vector<int> a_week{14, 15, 16, 17, 18};
    std::vector<Scene> all;
    for (const bool beside_days : {false, true}) {
        for (const Market* market : {&share, &future}) {
            for (const bool by_name : {false, true}) {
                all.push_back({"weeks whose Monday was off", *market, 'W', mondays, by_name, 0, {}, beside_days});
                all.push_back({"months whose first weekday was off", *market, 'M', firsts, by_name, 0, {},
                               beside_days});
            }
            // The list begins on Wednesday, 24 January. That week and those in front of it open on their Mondays.
            all.push_back({"weeks beside a list that begins on a Wednesday", *market, 'W', {28, 42}, false, 23, {},
                           beside_days});
        }
        all.push_back({"weeks whose Monday was off", with_a_night, 'W', {14, 35}, false, 0, {}, beside_days});
        all.push_back({"months whose first weekday was off", with_a_night, 'M', {february, march}, false, 0, {},
                       beside_days});
    }
    all.push_back({"days", with_a_night, 'D', {14, 35}});
    for (const Market* market : {&share, &future}) {
        for (const bool by_name : {false, true}) all.push_back({"days", *market, 'D', mondays, by_name});
        all.push_back({"weeks, one of them off", *market, 'W', a_week});
        all.push_back({"weeks, one of them off but on file", *market, 'W', a_week, false, 0, {14}});
    }
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool utc : {true, false}) {
        for (const auto& scene : scenes()) {
            ok = check(scene, utc) && ok;
            // A share's chart: its bars and the other symbol's days open at the same time.
            const bool alone = scene.unit != 'D' && !scene.beside_days;
            const bool whole_list = scene.listed_from == 0 && scene.bar_all_the_same.empty();
            if (alone && whole_list && &scene.market == &share) ok = check_chart(scene, utc) && ok;
        }
    }
    return ok ? 0 : 1;
}
