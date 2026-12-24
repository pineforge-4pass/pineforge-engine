#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A Saturday that the hours leave out can trade. Then "the date is a day like the others", and "its week and
// month hold its bars" (docs/pages/mtf.md). On a chart of days a week and a month end with their last trading
// day. So these end with the Saturday, and so do two weeks if it lies in the second one:
//
//   time_close("W")   time_close("2W")   time_close("M")
//
// Recorded on TradingView on a chart of days, around four weekend days that traded beside 0915-1530: every bar of the
// week names the close of that day, from Monday on, and so does every bar of a month that ends with it. A month that
// begins with one opens with it. The steps one bar and one period ahead, a requested week and month and
// timeframe.change go by the same dates (recorded() below has all of these cells).
//
// The exchange has told of such a day ahead. A run over history sees it by its rows, also where nobody told the run. A
// live run that nobody told learns of it with the day's own bar, so on the bars before that the week ends on Friday.
//
// A step of a week ahead starts from that end: time("W", timeframe_bars_back = -1) on the Saturday's bar is the Monday
// behind it, and so it is with bars_back = 1 on Monday's bar.
//
// A row on Friday's evening alone shows no such date where a night stands in front of the day: it can be Monday's. So
// without a Saturday that trades the week ends on Friday there, as in 1.16.0, also where a U joins the night and the
// day and the hours name no days (ends_on_friday() below). The markets of these two parts and their dates are made up,
// and so are all prices.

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

enum Way { joined, own, live, dated };
constexpr const char* ways[]{"days made of shorter rows", "daily bars", "live, days made of shorter rows",
                             "daily bars stamped at midnight"};

struct Look {
    Time week, weeks, month, next_week, next_week_from_before, bar;
};

struct Reader final : source::PineStrategyHost {
    std::vector<Look> looks;

    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        const auto close = [&](const char* timeframe) {
            return pine_time_close(now, timeframe, "", "", session_timeframe(), syminfo_.timezone, syminfo_.session);
        };
        looks.push_back({close("W"), close("2W"), close("M"), pine_time_offset(now, 0, "W", "", "", -1, false),
                         pine_time_offset(now, 1, "W", "", "", -1, false), now});
    }
};

// Whether the run took all rows. A live one goes on with the row behind the first `known` ones.
bool play(source::PineStrategyHost& host, const std::vector<Bar>& rows, const char* input, Way way, std::size_t known) {
    if (way != live) {
        host.run(rows.data(), static_cast<int>(rows.size()), input, "1D");
        return true;
    }
    bool taken = host.stream_begin(rows.data(), static_cast<int>(known), input, "1D");
    for (auto i = known; taken && i < rows.size(); ++i)
        taken = host.stream_advance_time(rows[i].timestamp) && host.stream_push_bar(rows[i]);
    return taken;
}

