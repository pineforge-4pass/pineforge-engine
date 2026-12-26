#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours such as 1500-0500,0845-1345 have a night apart from the day. It lies on the evening of the date before, and
// that of a Monday on Friday's. A file can stamp the weeks or the months of another symbol with their first date alone,
// at midnight, inside that night or in the pause behind it. With lookahead a request shows each of them from its stamp
// on. Behind a day off that night may not have traded. "If that evening belongs to a day off, nothing may have traded
// in it, and the script sees the next day before its first trade" (docs/pages/mtf.md). For the days of that symbol the
// run says so. It does so, too, for a week or a month that begins with such a day: `other_symbol_beside_unlisted_day`
// (docs/pages/report-schema.md).
//
// The end of the bar in front tells of the day off. So the run is silent if that end is made up from its stamp, and if
// the bar has a time of its own for its opening. It is silent, too, if it knows the day off, by its date or from the
// list of all trading days, and if no chart bar opens in that time.
//
// The dates are made up. The k-th week or month of the other symbol opens at the price k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char *zone = "Etc/GMT-8", *other = "TEST:OTHER";
constexpr const char *with_a_night = "1500-0500,0845-1345", *named_days = "1500-0500,0845-1345:23456";
constexpr const char *by_day = "0845-1345", *always = "24x7", *mornings = "0900-1200";
constexpr int opens = 525, closes = 825, evening = 900, whole_day = 1440;  // in minutes
// Date 0 is Monday, 1 January 2029, and the last one the end of February, a Wednesday. The zone lies eight hours ahead
// of UTC.
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int february = 31, last_date = 58;
constexpr Stamp at(int date, int minutes) {
    return ((first_date + date) * whole_day + minutes - 480) * Stamp{60'000};
}
constexpr bool weekday(int date) { return date % 7 < 5; }

struct Row {
    const char* name;
    const char* first_day = nullptr;  // the day off that the run names, if any
    int shows = -1;                   // from which minute of the first date of the second bar on it shows, if asked
    char unit = 'W';
    int off = 4;                      // the date without a trade of the other symbol, the last one of the first bar
    int stamped = 0;                  // the minute of its first date at which each bar is stamped
    const char* hours = with_a_night;
    const char* chart = always;
    bool days_on_file = false, told = false, listed = false, lookahead = true;
    bool own_ends = true;             // else each bar ends whole days behind its stamp
};

struct Script final : source::PineStrategyHost {
    const Row& row;
    int calculated = 0;
    Stamp second_shows = 0;  // the first chart bar on which the script sees the second bar

    explicit Script(const Row& played) : row(played) {
        set_syminfo_timezone(zone);
        set_syminfo_session(row.chart);
        configure_pine_strategy(source::PineStrategyConfig{});
    }

private:
    double price_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(1, std::string(other), std::string(1, row.unit), input_tf_, row.lookahead, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { price_ = bar.open; }
    void on_source_bar(const Bar& bar) override {
        if (price_ >= 2 && !second_shows) second_shows = bar.timestamp;
        ++calculated;
    }
};

// What the run says of it, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "other_symbol_beside_unlisted_day") out += warning.dump();
    return out;
}

bool check(const Row& row) {
    const auto trades = [&](int date) { return weekday(date) && date != row.off; };
    const bool all_day = row.chart == always;
    std::vector<Bar> chart, days, bars;
    std::vector<Stamp> day_ends, bar_ends;
    std::string listed;
    for (int date = 0; date <= last_date; ++date) {
        const int from = all_day ? 0 : 540, until = all_day ? whole_day : 720;
        for (int minutes = from; minutes < until && (all_day || weekday(date)); minutes += 60)
            chart.push_back({1, 1, 1, 1, 1, at(date, minutes)});
        if (!trades(date)) continue;
        const double week = date / 7 + 1;  // each day of it trades at its price
        days.push_back({week, week, week, week, 1, at(date, row.stamped)});
        day_ends.push_back(at(date, closes));
        // Its night lies on the evening of the date before, unless that one was off.
        const int before = date % 7 ? date - 1 : date - 3;
        const auto opened = before == row.off ? at(date, opens) : at(before, evening);
        listed += (listed.empty() ? "" : "\n") + std::to_string(opened) + ',' + std::to_string(at(date, closes));
    }
    const auto add = [&](int first, int last) {
        while (!trades(last)) --last;
        const auto price = static_cast<double>(bars.size() + 1);
        bars.push_back({price, price, price, price, 1, at(first, row.stamped)});
        bar_ends.push_back(row.own_ends ? at(last, closes) : at(last + 1, row.stamped));
    };
    if (row.unit == 'M') {
        add(0, february - 1);
        add(february, last_date);
    } else {
        for (int first = 0; first + 4 <= last_date; first += 7) add(first, first + 4);
    }
    const auto count = [](const auto& some) { return static_cast<int>(some.size()); };
    Script script(row);
    const bool taken = script.set_symbol_facts(other, "timezone", zone)
        && script.set_symbol_facts(other, "session", row.hours) && script.set_symbol_facts(other, "type", "futures")
        && (!row.told || script.set_symbol_facts(other, "session_holidays", "20290105"))
        && (!row.listed || script.set_symbol_facts(other, "session_calendar", listed))
        && (!row.days_on_file || script.set_symbol_feed(other, "1D", days.data(), day_ends.data(), count(days)))
        && script.set_symbol_feed(other, std::string("1") + row.unit, bars.data(), bar_ends.data(), count(bars));
    if (taken) script.run(chart.data(), count(chart), "60", "60");
    if (!taken || !script.last_error().empty() || script.calculated != count(chart)) {
        std::cerr << "NOT COMPARED [" << row.name << "]: expected " << count(chart) << " calculations, got "
                  << script.calculated << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // expectation corrected: "that symbol's days off" -> all of them, also those ahead of its data, because beside a
    // named one every other weekday counts as a trading day, and its first week and month begin with them.
    const auto expected = !row.first_day ? std::string()
        : R"({"args":{"days":1,"first_day":")" + std::string(row.first_day)
            + R"(","hint":"On these days the other symbol's hours are open, but its file has no trades, and nobody)"
              " told the run of a day off. With lookahead the script can see the week, the month or the several days"
              " behind them too early: they open at their stamp, and the night ahead of their first day may not have"
              " traded. Name all days off of that symbol in its own session_holidays, also those of the same year ahead"
              " of its first bar, such as 1 January, or give it the list of all its"
              R"( trading days as session_calendar.","symbol":")" + other
            + R"("},"code":"other_symbol_beside_unlisted_day"})";
    if (const auto got = told_by(script); got != expected) {
        ok = false;
        std::cerr << "FAIL [" << row.name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
                  << (got.empty() ? "nothing" : got) << '\n';
    }
    const int second = row.unit == 'M' ? february : 7;
    if (row.shows >= 0 && script.second_shows != at(second, row.shows)) {
        ok = false;
        std::cerr << "FAIL [" << row.name << "]: expected the second bar from minute " << row.shows
                  << " of its first date on, got it " << (script.second_shows - at(second, row.shows)) / 60'000
                  << " minutes behind that\n";
    }
    return ok;
}

