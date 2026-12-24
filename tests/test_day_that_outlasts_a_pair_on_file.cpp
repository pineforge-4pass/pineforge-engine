#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's days can be whole trading days while its weeks and months are cut at a midnight inside the hours, as
// where two sources are mixed. Two weeks and several months are made of such single ones then. A bar of them "ends with
// the last of them, at any hour at which the file cuts it. Where days are on file, too, such a bar has their prices. A
// day that goes on behind its end counts for the next one" (docs/pages/mtf.md). So no such bar shows a close that comes
// only behind its own end, also where a month is cut late in the day, at the midnight of a place far ahead. That is so
// for a request in the script's text and for one that the script makes while it runs, with a list of all trading days
// and without one, on charts of an hour and of days that the run joins from hours, and on hours with a close between
// two days and without one. A day on file can hold two dates, such as a holiday and the one behind it, and its close is
// that of the second one. A file can also lack a date that trades. The day before ends with its own date all the same.
//
// A midnight inside the last session of a week can cut the days, too. The last day on file has the end of that session
// alone then. By the hours it would go on with the night behind it, over the end of its two weeks. But it has the
// prices of the rows up to there and no other one. So these two weeks close with it, while the data end there.
//
// The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp in_2024(int month, int day) { return native_calendar::native_civil_days(2024, month, day); }
// A Monday and a Thursday. The 1st of April and of July are Mondays, and that of October is a Tuesday.
constexpr Stamp first = in_2024(1, 1), last = in_2024(10, 31);
// The file has one bar for this Monday and the Tuesday behind it, and none for two other Mondays.
constexpr Stamp joined_with_next = in_2024(9, 30);
constexpr bool lacks(Stamp date) { return date == in_2024(4, 1) || date == in_2024(6, 3); }

// The market opens at 22:00 on the evening before a weekday, by UTC.
struct Market {
    const char* hours;
    int closes;
};
constexpr Market markets[]{{"2200-2100", 21}, {"2200-2200", 22}};
// When a week or a month on file begins, in hours behind the midnight of UTC.
constexpr int cuts[]{0, 5, -9};

struct Rows {
    std::vector<Bar> bars;
    std::vector<Stamp> dates;  // the trading date of each
};
Rows rows_of(const Market& market) {
    Rows rows;
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4) continue;
        for (Stamp at = date * whole_day - 2 * hour; at < date * whole_day + market.closes * hour; at += hour) {
            const auto price = static_cast<double>(rows.bars.size() + 1);
            rows.bars.push_back({price, price, price, price, 1, at});
            rows.dates.push_back(date);
        }
    }
    return rows;
}

// A bar holds the rows from one place up to another one, which is that of the next bar.
struct Held {
    std::size_t from, to;
};
template<class Key>
std::vector<Held> with_one(const Key& key, std::size_t count) {
    std::vector<Held> bars;
    for (std::size_t row = 0; row < count; ++row) {
        if (row == 0 || key(row) != key(row - 1)) bars.push_back({row, row});
        bars.back().to = row + 1;
    }
    return bars;
}
// Weeks and months "count in each year: weeks from its first Monday" (docs/pages/native-engine.md), here the 1st of
// January. The hours before it are in the last bar of the year before.
Stamp week_of(Stamp date) { return (date - first + 14) / 7; }
Stamp month_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return Stamp{12} * civil.year + civil.month - 1;
}

struct Request {
    const char* timeframe;
    bool weeks;
    int count;
    bool ahead;  // with lookahead
};
constexpr Request asked[]{{"2W", true, 2, false},  {"2W", true, 2, true},   {"2M", false, 2, false},
                          {"2M", false, 2, true}, {"3M", false, 3, false}, {"3M", false, 3, true}};

using Shown = std::pair<double, double>;  // the opening and the close; zeros for nothing

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Shown>> reads;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = {bar.open, bar.close};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* zone, const char* hours, bool made) : during(made) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = {bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < std::size(asked); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
    }

    std::vector<Shown> now_ = std::vector<Shown>(std::size(asked));
};