bool check(const Market& market, bool named, Way way) {
    std::vector<Bar> rows;
    std::vector<Time> dates;  // of each chart bar
    std::size_t known = 0;    // the rows from which a live run begins, on a Thursday
    for (Time date = first; date <= last; ++date) {
        if (!trades(date)) continue;
        if (date == august(15)) known = rows.size();
        const double price = 100 + static_cast<double>(dates.size());
        dates.push_back(date);
        if (way == own || way == dated) {
            rows.push_back({price, price, price, price, 1, way == own ? market.opening(date) : date * 1440 * minute});
            continue;
        }
        for (int at = market.opens; at < market.closes; at += 30)
            if (at < market.stops || at >= market.on)
                rows.push_back({price, price, price, price, 1, (date * 1440 + at) * minute});
    }

    const std::string hours = std::string(market.hours) + (named ? ":23456" : "");
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(hours);
    reader.set_syminfo_type("futures");
    const bool taken = play(reader, rows, way == own || way == dated ? "1D" : "30", way, known);
    const auto& looks = reader.looks;
    const std::string name = hours + ", " + ways[way];
    // Live no row follows the last bar yet.
    if (!taken || !reader.last_error().empty() || looks.size() > dates.size()
        || looks.size() + (way == live ? 1 : 0) < dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " chart bars without an error, got "
                  << looks.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }

    // The last trading date of the week from `begins` on, as the bar of `date` knows it.
    // expectation corrected: Friday's close -> the Saturday's close on the bars before it over history, because it is
    // recorded on TradingView that every bar of such a week and month names it (recorded() below).
    const auto week_end = [&](Time begins, Time date) {
        const auto saturday = begins + 5;
        return trades(saturday) && (way != live || saturday <= date) ? saturday : begins + 4;
    };
    // Two weeks are counted from the year's first Monday, the 7th of January: 31 weeks before the 12th of August.
    const auto weeks_end = [&](Time date) {
        const bool second = (monday(date) - august(12)) % 14 == 0;
        return week_end(monday(date) + (second ? 0 : 7), date);
    };
    // The last weekdays are the 30th of August, a Friday, and the 30th of September, a Monday.
    const auto month_end = [&](Time date) {
        return date > august(31) ? august(61) : way != live || date == august(31) ? august(31) : august(30);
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
    compare("time_close(\"W\")", &Look::week,
            [&](Index i) { return market.closing(week_end(monday(dates[i]), dates[i])); });
    compare("time_close(\"2W\")", &Look::weeks, [&](Index i) { return market.closing(weeks_end(dates[i])); });
    compare("time_close(\"M\")", &Look::month, [&](Index i) { return market.closing(month_end(dates[i])); });
    compare("time(\"W\") one week ahead", &Look::next_week,
            [&](Index i) { return market.opening(monday(dates[i]) + 7); });
    compare("time(\"W\") one bar back and one week ahead", &Look::next_week_from_before,
            [&](Index i) { return i ? market.opening(monday(dates[i - 1]) + 7) : na<Time>(); });
    return ok;
}

// On a chart of two days a bar can open with such a Saturday. It ends its own week there, too, two weeks where it lies
// in the second one, and August with the 31st. The year has 154 weekdays up to the 4th of August, so the 5th begins a
// pair of dates, and so does each of the three Saturdays.
bool two_days_from_a_saturday(const Market& market, bool named) {
    std::vector<Bar> rows;
    for (Time date = first; date <= last; ++date)
        for (int at = market.opens; trades(date) && at < market.closes; at += 30)
            if (at < market.stops || at >= market.on)
                rows.push_back({100, 100, 100, 100, 1, (date * 1440 + at) * minute});
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(std::string(market.hours) + (named ? ":23456" : ""));
    reader.set_syminfo_type("futures");
    reader.run(rows.data(), static_cast<int>(rows.size()), "30", "2D");
    const std::string name = std::string(market.hours) + (named ? ":23456" : "") + ", a chart of two days";
    bool ok = reader.last_error().empty();
    if (!ok) std::cerr << "NOT COMPARED " << name << ": expected no error, got '" << reader.last_error() << "'\n";
    for (const int saturday : {17, 24, 31}) {
        const auto date = august(saturday);
        const auto look = std::find_if(reader.looks.begin(), reader.looks.end(),
            [&](const Look& one) { return one.bar == market.opening(date); });
        if (look == reader.looks.end()) {
            std::cerr << "NOT COMPARED " << name << ": expected a chart bar at " << market.opening(date) << '\n';
            ok = false;
            continue;
        }
        const auto ends = [&](const char* timeframe, Time got) {
            if (got == market.closing(date)) return;
            std::cerr << "FAIL " << name << ", time_close(\"" << timeframe << "\") on the bar that opens with August "
                      << saturday << ": expected " << market.closing(date) << ", got " << got << '\n';
            ok = false;
        };
        ends("W", look->week);
        if (saturday != 24) ends("2W", look->weeks);
        if (saturday == 31) ends("M", look->month);
    }
    return ok;
}

// The night opens on the evening of the last trading date, Monday's on Friday, and no Saturday trades. The bars of
// Tuesday to Friday open on the evening before by any reading.
bool ends_on_friday(Way way) {
    const Market night{"1500-0500U0845-1345", 900, 1740}, day{"", 525, 825};
    std::vector<Bar> rows;
    std::vector<Time> dates;  // from Tuesday to Friday
    for (Time date = first; date <= last; ++date) {
        if (weekday(date) > 4) continue;
        if (weekday(date)) dates.push_back(date);
        const double price = 100 + static_cast<double>(rows.size());
        const auto trade = [&](Time on, const Market& part) {
            for (int at = part.opens; at < part.closes; at += 60)
                rows.push_back({price, price, price, price, 1, (on * 1440 + at) * minute});
        };
        const auto before = weekday(date) ? date - 1 : date - 3;
        if (way == own) {
            rows.push_back({price, price, price, price, 1, night.opening(before)});
            continue;
        }
        trade(before, night);
        trade(date, day);
    }
    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(night.hours);
    reader.set_syminfo_type("futures");
    play(reader, rows, way == own ? "1D" : "60", way, 0);
    const std::string name = std::string(night.hours) + ", " + ways[way];
    bool ok = reader.last_error().empty();
    if (!ok) std::cerr << "NOT COMPARED " << name << ": expected no error, got '" << reader.last_error() << "'\n";
    for (const Time date : dates) {
        const auto look = std::find_if(reader.looks.begin(), reader.looks.end(),
            [&](const Look& one) { return one.bar == night.opening(date - 1); });
        if (look == reader.looks.end()) {
            std::cerr << "NOT COMPARED " << name << ": expected a chart bar at " << night.opening(date - 1) << '\n';
            ok = false;
            continue;
        }
        const bool second = (monday(date) - august(12)) % 14 == 0;
        const Time ends[]{monday(date) + 4, monday(date) + (second ? 4 : 11), august(date > august(30) ? 61 : 30)};
        const Time got[]{look->week, look->weeks, look->month};
        for (std::size_t i = 0; i < std::size(ends); ++i) {
            if (got[i] == day.closing(ends[i])) continue;
            std::cerr << "FAIL " << name << ", time_close(\"" << (i ? i > 1 ? "M" : "2W" : "W") << "\") on the bar of "
                      << look->bar << ": expected " << day.closing(ends[i]) << ", got " << got[i] << '\n';
            ok = false;
        }
    }
    return ok;
}

// The recorded weekends. The dates are written as 20150228, the hours are minutes from midnight.
constexpr int opens = 555, closes = 930;
struct Weekend {
    const char* name;
    int from, until;        // the first date with rows and the last one
    int begins, ends;       // the first recorded bar and the last one
    int extra;              // the weekend day that trades
    int opens, closes;      // and its hours
    std::vector<int> off;   // the days off, of which the run is told
};
const std::vector<Weekend> weekends{
    {"a Saturday ends its week and its month", 20150101, 20150327, 20150219, 20150309, 20150228, opens, closes,
     {20150126, 20150306}},
    {"a Saturday ends its week and begins its month", 20191202, 20200313, 20200123, 20200210, 20200201, opens, closes,
     {20191225}},
    {"a Sunday ends its week and begins its month", 20251201, 20260313, 20260123, 20260210, 20260201, opens, closes,
     {20251225, 20260126, 20260331}},
    {"a Sunday trades by evening hours of its own", 20230901, 20231222, 20231103, 20231121, 20231112, 1095, 1185,
     {20231002, 20231114, 20231127, 20231225}}};

constexpr Time on(int date) {
    return native_calendar::native_civil_days(date / 10000, date / 100 % 100, date % 100);
}

struct Day {
    Time date;
    int opens, closes;
};

// The trading dates up to some months behind the rows, with or without the weekend day.
std::vector<Day> days_of(const Weekend& weekend, bool with_extra) {
    std::vector<Day> days;
    for (Time date = on(weekend.from); date < on(weekend.until) + 80; ++date) {
        const bool at_weekend = (date % 7 + 4) % 7 % 6 == 0;  // 1970 began on a Thursday
        const bool off = std::any_of(weekend.off.begin(), weekend.off.end(), [&](int one) { return on(one) == date; });
        if (date == on(weekend.extra)) {
            if (with_extra) days.push_back({date, weekend.opens, weekend.closes});
        } else if (!at_weekend && !off) {
            days.push_back({date, opens, closes});
        }
    }
    return days;
}

constexpr std::array<const char*, 3> units{"D", "W", "M"};
// The number of the day, the week or the month of a date.
Time number_of(std::size_t unit, Time date) {
    if (unit < 2) return unit ? (date + 3) / 7 : date;
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month;
}

// What a bar reads, in this order.
std::vector<std::string> cell_names(bool requests) {
    std::vector<std::string> names{"time", "time_close"};
    const auto both = [&](const std::string& what) {
        names.push_back("time of " + what);
        names.push_back("time_close of " + what);
    };
    for (const std::string unit : units)
        for (const char* step : {"", ", one bar ahead", ", one period ahead"}) both('"' + unit + '"' + step);
    for (const char* unit : {"W", "M"}) names.push_back(std::string("timeframe.change of \"") + unit + '"');
    if (requests)
        for (const char* unit : {"W", "M"})
            for (const char* ahead : {" with lookahead", " without it"})
                both(std::string("a requested \"") + unit + '"' + ahead);
    return names;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Time>> bars;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const char* unit : {"W", "M"})
            for (const bool ahead : {true, false}) register_security_eval(id++, unit, input_tf_, ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete && id % 2) return;  // without lookahead only a bar that is over counts
        const auto at = static_cast<std::size_t>(2 * id);
        requested_[at] = bar.timestamp;
        requested_[at + 1] = time_close();
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto now = bar.timestamp;
        std::vector<Time> cells{now, time_close()};
        for (const std::string unit : units) {
            cells.push_back(pine_time(now, unit, "", "", session_timeframe(), zone, hours));
            cells.push_back(pine_time_close(now, unit, "", "", session_timeframe(), zone, hours));
            for (const bool by_bar : {true, false})
                for (const bool close : {false, true})
                    cells.push_back(pine_time_offset(now, by_bar ? -1 : 0, unit, "", "", by_bar ? 0 : -1, close));
        }
        for (const char* unit : {"W", "M"})
            cells.push_back(!bars.empty() && tf_change(before_, now, unit, zone, hours));
        cells.insert(cells.end(), requested_.begin(), requested_.end());
        bars.push_back(std::move(cells));
        before_ = now;
    }

