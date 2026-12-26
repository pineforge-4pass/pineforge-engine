#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

// session_holidays can name a date on which the market traded all the same. Its bars count for the next trading day
// then, "with lookahead a request shows that day's price on them" (whole_session_on_day_off in
// docs/pages/report-schema.md). Only the exchange knows whether that is right. A bar in every slot of the usual hours
// shows such a session: a holiday can have a short one, one that opens late, or one with a pause. So the run says it
// once, with the number of such dates and the earliest of them, to a script that asks for a day or longer, also where
// the exchange's own days on file have no bar for the date. On rows of days such a date has a bar of its own. That
// moves something only where a week or a month ends with it, and the script looks ahead into weeks or months, or where
// it asks for several days: these don't count the bar. The run is silent where the date has hours of its own and where
// a list tells all trading days. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int day) { return native_calendar::native_civil_days(2031, 2, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp first_date = on(3), last_date = on(14);                          // a Monday and a Friday

struct Market {
    const char *hours, *zone;
    int ahead_of_utc;                 // in minutes
    std::pair<int, int> night, day;  // in minutes from midnight of the date; without a night it is empty
    const char* own_hours;            // that a single date can have
};
constexpr Market markets[]{{"0930-1600", "Etc/GMT+5", -300, {0, 0}, {570, 960}, "0930-1300"},
                           {"1800-1700", "Etc/GMT+5", -300, {0, 0}, {-360, 1020}, "1800-1300"},
                           {"1500-0500,0845-1345", "Etc/GMT-8", 480, {-540, 300}, {525, 825}, "0845-1100"}};

enum class Traded { whole, ends_early, opens_late, with_a_pause, not_at_all };
constexpr const char* traded_names[]{"whole", "ends early", "opens late", "with a pause", "not at all"};
enum class Told { a_day_off, two_days_off, own_hours, all_days };
constexpr const char* told_names[]{"a day off", "two days off", "a day off with hours of its own",
                                   "a day off and all trading days"};
constexpr Stamp wednesday = on(5), monday = on(10), named_later = on(13);
// The first of these ends a week, and the second one, a Monday, ends a month inside of one.
constexpr Stamp friday = on(7), month_end = native_calendar::native_civil_days(2031, 3, 31);

std::int32_t number(Stamp date) {
    const auto day = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(day.year * 10000 + day.month * 100 + day.day);
}

struct Script final : source::PineStrategyHost {
    Script(const Market& market, std::string asked, bool ahead = true) : asked_(std::move(asked)), ahead_(ahead) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, asked_, input_tf_, ahead_, false);
    }
    void on_source_bar(const Bar&) override {}

    const std::string asked_;
    const bool ahead_;
};

// Whether the run says it once and as `wanted` or, where it isn't `right`, not at all.
bool says_once(Script& script, bool right, const std::string& wanted, const std::string& name,
               const char* other_way = "leave the date there") {
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const auto count = [&](const std::string& text) {
        int found = 0;
        for (auto place = said.find(text); place != said.npos; place = said.find(text, place + 1)) ++found;
        return found;
    };
    const int times = count("\"code\":\"whole_session_on_day_off\"");
    // A reader who learns of one case alone takes the date off the list in the other one, too.
    const bool both_cases = count("take it off session_holidays") == 1 && count(other_way) == 1;
    if (times == (right ? 1 : 0) && (!right || (count(wanted) == 1 && both_cases))) return true;
    std::cerr << "FAIL " << name << "expected " << (right ? "one warning with " + wanted : "none of the date")
              << ", got " << said << '\n';
    return false;
}