bool check(const Market& market, int cut, bool of_days, bool listed, bool during) {
    const auto rows = rows_of(market);
    const auto count = rows.bars.size();
    const auto there = [&](std::size_t row) { return (rows.bars[row].timestamp - cut * hour) / whole_day; };
    const auto bars_of = [&](bool weeks, int length) {
        return with_one([&](std::size_t row) { return (weeks ? week_of(there(row)) : month_of(there(row))) / length; },
                        count);
    };
    const auto filed = [&](const Held& held, Stamp stamp) {
        const double open = rows.bars[held.from].open, close = rows.bars[held.to - 1].close;
        return Bar{open, close, open, close, static_cast<double>(held.to - held.from), stamp};
    };
    const auto dates = with_one([&](std::size_t row) { return rows.dates[row]; }, count);
    auto days = with_one([&](std::size_t row) {
        return rows.dates[row] == joined_with_next + 1 ? joined_with_next : rows.dates[row];
    }, count);
    days.erase(std::remove_if(days.begin(), days.end(),
                              [&](const Held& day) { return lacks(rows.dates[day.from]); }), days.end());
    std::vector<Bar> days_on_file;
    for (const Held& day : days) days_on_file.push_back(filed(day, rows.bars[day.from].timestamp));
    // Each has the stamp of its first midnight there. The one with which the data begin was cut before them.
    const auto singles = [&](bool weeks) {
        std::vector<Bar> bars;
        for (const Held& held : bars_of(weeks, 1)) {
            const Stamp date = there(held.from);
            if (date < first) continue;
            const auto month = native_calendar::native_civil_date(date).month;
            const Stamp begins = weeks ? date - (date - first) % 7 : in_2024(month, 1);
            bars.push_back(filed(held, begins * whole_day + cut * hour));
        }
        return bars;
    };
    SessionDates list;
    for (const Held& date : dates)
        list.emplace_back(rows.bars[date.from].timestamp, rows.bars[date.to - 1].timestamp + hour);
    Script script("UTC", market.hours, during);
    const auto beside = [&](const char* timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    if ((!listed || script.set_symbol_calendar(list)) && beside("1D", days_on_file) && beside("1W", singles(true))
        && beside("1M", singles(false)))
        script.run(rows.bars.data(), static_cast<int>(count), "60", of_days ? "1D" : "60");
    const auto chart = of_days ? dates : with_one([](std::size_t row) { return row; }, count);
    const auto name = std::string(market.hours) + ", weeks and months cut at " + std::to_string((cut + 24) % 24)
        + ":00 UTC, a chart of " + (of_days ? "days joined from hours" : "hours") + (listed ? ", all days listed" : "")
        + (during ? ", made while it runs" : ", written in the script");
    if (!script.last_error().empty() || script.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const Request& request = asked[i];
        // The midnight of a place nine hours ahead of UTC lies between two weeks.
        if (request.weeks && cut < 0) continue;
        const auto bars = bars_of(request.weeks, request.count);
        std::vector<Shown> values(bars.size());
        for (std::size_t at = 0; at < bars.size(); ++at)
            for (const Held& day : days) {
                if (day.to <= bars[at].from || day.to > bars[at].to) continue;
                if (values[at].first <= 0) values[at].first = rows.bars[day.from].open;
                values[at].second = rows.bars[day.to - 1].close;
            }
        std::size_t wrong = 0, compared = 0;
        // The data can begin ahead of the file's first week or month, and with it. That bar isn't compared.
        const std::size_t whole = there(0) < first ? 2 : 1;
        // The data end inside the last one, or with it. Nothing tells which.
        for (std::size_t at = 0; at < chart.size() && chart[at].to <= bars.back().from; ++at) {
            const auto shows = [&](const Held& bar) {
                return request.ahead ? bar.from <= chart[at].from : bar.to <= chart[at].to;
            };
            std::size_t found = 0;
            while (found + 1 < bars.size() && shows(bars[found + 1])) ++found;
            if (found < whole) continue;
            ++compared;
            const auto& want = values[found];
            const auto& got = script.reads[at][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << request.timeframe << "\" "
                      << (request.ahead ? "with" : "without") << " lookahead, on the chart bar of the rows "
                      << chart[at].from + 1 << " to " << chart[at].to << ": expected " << want.first << " to "
                      << want.second << ", got " << got.first << " to " << got.second;
        }
        if (!wrong && compared) continue;
        ok = false;
        if (!compared) std::cerr << "NOT COMPARED [" << name << "] \"" << request.timeframe << '"';
        std::cerr << "; wrong on " << wrong << " of " << compared << " chart bars\n";
    }
    return ok;
}

// A market eight hours ahead of UTC with a night apart from its day. That of a Monday trades on the Friday's evening.
// The midnight of a place twelve hours behind it, in winter thirteen, cuts the days on file. A week on file is made of
// whole ones, each for the trading date of its first hour, and has the stamp of its first day. In winter the Friday's
// begins with that evening, and it is the first one of the next week. In summer it begins with the last hour of the
// Friday's session. Then the next week begins with the Sunday, on which the Monday's first hours lie there. The data
// end with the second of two weeks, inside a day that began with such a last hour.
bool check_newest(const char* hours, bool listed, bool during) {
    constexpr Stamp summer = in_2024(3, 10) * whole_day + 7 * hour;
    Rows rows;
    const auto trade = [&](Stamp date, Stamp at) {
        const auto price = static_cast<double>(rows.bars.size() + 1);
        rows.bars.push_back({price, price, price, price, 1, at - 8 * hour});
        rows.dates.push_back(date);
    };
    for (Stamp date = first; date <= in_2024(7, 12); ++date) {
        const Stamp weekday = (date - first) % 7, evening = date - (weekday ? 1 : 3);
        if (weekday > 4) continue;
        for (Stamp at = 15; at < 29; ++at) trade(date, evening * whole_day + at * hour);
        for (Stamp at = 8; at < 13; ++at) trade(date, date * whole_day + at * hour + 3 * hour / 4);
    }
    const auto count = rows.bars.size();
    const auto there = [&](std::size_t row) {
        const Stamp at = rows.bars[row].timestamp;
        return (at - (at < summer ? 5 : 4) * hour) / whole_day;
    };
    const auto on_file = [&](const std::vector<Held>& bars) {
        std::vector<Bar> file;
        for (const Held& held : bars) {
            const double open = rows.bars[held.from].open, close = rows.bars[held.to - 1].close;
            const Stamp begins = there(held.from) * whole_day;
            file.push_back({open, close, open, close, static_cast<double>(held.to - held.from),
                            begins + (begins < summer ? 5 : 4) * hour});
        }
        return file;
    };
    const auto held_days = with_one(there, count);
    std::vector<Stamp> counted;  // for each row: the trading date of the first one in its day on file
    for (const Held& day : held_days) counted.insert(counted.end(), day.to - day.from, rows.dates[day.from]);
    const auto weeks_of = [&](int length) {
        return with_one([&](std::size_t row) { return week_of(counted[row]) / length; }, count);
    };
    const auto days = on_file(held_days), weeks = on_file(weeks_of(1));
    SessionDates list;
    for (const Held& date : with_one([&](std::size_t row) { return rows.dates[row]; }, count))
        list.emplace_back(rows.bars[date.from].timestamp, rows.bars[date.to - 1].timestamp + hour);
    Script script("Etc/GMT-8", hours, during);
    if ((!listed || script.set_symbol_calendar(list))
        && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))
        && script.set_native_security_feed("1W", weeks.data(), static_cast<int>(weeks.size())))
        script.run(rows.bars.data(), static_cast<int>(count), "60", "60");
    const auto name = std::string(hours) + ", days cut at noon and weeks of them" + (listed ? ", all days listed" : "")
        + (during ? ", made while it runs" : ", written in the script");
    if (!script.last_error().empty() || script.reads.size() != count) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << count << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto pairs = weeks_of(2);
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        if (!asked[i].weeks) continue;
        std::size_t wrong = 0;
        // Without lookahead nothing tells whether the last two weeks are over with the data.
        for (std::size_t at = pairs[1].from; at < count - (asked[i].ahead ? 0 : 1); ++at) {
            std::size_t found = pairs.size() - 1;
            while (asked[i].ahead ? pairs[found].from > at : pairs[found].to > at + 1) --found;
            if (!found) continue;
            const Shown want{rows.bars[pairs[found].from].open, rows.bars[pairs[found].to - 1].close};
            const auto& got = script.reads[at][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"2W\" " << (asked[i].ahead ? "with" : "without")
                      << " lookahead, on row " << at + 1 << ": expected " << want.first << " to " << want.second
                      << ", got " << got.first << " to " << got.second;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " rows\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const hours : {"1500-0500,0845-1345", "1500-0500,0845-1345:23456"})
        for (const bool listed : {false, true})
            for (const bool during : {false, true}) ok &= check_newest(hours, listed, during);
    for (const Market& market : markets)
        for (const int cut : cuts)
            for (const bool of_days : {false, true})
                for (const bool listed : {false, true})
                    for (const bool during : {false, true}) ok &= check(market, cut, of_days, listed, during);
    return ok ? 0 : 1;
}