private:
    Time before_ = 0;
    std::array<Time, 8> requested_{};
};

// The same cells by the recorded calendar, for the bar of the day at `i`.
std::vector<Time> cells_of(const std::vector<Day>& days, std::size_t i, bool requests) {
    std::vector<Time> cells;
    const auto same = [&](std::size_t unit, std::size_t a, std::size_t b) {
        return number_of(unit, days[a].date) == number_of(unit, days[b].date);
    };
    const auto first_of = [&](std::size_t unit, std::size_t at) {
        while (at > 0 && same(unit, at - 1, at)) --at;
        return at;
    };
    const auto last_of = [&](std::size_t unit, std::size_t at) {
        while (at + 1 < days.size() && same(unit, at, at + 1)) ++at;
        return at;
    };
    const auto add = [&](std::size_t unit, std::size_t at) {
        const Day &from = days[first_of(unit, at)], &to = days[last_of(unit, at)];
        cells.push_back((from.date * 1440 + from.opens) * minute);
        cells.push_back((to.date * 1440 + to.closes) * minute);
    };
    add(0, i);
    for (std::size_t unit = 0; unit < units.size(); ++unit)
        for (const auto at : {i, i + 1, last_of(unit, i) + 1}) add(unit, at);
    for (const std::size_t unit : {1, 2}) cells.push_back(!same(unit, i - 1, i));
    if (requests)
        for (const std::size_t unit : {1, 2}) {
            add(unit, i);
            add(unit, last_of(unit, i) == i ? i : first_of(unit, i) - 1);
        }
    return cells;
}

