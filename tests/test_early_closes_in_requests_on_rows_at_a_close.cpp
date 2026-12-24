#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A file can stamp each daily bar where its day ends, as a share's at 16:00, and at 13:00 where the day closes early.
// "A share's bar stamped at 16:00 is that of the day which ends there" (docs/pages/mtf.md), so the one at 13:00 is the
// whole short day, and no trade behind an early close. A request loses none of them and isn't cut in two there, nor in
// front of a Saturday that trades: two months are one bar, with lookahead and without it the same one, and it opens no
// earlier than its first day. Three days are three bars each time, for they are counted "for the next date that trades"
// (the same page). It is so on a chart of days and on one of weeks, whether a list of all trading days names the early
// closes, or an entry for the date, or both. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp local(Stamp date, int minutes) { return (date * 1440 + minutes) * minute; }

// The first of March is a Saturday, so the bar of Friday, 28 February, is the one in front of the two months. The rows
// begin with a Monday, and the second two months end within them.
constexpr Stamp first = on(2, 3), last = on(7, 11), saturday = on(3, 22);
constexpr int opens = 570, closes = 960, closes_early = 780;
struct ShortDay {
    Stamp date;
    int name;
};
// One inside a period, and the last day of one.
constexpr ShortDay short_days[]{{on(3, 19), 20310319}, {on(4, 30), 20310430}};

enum Told { listed, listed_with_a_saturday, by_entry, by_entry_and_listed };
constexpr const char* told_names[]{"early closes on the list", "a Saturday on the list", "early closes by entry",
                                   "early closes by entry and on the list"};

struct Held {
    int first = 0, last = 0, days = 0;
    Stamp opened = 0;
};
std::string words(const Held& bar) {
    return "the days " + std::to_string(bar.first) + " to " + std::to_string(bar.last) + ", " + std::to_string(bar.days)
        + " of them, opened at " + std::to_string(bar.opened / minute);
}

struct Reader final : source::PineStrategyHost {
    std::vector<Held> two_months, ahead, three_days;  // `ahead`: two months with lookahead

    Reader() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2M", input_tf_, false, false);
        register_security_eval(1, "2M", input_tf_, true, false);
        register_security_eval(2, "3D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const Held held{static_cast<int>(bar.open), static_cast<int>(bar.close), static_cast<int>(bar.volume),
                        bar.timestamp};
        if (id == 1 && !ahead.empty() && ahead.back().first == held.first) ahead.back() = held;
        else if (id == 1) ahead.push_back(held);
        else if (complete) (id ? three_days : two_months).push_back(held);
    }
    void on_source_bar(const Bar&) override {}
};

bool check(Told told, const char* chart) {
    const auto short_day = [&](Stamp date) {
        return told != listed_with_a_saturday && std::any_of(std::begin(short_days), std::end(short_days),
                                                             [&](const ShortDay& day) { return day.date == date; });
    };
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = on(1, 1); date <= on(12, 31); ++date) {
        if ((date + 3) % 7 > 4 && !(told == listed_with_a_saturday && date == saturday)) continue;
        list.emplace_back(local(date, opens), local(date, short_day(date) ? closes_early : closes));
        if (date < first || date > last) continue;
        const auto number = static_cast<double>(rows.size() + 1);
        rows.push_back({number, number, number, number, 1, list.back().second});
    }

    Reader reader;
    bool taken = true;
    if (told == by_entry || told == by_entry_and_listed)
        for (const ShortDay& day : short_days) taken = reader.add_session_correction(day.name, "0930-1300") && taken;
    if (told != by_entry) taken = reader.set_symbol_calendar(list) && taken;
    if (taken) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    const auto name = std::string(told_names[told]) + ", a chart of " + chart;
    if (!taken || reader.last_run_status() || !reader.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run without an error, got '" << reader.last_error()
                  << "'\n";
        return false;
    }

    bool ok = true;
    const auto fails = [&](const char* asked, const std::string& expected, const std::string& got) {
        std::cerr << "FAIL " << name << ", \"" << asked << "\": expected " << expected << ", got " << got << '\n';
        ok = false;
    };
    // Each bar goes on where the one before has ended, with all of its days, and opens on its first day or behind it.
    const auto follows = [&](const std::vector<Held>& bars, std::size_t at) {
        constexpr Stamp day = 1440 * minute;
        const auto& bar = bars[at];
        const Stamp midnight = rows[static_cast<std::size_t>(bar.first) - 1].timestamp / day * day;
        return bar.days == bar.last - bar.first + 1 && bar.opened >= midnight
            && (at == 0 || bar.first == bars[at - 1].last + 1);
    };
    const auto& months = reader.two_months;
    if (months.size() != 2) fails("2M", "2 whole bars", std::to_string(months.size()));
    for (std::size_t at = 0; at < months.size() && ok; ++at) {
        if (!follows(months, at)) fails("2M", "a bar with all days from its first one on", words(months[at]));
        const Held other = at < reader.ahead.size() ? reader.ahead[at] : Held{};
        if (other.first != months[at].first || other.last != months[at].last)
            fails("2M", "the bar that shows with lookahead, " + words(other), words(months[at]));
    }
    // Up to two days can lie in front of the first whole bar, and as many behind the last one.
    const auto& days = reader.three_days;
    if (days.size() < (rows.size() - 4) / 3)
        fails("3D", "at least " + std::to_string((rows.size() - 4) / 3) + " bars", std::to_string(days.size()));
    for (std::size_t at = 0; at < days.size(); ++at) {
        if (days[at].days == 3 && follows(days, at)) continue;
        fails("3D", "three days behind the ones before", words(days[at]));
        break;
    }
    return ok;
}

