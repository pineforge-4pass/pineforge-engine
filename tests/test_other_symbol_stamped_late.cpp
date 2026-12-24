#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A file can stamp whole trading days, weeks or months with their dates, at the midnight of the exchange, of UTC or of
// another place. Beside hours such as 1800-1700 that lies inside the session, and with a night apart from the day in
// one of the two or in the pause between them. With lookahead a request shows such a bar from its stamp on, because a
// file can also cut its bars there, and until then the bar before (docs/pages/mtf.md). If a chart bar opens in between,
// the run says so once: `other_symbol_stamped_late` (docs/pages/report-schema.md). It says nothing where the file shows
// that it cuts its days: "then it has a bar for a Sunday's evening or another piece of a session alone, or the bar in
// front ends with the night ahead of that pause". Nor does it "where the stamps are midnights of the exchange or of UTC
// and that symbol's days come with their closes, each ahead of the next opening: then each bar shows from its opening
// on" (the same page). test_bar_waits_for_its_market_to_open.cpp asks when these show.
//
// The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The zone lies five hours behind UTC. Date 0 is Monday, 1 January 2029. The files have six weeks.
constexpr const char *zone = "Etc/GMT+5", *other = "TEST:OTHER";
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int dates = 42, whole_day = 1440;
constexpr Stamp at(int date, int minutes, int behind_utc = 300) {
    return ((first_date + date) * whole_day + minutes + behind_utc) * Stamp{60'000};
}
constexpr int weekday(int date) { return (date + 7) % 7; }  // Monday is 0

// The hours of a market, in minutes from the midnight of a day's own date. An evening before it is negative. A night
// apart ends at `pause`, and the day part opens at `again`. That of a Monday is on Sunday's evening or on Friday's.
struct Hours {
    const char* text;
    int opens, closes, pause = 0, again = 0;
    bool on_friday = false;
    const char* its_zone = zone;
    int behind_utc = 300;
};
constexpr Hours night{"1800-1700", -360, 1020}, no_gap{"1700-1700", -420, 1020}, share{"0930-1600", 570, 960};
constexpr Hours always{"24x7", 0, whole_day}, grain{"1900-0745,0830-1320", -300, 800, 465, 510};
constexpr Hours east{"1500-0500,0845-1345:23456", -540, 825, 300, 525, true, "Etc/GMT-8", -480};

// The stamps, in minutes from the midnight of the date.
constexpr int own_midnight = 0, utc_midnight = -300, further_west = 60;
constexpr int further_east = -60;                      // inside the night of `grain`
constexpr int utc_in_the_east = 480, noon_before = -720;  // in the pause of `east`, and inside its day part

enum class File {
    openings,  // each bar is stamped where it opens
    dates,     // whole days, weeks or months with their dates
    cut,       // each bar goes on up to the next stamp, or to the last close ahead of it
    late,      // as openings, but one day opened at nine in the morning
    closes,    // each day is stamped where it ends, and one ended at half past twelve, which nobody has told
};
constexpr int early_date = 8, early_close = 750;
constexpr Hours morning{"1900-0100", -300, 60};  // in the east from eight on, in that pause
enum class Chart { hours, days, share, morning };
constexpr const Hours& hours_of(Chart chart) {
    return chart == Chart::share ? share : chart == Chart::morning ? morning : night;
}
enum class Way { ahead, at_the_close, made };  // how the script asks: with lookahead, without it, or while it runs

struct Row {
    const char* name;
    File file = File::dates;
    int stamp = own_midnight;
    int minutes_late = 0;  // 0: the run says nothing
    char unit = 'D';
    bool told_closes = true;  // else each bar ends one length behind its stamp
    Chart chart = Chart::hours;
    Hours hours = night;
    Way way = Way::ahead;
    bool beside_days = false;  // the days of the same file are there, too
};

struct Bars {
    std::vector<Bar> bars;
    std::vector<Stamp> closes;
    // Each trades at the number of the day on which it is stamped. So a week or a month opens at the price of its first
    // day, as a whole one does.
    void add(Stamp stamp, Stamp close) {
        const auto price = static_cast<double>(stamp / (whole_day * Stamp{60'000}));
        bars.push_back({price, price, price, price, 1, stamp});
        closes.push_back(close);
    }
};

bool trades_on(const Hours& hours, int date) { return weekday(date) < 5 || hours.closes == whole_day; }

// Until when the market trades ahead of `until`, from `from` on. Nothing where it doesn't.
std::optional<Stamp> last_trade(const Hours& hours, Stamp from, Stamp until) {
    std::optional<Stamp> last;
    const auto look = [&](int date, int opens, int closes) {
        const auto begins = std::max(from, at(date, opens, hours.behind_utc));
        const auto ends = std::min(until, at(date, closes, hours.behind_utc));
        if (begins < ends) last = std::max(last.value_or(ends), ends);
    };
    for (int date = 0; date < dates; ++date) {
        if (!trades_on(hours, date)) continue;
        const int earlier = hours.on_friday && weekday(date) == 0 ? 2 * whole_day : 0;
        if (hours.pause) look(date, hours.opens - earlier, hours.pause - earlier);
        look(date, hours.pause ? hours.again : hours.opens, hours.closes);
    }
    return last;
}

Bars file_of(const Row& row, char unit) {
    Bars file;
    const auto& hours = row.hours;
    const bool cut = row.file == File::cut, opens_there = row.file == File::openings || row.file == File::late;
    // A bar of `length` days from the first date to the last one that trades. A week or a month that is cut goes on
    // over the Sunday's evening.
    const auto add = [&](int first, int last, int length) {
        const int stamp = !opens_there ? row.stamp : row.file == File::late && first == 8 ? 540 : hours.opens;
        file.add(at(first, stamp, hours.behind_utc), cut || !row.told_closes
                     ? at(first + length, stamp, hours.behind_utc) : at(last, hours.closes, hours.behind_utc));
    };
    if (unit == 'W') {
        for (int first = 0; first < dates; first += 7) add(first, first + 4, 7);
    } else if (unit == 'M') {
        add(0, 30, 31);
        add(31, 58, 28);
    } else if (cut) {
        for (int date = -3; date < dates; ++date) {
            const auto from = at(date, row.stamp, hours.behind_utc), until = from + whole_day * Stamp{60'000};
            if (const auto ends = last_trade(hours, from, until)) file.add(from, row.told_closes ? *ends : until);
        }
    } else if (row.file == File::closes) {
        for (int date = 0; date < dates; ++date) {
            if (!trades_on(hours, date)) continue;
            const auto stamp = at(date, date == early_date ? early_close : hours.closes, hours.behind_utc);
            // The file has no closes. So each bar ends a day behind its stamp, or at the next one.
            if (!file.closes.empty()) file.closes.back() = std::min(file.closes.back(), stamp);
            file.add(stamp, stamp + whole_day * Stamp{60'000});
        }
    } else {
        for (int date = 0; date < dates; ++date)
            if (trades_on(hours, date)) add(date, date, 1);
    }
    return file;
}

Bars chart_of(const Row& row) {
    Bars chart;
    const auto& hours = hours_of(row.chart);
    for (int date = 0; date < dates; ++date) {
        if (weekday(date) >= 5) continue;
        for (int minutes = hours.opens; minutes < hours.closes; minutes += 60) {
            chart.add(at(date, minutes), 0);
            if (row.chart == Chart::days) break;
        }
    }
    return chart;
}

struct Script final : source::PineStrategyHost {
    const Row& row;
    int calculated = 0;

    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [](const Bar&, bool) {}, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Row& played) : row(played) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours_of(row.chart).text);
        configure_pine_strategy(source::PineStrategyConfig{});
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (row.way != Way::made)
            register_security_eval(1, std::string(other), std::string(1, row.unit), input_tf_, row.way == Way::ahead,
                                   false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar&) override {
        if (row.way == Way::made) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(
                    std::string(other), std::string(1, row.unit), true, false, false));
            });
            service.advance(handle, runtime_security_frontier());
        }
        ++calculated;
    }
};

int count(const Bars& file) { return static_cast<int>(file.bars.size()); }

// What the run says of it, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "other_symbol_stamped_late") out += warning.dump();
    return out;
}

