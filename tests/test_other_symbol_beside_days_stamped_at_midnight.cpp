#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can stamp its days, weeks and months at midnight, by the exchange's clock or by UTC. Such a stamp carries only
// a date, and lies ahead of the session of that date, in the time that the hours count for the day before. The chart
// bar ends with its own last date all the same: "A chart bar of days, weeks or months ends with its last day"
// (docs/pages/mtf.md), and time_close shows that close. So it has the other symbol up to there, not up to the close of
// the day before, and nothing from behind an early close or of a day off at its end. The list of all trading days
// names them, or the days off and the hours of single dates do. It is the same for the chart's own bars and for weeks
// and months that the run joins from such days, whether the request is known before the run or made by the script while
// it runs, and in an array. With lookahead the chart bar sees "the last bar of the other symbol ... that opened by the
// chart bar's open" (the same page), and it opens with the session of its first date, not with that of the day before.
// So on each day it shows the day and the week of this very date. An array begins at that opening, too: as recorded on
// TradingView, on the days of a US share it has no bar of a market that trades only while New York is shut. From
// midnight on it would have some on each of them.
//
// One other symbol trades around the clock, in bars of an hour. The other one has days and weeks: its bar of a date
// opens and closes with the chart's own. The hours, the dates and the prices are made up.
//
// The file of the other symbol can be stamped at midnight, too, and its exchange opens at another hour. Then both
// stamps stand for the openings of their dates, each by its own exchange, and these two are compared. When Tokyo opens
// on Monday, 3 February, New York's Monday begins 14 hours and 30 minutes later: the chart bar shows New York's Friday.
// Beside a chart whose own bars have real times such a midnight can be the time itself just as well, for a file can cut
// its days there. The ends on file tell the two apart. Here each day ends ahead of the next opening, so the stamps are
// dates beside such a chart as well.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
// A time of a day in UTC, in minutes. Day 0 is Monday, 9 June 2025, and day 22 the first of July.
constexpr Stamp at(int day, int minutes) { return 1'749'427'200'000 + day * 24 * hour + minutes * minute; }

constexpr int off[]{4, 14, 21, 25}, early[]{2, 3, 11};
template<std::size_t n>
bool among(const int (&dates)[n], int date) {
    return std::find(std::begin(dates), std::end(dates), date) != std::end(dates);
}
bool trades(int date) { return (date + 14) % 7 < 5 && !among(off, date); }
std::int32_t written(int date) { return date < 22 ? 20250609 + date : 20250701 + date - 22; }

struct Market {
    const char *zone, *hours, *short_hours;
    int ahead_of_utc, closes, closes_early;  // in hours

    Stamp local(int date, int minutes) const { return at(date, minutes - 60 * ahead_of_utc); }
    Stamp opening(int date) const { return local(date, 9 * 60 + 30); }
    Stamp close(int date) const { return local(date, 60 * (among(early, date) ? closes_early : closes)); }
};

enum class Stamped { opening, midnight, midnight_utc };

struct Scene {
    std::string name;
    const Market& market;
    const char *input, *chart;
    Stamped stamped;
    bool listed;
    std::vector<std::pair<int, int>> bars;  // the first and the last date that trades in each
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Stamp opened = 0;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (!complete) return;
            opened = bar.timestamp;
            price = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Read {
        Stamp closes, known, made, element, date, date_ahead, week_ahead;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0, date = 0, date_ahead = 0, week_ahead = 0;

    explicit Host(const Market& market) {
        set_syminfo_type("stock");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("60"), input_tf_, false, false, false);
        register_security_lower_tf_eval(1, std::string("TEST:B"), std::string("60"), input_tf_);
        register_security_eval(2, std::string("TEST:C"), std::string("1D"), input_tf_, false, false, false);
        register_security_eval(3, std::string("TEST:C"), std::string("1D"), input_tf_, true, false, false);
        register_security_eval(4, std::string("TEST:C"), std::string("1W"), input_tf_, true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id > 2) (id == 3 ? date_ahead : week_ahead) = bar.timestamp;
        else if (complete) (id == 0 ? known : id == 1 ? element : date) = bar.timestamp;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "60", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), std::string("60"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        const auto made = dynamic_cast<Made&>(service.published(handle)).opened;
        reads.push_back({chart_time_close(), known, made, element, date, date_ahead, week_ahead});
    }
};