std::vector<Row> rows() {
    std::vector<Row> all;
    all.push_back({"a Friday off", "2029-01-05", 0});
    all.push_back({"a Friday off, hours that name their days", "2029-01-05", 0});
    all.back().hours = named_days;
    all.push_back({"a Friday off, the days beside the weeks", "2029-01-05", 0});
    all.back().days_on_file = true;
    all.push_back({"the last day of a month off", "2029-01-31", 0, 'M', february - 1});
    // Midnight in UTC lies in the pause behind that night.
    all.push_back({"the last day of a month off, the midnight of UTC", "2029-01-31", 480, 'M', february - 1, 480});

    all.push_back({"no day off"});
    all.back().off = -1;
    all.push_back({"the day off is told"});
    all.back().told = true;
    all.push_back({"all trading days are listed"});
    all.back().listed = true;
    all.push_back({"ends that are made up from the stamps"});
    all.back().own_ends = false;
    all.push_back({"stamped at an hour of its own"});
    all.back().stamped = evening - 3 * whole_day;
    all.push_back({"hours without a night"});
    all.back().hours = by_day;
    all.push_back({"a chart that opens behind the day's opening"});
    all.back().chart = mornings;
    all.push_back({"without lookahead"});
    all.back().lookahead = false;
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows()) ok = check(row) && ok;
    return ok ? 0 : 1;
}