std::string told(Time ms) {
    if (is_na(ms)) return "na";
    const auto civil = native_calendar::native_civil_date(ms / minute / 1440);
    const auto clock = ms / minute % 1440;
    return std::to_string(civil.year * 10000 + civil.month * 100 + civil.day) + ' '
        + std::to_string(clock / 60 * 100 + clock % 60);
}

// `named`: whether the hours name their days. `tells`: whether the run is told of the weekend day.
bool recorded(const Weekend& weekend, bool named, bool tells, Way way) {
    const auto all = days_of(weekend, true), without = days_of(weekend, false);
    std::vector<Bar> rows;
    std::vector<Time> dates;  // of each chart bar
    std::size_t known = 0;    // the rows from which a live run begins, some days ahead of the weekend
    for (const Day& day : all) {
        if (day.date > on(weekend.until)) break;
        if (day.date < on(weekend.extra) - 3) known = rows.size();
        const double price = 100 + static_cast<double>(dates.size());
        dates.push_back(day.date);
        for (int at = day.opens; at < (way == own ? day.opens + 1 : day.closes); at += 15)
            rows.push_back({price, price, price, price, 1, (day.date * 1440 + at) * minute});
    }
    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(std::string("0915-1530") + (named ? ":23456" : ""));
    script.set_syminfo_type("index");
    bool taken = true;
    for (const int off : weekend.off) taken = taken && script.add_session_holiday(off);
    const char* const extra_hours = weekend.opens == opens ? "0915-1530" : "1815-1945";
    if (tells) taken = taken && script.add_session_correction(weekend.extra, extra_hours);
    taken = taken && play(script, rows, way == own ? "1D" : "15", way, known);
    const std::string name = std::string(weekend.name) + (named ? ", named days" : "") + (tells ? ", told" : "") + ", "
        + ways[way];
    if (!taken || !script.last_error().empty() || script.bars.size() > dates.size()
        || script.bars.size() + (way == live ? 1 : 0) < dates.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << dates.size() << " chart bars without an error, got "
                  << script.bars.size() << " and '" << script.last_error() << "'\n";
        return false;
    }

    const bool requests = way != live;
    const auto names = cell_names(requests);
    bool ok = true;
    for (std::size_t cell = 0; cell < names.size(); ++cell) {
        std::size_t wrong = 0;
        std::string line;
        for (std::size_t bar = 0; bar < script.bars.size(); ++bar) {
            const auto date = dates[bar];
            if (date < on(weekend.begins) || date > on(weekend.ends)) continue;
            const auto& days = way == live && !tells && date < on(weekend.extra) ? without : all;
            const auto at = static_cast<std::size_t>(std::lower_bound(days.begin(), days.end(), date,
                [](const Day& day, Time ms) { return day.date < ms; }) - days.begin());
            const auto want = cells_of(days, at, requests)[cell], got = script.bars[bar][cell];
            if (want == got || wrong++) continue;
            const bool flag = want == 0 || want == 1;
            line = "the bar of " + told(date * 1440 * minute) + ": expected "
                + (flag ? std::to_string(want) : told(want)) + ", got " + (flag ? std::to_string(got) : told(got));
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << names[cell] << " on " << wrong << " bars, first on " << line << '\n';
    }
    return ok;
}

// A date that the hours leave out trades only if a row lies inside its hours. By the clock two other rows look like
// that, and both are Monday's. The markets of these two parts and their dates are made up.
using Cells = std::array<Time, 4>;  // the time of a chart bar and three answers

bool same(const std::string& name, const std::array<const char*, 4>& cells, const std::vector<Cells>& got,
          const std::vector<Cells>& want, const std::string& error) {
    if (!error.empty() || got.size() != want.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << want.size() << " chart bars without an error, got "
                  << got.size() << " and '" << error << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t cell = 0; cell < cells.size(); ++cell) {
        std::size_t wrong = 0, at = 0;
        for (std::size_t bar = 0; bar < got.size(); ++bar)
            if (got[bar][cell] != want[bar][cell] && !wrong++) at = bar;
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << cells[cell] << " on " << wrong << " of " << got.size()
                  << " bars, first on the bar of " << told(want[at][0]) << ": expected " << told(want[at][cell])
                  << ", got " << told(got[at][cell]) << '\n';
    }
    return ok;
}

// A daily bar can carry midnight UTC. In New York's winter Monday's lies on Sunday's evening then, inside 0400-2000 by
// the clock, and a Saturday's on Friday's evening. November 2031 ends with a Sunday. In the second round two Saturdays
// trade: the last day of two weeks, and the last one of November.
bool stamped_at_midnight(bool named, bool saturdays) {
    const Market york{"0400-2000", 540, 1500};  // by UTC, which is five hours ahead
    const auto trades_on = [&](Time date) {
        return weekday(date) < 5 || (saturdays && (date == on(20311122) || date == on(20311129)));
    };
    const auto week_end = [&](Time begins) { return begins + (trades_on(begins + 5) ? 5 : 4); };
    std::vector<Bar> rows;
    std::vector<Cells> want;
    for (Time date = on(20311103); date <= on(20311212); ++date) {
        if (!trades_on(date)) continue;
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, date * 1440 * minute});
        // The first Monday of 2031 is the 6th of January, so the 3rd of November begins the second week of two.
        const auto week = monday(date);
        const auto pair_end = week_end((week - on(20311103)) % 14 == 0 ? week : week + 7);
        const auto month_end = date > on(20311130) ? on(20311231) : on(saturdays ? 20311129 : 20311128);
        want.push_back({rows.back().timestamp, york.closing(week_end(week)), york.closing(pair_end),
                        york.closing(month_end)});
    }
    Reader reader;
    reader.set_syminfo_timezone("America/New_York");
    reader.set_syminfo_session(std::string(york.hours) + (named ? ":23456" : ""));
    reader.set_syminfo_type("stock");
    play(reader, rows, "1D", own, 0);
    std::vector<Cells> got;
    for (const Look& look : reader.looks) got.push_back({look.bar, look.week, look.weeks, look.month});
    return same(std::string(york.hours) + (named ? ", named days" : "") + ", daily bars at midnight UTC"
                    + (saturdays ? ", two Saturdays trade" : ""),
                {"time", "time_close(\"W\")", "time_close(\"2W\")", "time_close(\"M\")"}, got, want,
                reader.last_error());
}