// `minutes` from the midnight of the first date.
std::string time_of(int minutes) {
    int date = 0;
    for (; minutes < 0; minutes += whole_day) --date;
    for (; minutes >= whole_day; minutes -= whole_day) ++date;
    const auto on = native_calendar::native_civil_date(first_date + date);
    char text[80];
    std::snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d", static_cast<int>(on.year), static_cast<int>(on.month),
                  static_cast<int>(on.day), minutes / 60, minutes % 60);
    return text;
}

// The first bar of each file with dates is stamped on the first date, and the chart has a bar behind its opening. In a
// file of closes only the day that ended early has its stamp inside the hours.
std::string words_for(const Row& row) {
    if (!row.minutes_late) return {};
    const std::string name = row.unit == 'D' ? "day" : row.unit == 'W' ? "week" : "month";
    const auto opens = time_of(row.stamp - row.minutes_late), stamp = time_of(row.stamp);
    const auto late = std::to_string(row.minutes_late / 60) + (row.minutes_late == 60 ? " hour" : " hours");
    const bool untold = !row.told_closes || row.file == File::cut;  // its closes are the next stamps
    return std::string(R"({"args":{"hint":"By the hours of )") + other + " a " + name + " opens at " + opens
        + ", but its bar is stamped at " + stamp + ", " + late + " later. The request shows the bar only from there on,"
          " because a file can also cut its bars at such a time. If yours are whole trading days, weeks or months, the"
          " script saw the one before for those " + late + ", and on a chart of days for a whole bar. Stamp each bar at"
          " its opening."
        + (untold ? " If your file is cut there, hand in that symbol's days with the close of each instead"
                    " (time_close)." : "")
        + R"(","minutes_late":)" + std::to_string(row.minutes_late) + R"(,"opens":")" + opens
        + R"(","session":")" + row.hours.text + R"(","stamp":")" + stamp + R"(","symbol":")" + other
        + R"(","timeframe":"1)" + row.unit + R"("},"code":"other_symbol_stamped_late"})";
}