// With the exchange's own days `on_file`, which lack the date, the run joins the chart's bars from the rows.
bool check(const Market& market, int minutes, const std::string& asked, Traded traded, Told told,
           Stamp named = wednesday, bool on_file = false) {
    std::vector<Bar> rows, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    const bool nights = market.night.second != 0;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        const auto at = [&](int minute, bool of_night) {
            // Behind a weekend the night lies on Friday's evening.
            const Stamp from = of_night && weekday(date) == 0 ? date - 2 : date;
            return (from * 1440 - market.ahead_of_utc + minute) * 60'000;
        };
        std::vector<Stamp> day;
        for (int minute = market.night.first; minute < market.night.second; minute += minutes)
            day.push_back(at(minute, true));
        for (int minute = market.day.first; minute < market.day.second; minute += minutes)
            day.push_back(at(minute, false));
        const bool off = date == named || (told == Told::two_days_off && date == named_later);
        if (off && traded == Traded::ends_early) day.pop_back();
        if (off && traded == Traded::opens_late) day.erase(day.begin());
        if (off && traded == Traded::with_a_pause) day.erase(day.end() - 2);
        if (off && traded == Traded::not_at_all) day.clear();
        for (const Stamp stamp : day) {
            const auto price = static_cast<double>(rows.size() + 100);
            rows.push_back({price, price, price, price, 1, stamp});
        }
        if (off) continue;
        const auto opens = at((nights ? market.night : market.day).first, nights);
        list.emplace_back(opens, at(market.day.second, false));
        const double last = rows.back().close, first = last - static_cast<double>(day.size() - 1);
        days.push_back({first, last, first, last, static_cast<double>(day.size()), opens});
    }
    Script script(market, asked);
    // The later one is named first.
    bool ready = told != Told::two_days_off || script.add_session_holiday(number(named_later));
    ready = ready && script.add_session_holiday(number(named));
    if (told == Told::own_hours) ready = ready && script.add_session_correction(number(named), market.own_hours);
    if (told == Told::all_days) ready = ready && script.set_symbol_calendar(list);
    if (on_file) ready = ready && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()));
    const std::string rows_tf = std::to_string(minutes), chart = on_file ? "240" : rows_tf;
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), rows_tf, chart);
    const std::string name = std::string("[") + market.hours + ", a chart of \"" + chart + "\" from \"" + rows_tf
        + "\", \"" + asked + (on_file ? "\" beside the exchange's days" : "\"") + ", told of "
        + told_names[static_cast<int>(told)] + ", traded " + traded_names[static_cast<int>(traded)] + "] ";
    if (!ready || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << "'" << script.last_error() << "'\n";
        return false;
    }
    const bool right = traded == Traded::whole && (told == Told::a_day_off || told == Told::two_days_off)
        && asked != "240";
    const std::string wanted = std::string("{\"days\":") + (told == Told::two_days_off ? "2" : "1")
        + ",\"first_day\":\"2031-02-" + (named == monday ? "10" : "05") + "\",";
    return says_once(script, right, wanted, name);
}

// Rows of days, each stamped where it opens. The one of the date is there if it has `traded`.
bool check_days(const Market& market, Stamp named, const std::string& asked, bool ahead, bool traded, Told told) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    const bool nights = market.night.second != 0;
    const auto at = [&](Stamp date, int minute) { return (date * 1440 - market.ahead_of_utc + minute) * 60'000; };
    for (Stamp date = first_date; date <= month_end + 11; ++date) {
        if (weekday(date) > 4 || (date == named && !traded)) continue;
        // Behind a weekend the night lies on Friday's evening.
        const auto opens = at(nights && weekday(date) == 0 ? date - 2 : date,
                              (nights ? market.night : market.day).first);
        const auto price = static_cast<double>(rows.size() + 100);
        rows.push_back({price, price, price, price, 1, opens});
        if (date != named) list.emplace_back(opens, at(date, market.day.second));
    }
    Script script(market, asked, ahead);
    bool ready = script.add_session_holiday(number(named));
    if (told == Told::own_hours) ready = ready && script.add_session_correction(number(named), market.own_hours);
    if (told == Told::all_days) ready = ready && script.set_symbol_calendar(list);
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const std::string day = named == month_end ? "2031-03-31" : named == friday ? "2031-02-07" : "2031-02-05";
    const std::string name = std::string("[") + market.hours + ", rows of days, \"" + asked
        + (ahead ? "\" with lookahead" : "\"") + ", told of " + told_names[static_cast<int>(told)] + ", " + day
        + (traded ? " has a row] " : " has none] ");
    if (!ready || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << "'" << script.last_error() << "'\n";
        return false;
    }
    const bool ends = (asked == "1W" && named == friday) || (asked == "1M" && named == month_end);
    return says_once(script, ends && ahead && traded && told == Told::a_day_off,
                     "{\"days\":1,\"first_day\":\"" + day + "\",", name);
}

// Several days are asked for: by a request, by the chart that the run makes of the rows, or by both. The date's own bar
// can have the stamp of its opening, its date, or a stamp in the evening, as where nobody trades earlier. The exchange
// can also count that trading for the next day. Then its one bar for both opens with it, and the run stays silent. So
// it does where a midnight cuts the file inside the sessions: each date has a bar then, for the next day's evening.
// An evening behind the usual close is no day of the count without hours of its own, and gives no warning either.
enum class File { at_openings, by_date, in_the_evening, behind_the_close, with_the_next_day, cut_at_midnight,
                  without_it };
constexpr const char* file_names[]{"a bar at each opening", "a bar by date", "its bar in the evening",
                                   "its bar behind the close", "one bar with the next day", "days cut at midnight",
                                   "no bar"};