struct Months final : source::PineStrategyHost {
    std::vector<Cells> bars;  // of the chart bars inside the hours, from June on

    void on_source_bar(const Bar& bar) override {
        const auto now = bar.timestamp;
        if (now < on(20300601) * 1440 * minute || now / minute % 1440 < 570) return;
        const auto month = [&](int back) { return pine_time_offset(now, 0, "M", "", "", back, false); };
        bars.push_back({now, pine_time(now, "M", "", "", session_timeframe(), syminfo_.timezone, syminfo_.session),
                        month(-1), month(1)});
    }
};

// A file can hold rows from 08:00 on beside 0930-1600. By the clock those of a Monday lie in the session of the Sunday
// before. A month opens with its first trading day at 09:30 all the same, also where its 1st is a Saturday, as in June
// 2030, or a Sunday, as in September.
bool rows_before_the_open(bool named, int length) {
    const auto works = [](Time date) { return (date + 3) % 7 < 5; };  // 1970 began on a Thursday
    const auto month_opens = [&](Time date, int ahead) {
        const auto civil = native_calendar::native_civil_date(date);
        Time opens_on = native_calendar::native_civil_days(civil.year, civil.month + ahead, 1);
        while (!works(opens_on)) ++opens_on;
        return (opens_on * 1440 + 570) * minute;
    };
    std::vector<Bar> rows;
    std::vector<Cells> want;
    for (Time date = on(20300501); date <= on(20300913); ++date) {
        if (!works(date)) continue;
        const double price = 100 + static_cast<double>(rows.size());
        for (int at = 480; at < 960; at += 30)
            rows.push_back({price, price, price, price, 1, (date * 1440 + at) * minute});
        for (int at = 570; date > on(20300601) && at < 960; at += length)
            want.push_back({(date * 1440 + at) * minute, month_opens(date, 0), month_opens(date, 1),
                            month_opens(date, -1)});
    }
    const std::string hours = std::string("0930-1600") + (named ? ":23456" : ""), chart = std::to_string(length);
    Months script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    script.set_syminfo_type("stock");
    script.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
    return same(hours + ", rows from 08:00 on, a chart of " + chart + " minutes",
                {"time", "time(\"M\")", "time(\"M\") one month ahead", "time(\"M\") one month before"}, script.bars,
                want, script.last_error());
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const bool named : {false, true})
            for (const Way way : {joined, own}) ok = check(market, named, way) && ok;
        for (const bool named : {false, true}) {
            // Midnight lies in front of hours within one date. In 1700-1600 it lies inside the day.
            if (market.opens > 0) ok = check(market, named, dated) && ok;
            ok = two_days_from_a_saturday(market, named) && ok;
        }
        // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
        ok = check(market, false, live) && ok;
    }
    for (const Way way : {joined, own}) ok = ends_on_friday(way) && ok;
    for (const Weekend& weekend : weekends)
        for (const bool tells : {false, true}) {
            // Nothing but the run's list can tell of an evening beside the hours that this is a whole session.
            if (!tells && weekend.opens != opens) continue;
            for (const bool named : {false, true})
                for (const Way way : {joined, own}) ok = recorded(weekend, named, tells, way) && ok;
            ok = recorded(weekend, false, tells, live) && ok;
        }
    for (const bool named : {false, true}) {
        for (const bool saturdays : {false, true}) ok = stamped_at_midnight(named, saturdays) && ok;
        for (const int length : {30, 60, 240}) ok = rows_before_the_open(named, length) && ok;
    }
    return ok ? 0 : 1;
}