bool check(const Scene& scene) {
    const Market& market = scene.market;
    const int first = scene.bars.front().first, last = scene.bars.back().second;
    const auto stamp = [&](int date) {
        return scene.stamped == Stamped::opening ? market.opening(date)
            : scene.stamped == Stamped::midnight ? market.local(date, 0) : at(date, 0);
    };
    // A Monday lies 14 days ahead of day 0.
    const auto first_of_week = [](int date) {
        int first_trading = date - (date + 14) % 7;
        while (!trades(first_trading)) ++first_trading;
        return first_trading;
    };
    std::vector<Bar> rows, hours, days, weeks;
    std::vector<Stamp> hour_closes, day_closes, week_closes;
    SessionDates listed;
    const bool joined = std::string(scene.input) != scene.chart;
    if (!joined)
        for (const auto& bar : scene.bars) rows.push_back({1, 1, 1, 1, 1, stamp(bar.first)});
    for (int date = first - 7; date <= last + 14; ++date) {
        if (!trades(date)) continue;
        if (joined && first <= date && date <= last) rows.push_back({1, 1, 1, 1, 1, stamp(date)});
        listed.emplace_back(market.opening(date), market.close(date));
        days.push_back({1, 1, 1, 1, 1, market.opening(date)});
        day_closes.push_back(market.close(date));
        if (date == first_of_week(date)) {
            weeks.push_back(days.back());
            week_closes.push_back(0);
        }
        week_closes.back() = market.close(date);
    }
    for (Stamp time = at(first - 7, 0); time < market.close(last) + 48 * hour; time += hour) {
        hours.push_back({1, 1, 1, 1, 1, time});
        hour_closes.push_back(time + hour);
    }
    Host host(market);
    bool taken = !scene.listed || host.set_symbol_calendar(listed);
    if (!scene.listed) {
        for (const int date : off) taken = taken && host.add_session_holiday(written(date));
        for (const int date : early) taken = taken && host.add_session_correction(written(date), market.short_hours);
    }
    taken = taken
        && host.set_symbol_feed("TEST:B", "60", hours.data(), hour_closes.data(), static_cast<int>(hours.size()))
        && host.set_symbol_feed("TEST:C", "1D", days.data(), day_closes.data(), static_cast<int>(days.size()))
        && host.set_symbol_feed("TEST:C", "1W", weeks.data(), week_closes.data(), static_cast<int>(weeks.size()));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), scene.input, scene.chart);
    if (!taken || !host.last_error().empty() || host.reads.size() != scene.bars.size()) {
        std::cerr << "NOT COMPARED [" << scene.name << "]: expected " << scene.bars.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto told = [](Stamp time) {
        const auto minutes = (time - at(-28, 0)) / minute;
        return "day " + std::to_string(minutes / 1440 - 28) + ", " + std::to_string(minutes % 1440 / 60) + ':'
            + std::to_string(minutes % 60);
    };
    for (std::size_t i = 0; i < scene.bars.size(); ++i) {
        const auto& read = host.reads[i];
        const auto closes = market.close(scene.bars[i].second);
        const auto compare = [&](const char* what, Stamp got, Stamp expected) {
            if (got == expected) return;
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] chart bar of day " << scene.bars[i].first << ", " << what
                      << ": expected " << told(expected) << ", got " << told(got) << " UTC\n";
        };
        // Each close lies on a full hour.
        compare("time_close", read.closes, closes);
        compare("the last hour", read.known, closes - hour);
        compare("the last hour, requested during the run", read.made, closes - hour);
        compare("the last element", read.element, closes - hour);
        compare("the last day", read.date, market.opening(scene.bars[i].second));
        const int opens_with = scene.bars[i].first;
        compare("the day with lookahead", read.date_ahead, market.opening(opens_with));
        compare("the week with lookahead", read.week_ahead, market.opening(first_of_week(opens_with)));
    }
    return ok;
}

// A time of a winter's day in UTC. Day 0 is Monday, 2 December 2024, day 30 the first of January, day 60 Friday,
// 31 January, and day 63 Monday, 3 February. Every weekday up to 28 February trades.
constexpr Stamp winter(int day, int minutes) { return 1'733'097'600'000 + day * 24 * hour + minutes * minute; }
constexpr int days_of_winter = 89, february = 63;
bool weekday(int day) { return (day + 7) % 7 < 5; }