bool check(const Row& row) {
    const auto chart = chart_of(row), file = file_of(row, row.unit), days = file_of(row, 'D');
    Script script(row);
    bool taken = script.set_symbol_facts(other, "timezone", row.hours.its_zone)
        && script.set_symbol_facts(other, "session", row.hours.text)
        && script.set_symbol_feed(other, std::string(1, row.unit), file.bars.data(), file.closes.data(), count(file));
    if (row.beside_days)
        taken = taken && script.set_symbol_feed(other, "D", days.bars.data(), days.closes.data(), count(days));
    const std::string timeframe = row.chart == Chart::days ? "1D" : "60";
    if (taken) script.run(chart.bars.data(), count(chart), timeframe, timeframe);
    if (!taken || !script.last_error().empty() || script.calculated != count(chart)) {
        std::cerr << "NOT COMPARED [" << row.name << "]: expected " << count(chart) << " calculations, got "
                  << script.calculated << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto expected = words_for(row), got = told_by(script);
    if (got == expected) return true;
    std::cerr << "FAIL [" << row.name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
              << (got.empty() ? "nothing" : got) << '\n';
    return false;
}

std::vector<Row> rows() {
    std::vector<Row> all;
    const auto add = [&](Row row) { all.push_back(row); };
    // Whole days with their dates, whether or not the file brings their closes.
    // expectation corrected: the warning -> none, for days with their closes that are stamped at the midnight of the
    // exchange or of UTC, because each of them now shows from its opening on (docs/pages/report-schema.md).
    for (const bool closes : {true, false}) {
        Row row{closes ? "midnight" : "midnight, no closes"};
        row.told_closes = closes;
        row.minutes_late = closes ? 0 : 360;
        add(row);
        row.stamp = utc_midnight, row.minutes_late = closes ? 0 : 60, row.name = closes ? "UTC" : "UTC, no closes";
        add(row);
        row.stamp = further_west, row.minutes_late = 420, row.name = closes ? "another place" : "another, no closes";
        add(row);
        row.hours = no_gap, row.minutes_late = 480, row.name = closes ? "hours that meet" : "that meet, no closes";
        add(row);
        // On a chart of days whose bars carry their openings.
        row = Row{closes ? "chart of days" : "chart of days, no closes"};
        row.told_closes = closes, row.chart = Chart::days, row.minutes_late = closes ? 0 : 360;
        add(row);
        // Weeks and months with the date of their first day. Only the days beside them tell when they open.
        row.chart = Chart::hours, row.unit = 'W', row.minutes_late = 360;
        row.name = closes ? "weeks" : "weeks, no closes";
        add(row);
        row.unit = 'M', row.name = closes ? "months" : "months, no closes";
        add(row);
        row.beside_days = true, row.minutes_late = closes ? 0 : 360;
        row.name = closes ? "months beside whole days" : "months beside days, no closes";
        add(row);
        row.unit = 'W', row.name = closes ? "weeks beside whole days" : "weeks beside days, no closes";
        add(row);
        row.beside_days = false, row.unit = 'D', row.way = Way::made, row.name = closes ? "made" : "made, no closes";
        add(row);
    }
    // Days that are cut there have a row for the Sunday's evening alone, and then the run is right.
    for (const bool closes : {true, false})
        for (const int stamp : {own_midnight, utc_midnight, further_west})
            for (const Hours& hours : {night, no_gap}) {
                Row row{closes ? "cut" : "cut, no closes", File::cut, stamp};
                row.told_closes = closes, row.hours = hours;
                add(row);
                row.chart = Chart::days;
                add(row);
            }
    // A night apart from the day. At the midnight of a third place each day shows late, by the closes or without them.
    // The chart's own days open an hour ahead of the grain's, so there these are in time. Midnight UTC lies in the
    // pause of the east, and the closes show that these days have opened with their night.
    // expectation corrected: the warning -> none, for days with their closes in that pause, because each of them now
    // shows from its opening on (docs/pages/report-schema.md).
    for (const Chart chart : {Chart::hours, Chart::days})
        for (const bool closes : {true, false}) {
            Row row{closes ? "a date inside a night" : "a date inside a night, no closes", File::dates, further_east};
            row.told_closes = closes, row.chart = chart, row.hours = grain;
            row.minutes_late = chart == Chart::hours ? 240 : 0;
            add(row);
            row.name = closes ? "a date in a pause" : "a date or a cut in a pause, no closes";
            row.stamp = utc_in_the_east, row.hours = east, row.minutes_late = closes ? 0 : 3900;
            add(row);
            // Cut inside one of the two parts the file has a Sunday's evening or a Monday's morning alone.
            row = Row{closes ? "cut inside a night" : "cut inside a night, no closes", File::cut, further_east};
            row.told_closes = closes, row.chart = chart, row.hours = grain;
            add(row);
            row.name = closes ? "cut inside the day part" : "cut inside the day part, no closes";
            row.stamp = noon_before, row.hours = east;
            add(row);
            // Cut in the pause each bar ends with the night behind its day part, and only its close tells that.
            row.name = "cut in a pause", row.stamp = utc_in_the_east;
            if (closes) add(row);
        }
    // A chart that opens in that pause shows the bar there. A day that is cut there opens only behind it.
    for (const File file : {File::dates, File::cut})
        for (const bool closes : {true, false}) {
            Row row{closes ? "seen in a pause" : "seen in a pause, no closes", file, utc_in_the_east};
            row.told_closes = closes, row.chart = Chart::morning, row.hours = east;
            row.minutes_late = closes ? 0 : 3900;
            add(row);
        }
    // Weeks that are cut look like whole ones, but the days beside them don't.
    Row weeks{"weeks that are cut", File::cut};
    weeks.unit = 'W', weeks.minutes_late = 360;
    add(weeks);
    weeks.beside_days = true, weeks.minutes_late = 0, weeks.name = "weeks beside days that are cut";
    add(weeks);
    // Stamped at its close each day shows a whole session late. The bar in front of the one that ended early is a day of
    // its own then, and no piece of this one.
    Row ended{"stamped at the closes", File::closes, early_date * whole_day + early_close};
    ended.told_closes = false, ended.hours = share, ended.chart = Chart::share, ended.minutes_late = 180;
    add(ended);
    // No stamp lies inside a session here, or the bar really opens there.
    add(Row{"openings", File::openings});
    add(Row{"one late opening", File::late});
    Row row{"a share"};
    row.hours = share;
    add(row);
    row.name = "round the clock", row.hours = always, row.file = File::cut, row.stamp = 300;
    add(row);
    // No bar of the chart opens between the two, or the request waits for the closes.
    row = Row{"chart of a share"};
    row.chart = Chart::share;
    add(row);
    row = Row{"without lookahead"};
    row.way = Way::at_the_close;
    add(row);
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows()) ok = check(row) && ok;
    return ok ? 0 : 1;
}