bool check_several_days(const Market& market, const char* asked, const char* chart, File file,
                        Told told = Told::a_day_off) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::set<Stamp> by_clock;  // the dates with trading
    const bool nights = market.night.second != 0;
    const auto at = [&](Stamp minute) { return (minute - market.ahead_of_utc) * 60'000; };
    const auto put = [&](Stamp stamp) {
        const auto price = static_cast<double>(rows.size() + 100);
        rows.push_back({price, price, price, price, 1, stamp});
    };
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (weekday(date) > 4) continue;
        // Behind a weekend a night apart lies on Friday's evening.
        const Stamp night = nights && weekday(date) == 0 ? date - 2 : date;
        const Stamp opens = night * 1440 + (nights ? market.night : market.day).first;
        const Stamp closes = date * 1440 + market.day.second;
        const bool off = date == wednesday;
        if (!off) {
            list.emplace_back(at(opens), at(closes));
            const std::pair<Stamp, Stamp> parts[]{{opens, nights ? night * 1440 + market.night.second : closes},
                                                  {closes - 1, closes}};
            for (const auto& [from, until] : parts)
                for (Stamp day = from / 1440; day <= (until - 1) / 1440; ++day) by_clock.insert(day);
        }
        if (file == File::cut_at_midnight || (off && file == File::without_it)) continue;
        // The bar for both comes where the day off opens.
        if (date == wednesday + 1 && file == File::with_the_next_day) continue;
        put(at(file == File::by_date ? date * 1440
               : off && file == File::in_the_evening ? closes - 60
               : off && file == File::behind_the_close ? closes + 120 : opens));
    }
    if (file == File::cut_at_midnight)
        for (const Stamp date : by_clock) put(at(date * 1440));
    Script script(market, asked, false);
    bool ready = script.add_session_holiday(number(wednesday));
    if (told == Told::own_hours) ready = ready && script.add_session_correction(number(wednesday), market.own_hours);
    if (told == Told::all_days) ready = ready && script.set_symbol_calendar(list);
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    const std::string name = std::string("[") + market.hours + ", rows of days, \"" + asked + "\" on a chart of \""
        + chart + "\", told of " + told_names[static_cast<int>(told)] + ", " + file_names[static_cast<int>(file)]
        + "] ";
    if (!ready || !script.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << "'" << script.last_error() << "'\n";
        return false;
    }
    const bool own_bar = file == File::at_openings || file == File::by_date || file == File::in_the_evening;
    return says_once(script, own_bar && told == Told::a_day_off, "{\"days\":1,\"first_day\":\"2031-02-05\",", name,
                     "give the date its hours in session_corrections then");
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int minutes : {15, 60}) {
            for (const char* asked : {"1D", "1W", "240"})
                for (const Traded traded : {Traded::whole, Traded::ends_early, Traded::opens_late, Traded::with_a_pause,
                                            Traded::not_at_all})
                    ok &= check(market, minutes, asked, traded, Told::a_day_off);
            for (const Told told : {Told::two_days_off, Told::own_hours, Told::all_days})
                ok &= check(market, minutes, "1D", Traded::whole, told);
            for (const bool on_file : {false, true})
                ok &= check(market, minutes, "1D", Traded::whole, Told::a_day_off, monday, on_file);
        }
    for (const Market& market : markets) {
        for (const Stamp named : {friday, wednesday, month_end})
            for (const char* asked : {"1D", "1W", "1M"})
                for (const bool traded : {true, false})
                    ok &= check_days(market, named, asked, true, traded, Told::a_day_off);
        ok &= check_days(market, friday, "1W", false, true, Told::a_day_off);
        for (const Told told : {Told::own_hours, Told::all_days})
            ok &= check_days(market, friday, "1W", true, true, told);
    }
    // The last one names the evening of each Monday by itself.
    const Market several_days[]{markets[0], markets[1], markets[2],
                                {"1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2", "Etc/GMT-8", 480, {-540, 300},
                                 {525, 825}, "0845-1100"}};
    for (const Market& market : several_days) {
        const bool within_a_date = &market == several_days;
        for (const File file : {File::at_openings, File::by_date, File::without_it})
            ok &= check_several_days(market, "2D", "1D", file);
        for (const char* asked : {"1D", "2D"}) ok &= check_several_days(market, asked, "3D", File::at_openings);
        for (const File file : {File::in_the_evening, File::behind_the_close})
            if (within_a_date) ok &= check_several_days(market, "3D", "1D", file);
        if (!within_a_date) ok &= check_several_days(market, "2D", "1D", File::with_the_next_day);
        if (!within_a_date && &market != several_days + 2)
            ok &= check_several_days(market, "2D", "1D", File::cut_at_midnight);
        for (const Told told : {Told::own_hours, Told::all_days})
            ok &= check_several_days(market, "2D", "1D", File::at_openings, told);
    }
    return ok ? 0 : 1;
}