// The times are in minutes from 00:00 UTC of the trading date.
struct Exchange {
    const char *name, *zone, *hours;
    int opens, closes, midnight;
    bool night = false;        // its day opens at that time of the trading date before
    const char* regular = "";  // the hours of its days, where it trades early and late, too

    // The trading on a day off counts for the next date, and so does the night in front of it.
    Stamp opening(int day, int day_off) const {
        int before = day;
        do --before; while (!weekday(before) || (night && before == day_off));
        return winter(night || before == day_off ? before : day, opens);
    }
    Stamp stamp(int day, int day_off, Stamped stamped) const {
        return stamped == Stamped::opening ? opening(day, day_off)
            : winter(day, stamped == Stamped::midnight ? midnight : 0);
    }
};
constexpr Exchange tokyo{"Tokyo", "Asia/Tokyo", "0900-1130,1230-1500", 0, 360, -540};
constexpr Exchange new_york{"New York", "America/New_York", "0930-1600", 870, 1260, 300};
constexpr Exchange chicago{"Chicago", "America/Chicago", "1700-1600", -60, 1320, 360};
constexpr Exchange taipei{"Taiwan", "Asia/Taipei", "1500-0500,0845-1345", 420, 345, -480, true};
constexpr Exchange sao_paulo{"Sao Paulo", "America/Sao_Paulo", "1000-1700", 780, 1200, 180};
constexpr Exchange early_and_late{"New York with early and late trading", "America/New_York", "0400-2000",
                                  870, 1260, 300, false, "0930-1600"};
// Its opening at 19:00 is midnight in UTC, as Chicago's is in summer. So a stamp there is the opening itself, that of a
// Monday on Sunday's evening, though the hours alone put Monday's night on Friday's.
constexpr Exchange from_the_evening{"New York from the evening on", "America/New_York", "1900-0745,0830-1320:23456",
                                    0, 1100, 300};

struct Pair {
    const Exchange &chart, &other;
    const char *input, *timeframe;
    Stamped stamped, other_stamped;
    bool told = true;  // the other symbol's hours
    int day_off = -1;  // of the chart, by a list of all its trading days
};

// The first and the last date that trades in each day, week or month.
std::vector<std::pair<int, int>> bars_of(char unit, int day_off) {
    std::vector<std::pair<int, int>> bars;
    for (int day = 0, held = -1; day < days_of_winter; ++day) {
        if (!weekday(day) || day == day_off) continue;
        const int its = unit == 'D' ? day : unit == 'W' ? day / 7 : (day >= 30) + (day >= february);
        if (its != held) bars.emplace_back(day, day);
        bars.back().second = day;
        held = its;
    }
    return bars;
}

// Each bar has 1 and its first date for a price, so 0 is none.
struct Beside final : source::PineStrategyHost {
    // The last day, week and month, the last hour, the day requested during the run, the first hour in an array, and
    // the size of another array.
    std::array<Stamp, 7> now{};
    std::vector<std::array<Stamp, 7>> reads;
    std::vector<std::pair<int, int>> inside;  // for each day of the other symbol what a request inside it shows
    const bool hourly;

    struct Outer final : RuntimeContextEvaluator {
        Beside& script;
        source::PineRuntimeSecurityCursor cursor;