// The short day can be any day of the file, also one of its first ones. Told by an entry it moves no day into another
// bar: each request shows the days that it shows where that day has its usual hours.
struct Ask {
    const char* timeframe;
    bool ahead;
};
constexpr Ask asks[]{{"2W", false}, {"2W", true}, {"2M", false}, {"2M", true}, {"3M", false}, {"3M", true}};

struct Longer final : source::PineStrategyHost {
    std::vector<Held> bars[std::size(asks)];

    Longer() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asks); ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        const Held held{static_cast<int>(bar.open), static_cast<int>(bar.close), static_cast<int>(bar.volume),
                        bar.timestamp};
        if (!complete && !asks[at].ahead) return;
        if (!bars[at].empty() && bars[at].back().first == held.first) bars[at].back() = held;
        else bars[at].push_back(held);
    }
    void on_source_bar(const Bar&) override {}
};

// What each request shows of a file that begins on `begins`, with one short day or, for 0, with none.
std::vector<std::string> shown(Stamp begins, const char* chart, Stamp short_day) {
    std::vector<Bar> rows;
    for (Stamp date = begins; date <= last; ++date) {
        if ((date + 3) % 7 > 4) continue;
        const auto number = static_cast<double>(rows.size() + 1);
        rows.push_back({number, number, number, number, 1, local(date, date == short_day ? closes_early : closes)});
    }
    Longer reader;
    const auto day = native_calendar::native_civil_date(short_day);
    if (!short_day || reader.add_session_correction(
            static_cast<std::int32_t>(day.year * 10000 + day.month * 100 + day.day), "0930-1300"))
        reader.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    std::vector<std::string> texts;
    for (const auto& bars : reader.bars) {
        texts.push_back(reader.last_error());
        for (const Held& bar : bars)
            texts.back() += " " + std::to_string(bar.first) + "-" + std::to_string(bar.last) + "("
                + std::to_string(bar.days) + ")";
    }
    return texts;
}

bool check_each_date(Stamp begins, const char* chart) {
    const auto usual = shown(begins, chart, 0);
    std::vector<int> wrong(std::size(asks), 0);
    bool ok = true;
    for (Stamp date = begins; date <= on(5, 30); ++date) {
        if ((date + 3) % 7 > 4) continue;
        const auto got = shown(begins, chart, date);
        for (std::size_t i = 0; i < std::size(asks); ++i) {
            if (got[i] == usual[i] && !got[i].empty()) continue;
            ok = false;
            if (wrong[i]++) continue;
            const auto day = native_calendar::native_civil_date(date);
            std::cerr << "FAIL a file from day " << begins - on(1, 1) + 1 << " of the year on, a chart of " << chart
                      << ", \"" << asks[i].timeframe << "\"" << (asks[i].ahead ? " with lookahead" : "")
                      << ", an early close by entry on " << day.month << '-' << day.day << ": expected the bars"
                      << usual[i] << ", got" << got[i] << '\n';
        }
    }
    for (std::size_t i = 0; i < std::size(asks); ++i)
        if (wrong[i] > 1)
            std::cerr << "     and the same on " << wrong[i] - 1 << " more dates for \"" << asks[i].timeframe << "\""
                      << (asks[i].ahead ? " with lookahead" : "") << '\n';
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Told told : {listed, listed_with_a_saturday, by_entry, by_entry_and_listed})
        for (const char* chart : {"1D", "1W"}) ok &= check(told, chart);
    // The first Monday of the year, and a Wednesday in the middle of a month, of two months and of three.
    for (const Stamp begins : {on(1, 6), on(2, 12)})
        for (const char* chart : {"1D", "1W"}) ok &= check_each_date(begins, chart);
    return ok ? 0 : 1;
}