        Outer(Beside& owner, source::PineRuntimeSecurityCursor its) : script(owner), cursor(std::move(its)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                if (complete) script.look_inside(static_cast<int>(bar.close));
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Beside(const Exchange& exchange, bool asks_for_hours) : hourly(asks_for_hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone(exchange.zone);
        set_syminfo_session(exchange.hours);
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first bars of the other symbol count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(winter(-30, 0)));
        runtime_contexts().enable_history();
    }
    void look_inside(int day) { inside.emplace_back(day, static_cast<int>(made(3, "TEST:C"))); }
    double made(unsigned id, const char* symbol) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({id, "1D", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string(symbol), std::string("1D"), true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).price;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const char* const asked[]{"1D", "1W", "1M"};
        for (int id = 0; id < 3; ++id)
            register_security_eval(id, std::string("TEST:B"), std::string(asked[id]), input_tf_, true, false, false);
        if (!hourly) return;
        register_security_eval(3, std::string("TEST:H"), std::string("60"), input_tf_, true, false, false);
        register_security_lower_tf_eval(5, std::string("TEST:H"), std::string("60"), input_tf_);
        register_security_lower_tf_eval(6, std::string("TEST:N"), std::string("15"), input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 5 && !(complete && security_lower_tf_sub_bar_index(id) == 0)) return;
        if (id == 6) now[6] += complete;
        else now[static_cast<std::size_t>(id)] = id > 2 ? bar.timestamp : static_cast<Stamp>(bar.close);
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        now[4] = static_cast<Stamp>(made(1, "TEST:B"));
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({2, "1D", service.active_context()}, [&] {
            return std::make_unique<Outer>(*this, make_runtime_security_cursor(
                std::string("TEST:B"), std::string("1D"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back(now);
        now[6] = 0;
    }
};

bool install(Beside& host, const std::string& symbol, const Exchange& exchange, char unit, Stamped stamped, bool told) {
    std::vector<Bar> bars;
    std::vector<Stamp> closes;
    for (const auto& [first, last] : bars_of(unit, -1)) {
        const double price = 1 + first;
        bars.push_back({price, price, price, price, 1, exchange.stamp(first, -1, stamped)});
        closes.push_back(winter(last, exchange.closes));
    }
    bool taken = !told || (host.set_symbol_facts(symbol, "timezone", exchange.zone)
                           && host.set_symbol_facts(symbol, "session", exchange.hours));
    if (*exchange.regular)
        taken = taken && host.set_symbol_facts(symbol, "session_kind", "extended")
            && host.set_symbol_facts(symbol, "extended_hours", exchange.hours)
            && host.set_symbol_facts(symbol, "regular_hours", exchange.regular);
    return taken && host.set_symbol_feed(symbol, std::string("1") + unit, bars.data(), closes.data(),
                                         static_cast<int>(bars.size()));
}

std::string date_text(Stamp shown) {
    if (!shown) return "none";
    const auto date = native_calendar::native_civil_date(native_calendar::native_civil_days(2024, 12, 1) + shown);
    return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day);
}

bool beside(const Pair& pair) {
    const auto at_stamps = [](Stamped stamped) {
        constexpr const char* names[]{"the opening", "midnight", "midnight UTC"};
        return std::string(" stamped at ") + names[static_cast<int>(stamped)];
    };
    const std::string name = std::string("a chart of ") + pair.timeframe + " in " + pair.chart.name + " from rows of "
        + pair.input + at_stamps(pair.stamped) + (pair.day_off < 0 ? "" : ", by the list") + ", beside "
        + pair.other.name + at_stamps(pair.other_stamped) + (pair.told ? "" : ", whose hours nobody has told");
    // A third symbol trades around the clock. It is the same beside every other one.
    const bool hourly = &pair.other == &pair.chart && pair.other_stamped == Stamped::opening;
    Beside host(pair.chart, hourly);
    bool taken = true;
    for (const char unit : {'D', 'W', 'M'})
        taken = taken && install(host, "TEST:B", pair.other, unit, pair.other_stamped, pair.told);
    taken = taken && install(host, "TEST:C", pair.chart, 'D', pair.stamped, true);
    if (hourly) {
        std::vector<Bar> hours;
        std::vector<Stamp> closes;
        for (Stamp time = winter(-7, 0); time < winter(days_of_winter, 0); time += hour) {
            hours.push_back({1, 1, 1, 1, 1, time});
            closes.push_back(time + hour);
        }
        taken = taken
            && host.set_symbol_feed("TEST:H", "60", hours.data(), closes.data(), static_cast<int>(hours.size()));
    }
    // A fourth one trades from 03:45 to 10:00 UTC, while New York is shut.
    std::vector<Stamp> night_closes;
    if (hourly) {
        std::vector<Bar> night;
        for (int day = -7; day < days_of_winter; ++day)
            for (int time = 225; weekday(day) && time < 600; time += 15) {
                night.push_back({1, 1, 1, 1, 1, winter(day, time)});
                night_closes.push_back(winter(day, time + 15));
            }
        taken = taken
            && host.set_symbol_feed("TEST:N", "15", night.data(), night_closes.data(), static_cast<int>(night.size()));
    }
    std::vector<Bar> rows;
    for (const auto& bar : bars_of(pair.input[1], pair.day_off))
        rows.push_back({1, 1, 1, 1, 1, pair.chart.stamp(bar.first, pair.day_off, pair.stamped)});
    if (pair.day_off >= 0) {
        SessionDates listed;
        for (const auto& date : bars_of('D', pair.day_off))
            listed.emplace_back(pair.chart.opening(date.first, pair.day_off), winter(date.first, pair.chart.closes));
        taken = taken && host.set_symbol_calendar(listed);
    }
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), pair.input, pair.timeframe);
    const auto bars = bars_of(pair.timeframe[1], pair.day_off);
    if (!taken || !host.last_error().empty() || host.reads.size() != bars.size() || host.inside.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const std::string& what, const std::string& got, const std::string& expected) {
        if (got == expected) return;
        ok = false;
        std::cerr << "FAIL [" << name << "] " << what << ": expected " << expected << ", got " << got << '\n';
    };
    // expectation corrected: the day before -> the day of the date, beside real times where a market opens ahead of the
    // midnight that stamps its day, because the ends on file show it: "Days that end ahead of the next opening are
    // whole ones, and each then opens with the trading of its date, also beside such a chart" (docs/pages/mtf.md).
    // Hours with a night apart don't say on which evening a Monday opens, and there it "shows from Sunday's evening on"
    // (the same page), also beside a chart that has its own on the Friday's.
    const auto rows_of = bars_of(pair.input[1], pair.day_off);
    const bool real_times = std::all_of(rows_of.begin(), rows_of.end(), [&](const auto& bar) {
        return pair.chart.stamp(bar.first, pair.day_off, pair.stamped) == pair.chart.opening(bar.first, pair.day_off);
    });
    const auto begins = [&](const Exchange& exchange, int first, Stamped stamped, bool told) {
        const auto stamp = exchange.stamp(first, -1, stamped), opens = told ? exchange.opening(first, -1) : stamp;
        return real_times && exchange.night && opens < stamp ? winter(first - 1, exchange.opens) : opens;
    };
    // The last bar of `unit` that has begun by `moment`.
    const auto last_begun = [&](const Exchange& exchange, char unit, Stamped stamped, bool told, Stamp moment) {
        Stamp shown = 0;
        for (const auto& bar : bars_of(unit, -1))
            if (begins(exchange, bar.first, stamped, told) <= moment) shown = 1 + bar.first;
        return shown;
    };
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const int first = bars[i].first;
        const auto opens = pair.chart.opening(first, pair.day_off);
        // expectation corrected: the date before -> the Monday itself, on a chart from weeks or months in hours with a
        // night apart. It doesn't show the evening of its own Mondays, and "there a request for another symbol with
        // lookahead goes by the bars of that one, if it trades in the night of these hours and by day, too"
        // (docs/pages/timeframes.md). One from this exchange's midnight on lies in the night of Sunday's evening.
        const bool on_sunday = real_times && pair.chart.night && pair.input[1] != 'D' && pair.other.night
            && pair.other_stamped == Stamped::midnight && first % 7 == 0;
        const auto by = on_sunday ? winter(first - 1, pair.chart.opens) : opens;
        const auto shown = [&](char unit) {
            return last_begun(pair.other, unit, pair.other_stamped, pair.told, by);
        };
        std::array<Stamp, 3> wanted{shown('D'), shown('W'), shown('M')};
        // By its dates: Friday, 31 January, the week of the 27th and the month of the first of January.
        if (first == february && pair.told && &pair.chart == &tokyo && &pair.other == &new_york) wanted = {61, 57, 31};
        const auto& read = host.reads[i];
        const std::string bar = "chart bar of " + date_text(1 + first) + ", ";
        compare(bar + "the day", date_text(read[0]), date_text(wanted[0]));
        compare(bar + "the week", date_text(read[1]), date_text(wanted[1]));
        compare(bar + "the month", date_text(read[2]), date_text(wanted[2]));
        compare(bar + "the day requested during the run", date_text(read[4]), date_text(wanted[0]));
        if (!hourly) continue;
        // By whole hours, for some exchanges open at half past.
        compare(bar + "the hour", std::to_string(read[3]), std::to_string(opens / hour * hour));
        compare(bar + "the first hour in an array", std::to_string(read[5]), std::to_string(opens / hour * hour));
        // None on a day in New York.
        const auto closes = winter(bars[i].second, pair.chart.closes);
        const auto night = std::count_if(night_closes.begin(), night_closes.end(),
                                         [&](Stamp close) { return opens < close && close <= closes; });
        compare(bar + "the size of an array of New York's night", std::to_string(read[6]), std::to_string(night));
    }
    if (pair.told)
        for (const auto& [day, shown] : host.inside) {
            // Beside real times the bar around a request opens at the later of its stamp and its opening.
            const auto stamp = pair.other.stamp(day - 1, -1, pair.other_stamped);
            const auto opens = std::max(pair.other.opening(day - 1, -1), real_times ? stamp : 0);
            compare("inside the day of " + date_text(day), date_text(shown),
                    date_text(last_begun(pair.chart, 'D', pair.stamped, true, opens)));
        }
    return ok;
}

bool both_files() {
    constexpr const Exchange* exchanges[]{&tokyo, &new_york, &chicago, &taipei};
    constexpr const char* charts[][2]{{"1D", "1D"}, {"1W", "1W"}, {"1M", "1M"}, {"1D", "1W"}, {"1D", "1M"}};
    constexpr Stamped stamps[]{Stamped::opening, Stamped::midnight, Stamped::midnight_utc};
    bool ok = true;
    for (const auto* chart : exchanges)
        for (const auto* other : exchanges)
            for (const auto& [input, timeframe] : charts)
                for (const auto stamped : stamps)
                    for (const auto theirs : stamps)
                        ok &= beside({*chart, *other, input, timeframe, stamped, theirs});
    for (const auto theirs : stamps) {
        ok &= beside({sao_paulo, early_and_late, "1D", "1D", Stamped::opening, theirs});
        ok &= beside({tokyo, new_york, "1D", "1D", Stamped::midnight, theirs, false});
    }
    // Friday, 31 January, is off. By the list Monday opens with Friday's trading, or with the night in front of it.
    for (const auto stamped : {Stamped::midnight, Stamped::midnight_utc})
        for (const char* chart : {"1D", "1W", "1M"}) {
            ok &= beside({taipei, new_york, chart, chart, stamped, Stamped::midnight, true, 60});
            ok &= beside({new_york, taipei, chart, chart, stamped, Stamped::midnight, true, 60});
        }
    for (const char* chart : {"1D", "1W", "1M"}) {
        for (const auto* one : exchanges) {
            ok &= beside({*one, from_the_evening, chart, chart, Stamped::opening, Stamped::opening});
            ok &= beside({from_the_evening, *one, chart, chart, Stamped::opening, Stamped::opening});
        }
        ok &= beside({from_the_evening, from_the_evening, chart, chart, Stamped::opening, Stamped::opening});
    }
    return ok;
}
}  // namespace

int main() {
    // Day 4 is off behind an early close, day 14 opens a week and days 21 and 25 end a month and a week.
    std::vector<std::pair<int, int>> single;
    for (int date = 0; date < 19; ++date)
        if (trades(date)) single.emplace_back(date, date);
    const struct {
        const char *input, *chart;
        std::vector<std::pair<int, int>> bars;
    } charts[]{
        {"1D", "1D", single},
        {"1W", "1W", {{0, 3}, {7, 11}, {15, 18}, {22, 24}, {28, 32}}},
        {"1M", "1M", {{-7, 18}, {22, 52}}},
        {"1D", "1W", {{0, 3}, {7, 11}, {15, 18}, {22, 24}, {28, 32}}},
        {"1D", "1M", {{-7, 18}, {22, 52}}},
    };
    constexpr Market markets[]{{"America/New_York", "0930-1600", "0930-1300", -4, 16, 13},
                               {"Asia/Hong_Kong", "0930-1200,1300-1600", "0930-1200", 8, 16, 12}};
    const std::pair<Stamped, const char*> stamps[]{{Stamped::opening, "the opening"},
                                                   {Stamped::midnight, "midnight"},
                                                   {Stamped::midnight_utc, "midnight UTC"}};
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& [input, chart, bars] : charts)
            for (const auto& [stamped, name] : stamps)
                for (const bool listed : {true, false})
                    ok &= check({std::string(market.zone) + ", " + chart + " from rows of " + input + " stamped at "
                                     + name + (listed ? ", by the list" : ", by single dates"),
                                 market, input, chart, stamped, listed, bars});
    ok &= both_files();
    return ok ? 0 : 1;
}
