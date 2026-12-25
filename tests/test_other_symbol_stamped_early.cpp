#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A stamp at an hour at which they open or close is the bar's own" (docs/pages/mtf.md). A file can stamp each day,
// week or month of another symbol at the close in front of it, as at 17:00 beside the hours 1800-1700. With lookahead
// a request shows such a bar from its stamp on, before that market opens. If a chart bar within the day opens in
// between, the run says so once: `other_symbol_stamped_early` (docs/pages/report-schema.md). Stamped at its opening
// each bar shows only from there on, and the run is silent.
//
// "A chart bar of a day or longer is over before the script sees it. So there the run warns only if a whole one lies in
// the pause, such as a Saturday's on a chart round the clock" (docs/pages/mtf.md). A request around this one gives its
// bar out at the end of that bar, too. If it looks ahead itself, the first chart bar inside shows it.
//
// The dates and the hours are made up. The k-th bar of a file opens at the price k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The zone lies five hours behind UTC. Date 0 is Monday, 1 January 2029. The files have six weeks.
constexpr const char *zone = "Etc/GMT+5", *other = "TEST:OTHER";
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int dates = 42, whole_day = 1440;
constexpr Stamp at(int date, int minutes) {
    return ((first_date + date) * whole_day + minutes + 300) * Stamp{60'000};
}
constexpr int weekday(int date) { return (date + 7) % 7; }  // Monday is 0

// The hours of a market, in minutes from the midnight of a day's own date. An evening before it is negative.
struct Hours {
    const char* text;
    int opens, closes;
};
constexpr Hours night{"1800-1700", -360, 1020}, later_night{"1700-1600", -420, 960}, no_gap{"1700-1700", -420, 1020};
constexpr Hours share{"0930-1600", 570, 960}, always{"24x7", 0, whole_day}, far_east{"1900-0100", -300, 60};

enum class File {
    evening_before,  // at the hour of the close, on the date before
    last_close,      // at the last close in front, a Monday's on the Friday
    openings,
    dates,           // at midnight
};
// How the script asks: with lookahead, without it, while it runs, or with lookahead inside its request for the chart's
// own days, which looks ahead as well or not.
enum class Way { ahead, at_the_close, made, inside_ahead, inside };

struct Row {
    const char* name;
    File file = File::evening_before;
    char unit = 'D';
    int minutes_early = 0;       // 0: the run says nothing
    int date = 0, stamped = 0;   // when the first bar is stamped that shows too early: a date and minutes of it
    int second_shows = -1;       // from which hour of date 0 on the chart shows the file's second bar, if asked
    Hours hours = night;
    Hours chart = always;
    bool chart_of_days = false;
    Way way = Way::ahead;
};

struct Bars {
    std::vector<Bar> bars;
    std::vector<Stamp> closes;
    void add(Stamp stamp, Stamp close) {
        const auto price = static_cast<double>(bars.size() + 1);
        bars.push_back({price, price, price, price, 1, stamp});
        closes.push_back(close);
    }
};

Bars file_of(const Row& row) {
    Bars file;
    const auto& hours = row.hours;
    const bool every_day = hours.closes == whole_day;
    // A bar from the first date to the last one that trades.
    const auto add = [&](int first, int last) {
        const int back = row.file == File::last_close && weekday(first) == 0 ? 3 : 1;
        const auto stamp = row.file == File::openings ? at(first, hours.opens)
            : row.file == File::dates ? at(first, 0) : at(first - back, hours.closes);
        file.add(stamp, at(last, hours.closes));
    };
    if (row.unit == 'W') {
        for (int first = 0; first < dates; first += 7) add(first, first + 4);
    } else if (row.unit == 'M') {
        add(0, 30);
        add(31, 58);
    } else {
        for (int date = 0; date < dates; ++date)
            if (every_day || weekday(date) < 5) add(date, date);
    }
    return file;
}

Bars chart_of(const Row& row) {
    Bars chart;
    for (int date = 0; date < dates; ++date) {
        if (row.chart.closes != whole_day && weekday(date) >= 5) continue;
        for (int minutes = row.chart.opens; minutes < row.chart.closes; minutes += 60) {
            chart.add(at(date, minutes), 0);
            if (row.chart_of_days) break;
        }
    }
    return chart;
}

struct Script final : source::PineStrategyHost {
    const Row& row;
    int calculated = 0;
    Stamp second_bar_shows = 0;  // the first chart bar on which the request shows the file's second bar

    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        const bool asks;  // whether it asks for the other symbol on each of its bars
        Made(Script& host, source::PineRuntimeSecurityCursor made, bool asks_too)
            : script(host), cursor(std::move(made)), asks(asks_too) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar&, bool) {
                if (!asks) return;
                const source::PineRuntimeSecurityScope body(script, cursor);
                script.ask_for_other();
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Row& played) : row(played) {
        set_syminfo_timezone(zone);
        set_syminfo_session(row.chart.text);
        configure_pine_strategy(source::PineStrategyConfig{});
        runtime_contexts().enable_history();
    }

private:
    double price_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (row.way == Way::ahead || row.way == Way::at_the_close)
            register_security_eval(1, std::string(other), std::string(1, row.unit), input_tf_, row.way == Way::ahead,
                                   false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { price_ = bar.open; }
    void ask_for_other() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(*this, make_runtime_security_cursor(
                std::string(other), std::string(1, row.unit), true, false, false), false);
        });
        service.advance(handle, runtime_security_frontier());
    }
    void ask_for_own_days() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({2, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(*this, make_runtime_security_cursor(
                std::string("D"), row.way == Way::inside_ahead, false, false), true);
        });
        service.advance(handle, runtime_security_frontier());
    }
    void on_source_bar(const Bar& bar) override {
        if (row.way == Way::made) ask_for_other();
        if (row.way == Way::inside_ahead || row.way == Way::inside) ask_for_own_days();
        if (price_ >= 2 && !second_bar_shows) second_bar_shows = bar.timestamp;
        ++calculated;
    }
};

int count(const Bars& file) { return static_cast<int>(file.bars.size()); }

// What the run says of it, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "other_symbol_stamped_early") out += warning.dump();
    return out;
}

std::string time_of(int date, int minutes) {
    date += minutes / whole_day;
    minutes %= whole_day;
    const auto day = native_calendar::native_civil_date(first_date + date);
    char text[80];
    std::snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d", static_cast<int>(day.year),
                  static_cast<int>(day.month), static_cast<int>(day.day), minutes / 60, minutes % 60);
    return text;
}

std::string words_for(const Row& row) {
    if (!row.minutes_early) return {};
    const std::string name = row.unit == 'D' ? "day" : row.unit == 'W' ? "week" : "month";
    const auto stamp = time_of(row.date, row.stamped), opens = time_of(row.date, row.stamped + row.minutes_early);
    const auto later = row.minutes_early % 60 ? std::to_string(row.minutes_early) + " minutes"
        : std::to_string(row.minutes_early / 60) + (row.minutes_early == 60 ? " hour" : " hours");
    return R"({"args":{"hint":"The bar of a )" + name + " of " + other + " is stamped at " + stamp
        + ", while its market is shut. By its hours that market opens at " + opens + ", " + later
        + " later. With lookahead the script sees each such bar from its stamp on, ahead of the opening. Stamp each bar"
          R"( at its opening to see it only from there on.","minutes_early":)" + std::to_string(row.minutes_early)
        + R"(,"opens":")" + opens + R"(","session":")" + row.hours.text + R"(","stamp":")" + stamp
        + R"(","symbol":")" + other + R"(","timeframe":"1)" + row.unit
        + R"("},"code":"other_symbol_stamped_early"})";
}

bool check(const Row& row) {
    const auto chart = chart_of(row), file = file_of(row);
    Script script(row);
    const bool taken = script.set_symbol_facts(other, "timezone", zone)
        && script.set_symbol_facts(other, "session", row.hours.text)
        && script.set_symbol_feed(other, std::string(1, row.unit), file.bars.data(), file.closes.data(), count(file));
    const std::string timeframe = row.chart_of_days ? "1D" : "60";
    if (taken) script.run(chart.bars.data(), count(chart), timeframe, timeframe);
    if (!taken || !script.last_error().empty() || script.calculated != count(chart)) {
        std::cerr << "NOT COMPARED [" << row.name << "]: expected " << count(chart) << " calculations, got "
                  << script.calculated << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto expected = words_for(row), got = told_by(script);
    if (got != expected) {
        ok = false;
        std::cerr << "FAIL [" << row.name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
                  << (got.empty() ? "nothing" : got) << '\n';
    }
    if (row.second_shows >= 0 && script.second_bar_shows != at(0, row.second_shows * 60)) {
        ok = false;
        std::cerr << "FAIL [" << row.name << "]: expected the second bar from " << row.second_shows
                  << ":00 on, got it " << (script.second_bar_shows - at(0, 0)) / 60'000 << " minutes behind midnight\n";
    }
    return ok;
}

std::vector<Row> rows() {
    std::vector<Row> all;
    // The chart begins at midnight of date 0. So the first bar that shows too early there is that of date 1, of the
    // second week or of February.
    Row row{"days at the close in front"};
    row.minutes_early = 60, row.date = 0, row.stamped = 1020, row.second_shows = 17;
    all.push_back(row);
    row.name = "other hours", row.hours = later_night, row.stamped = 960, row.second_shows = 16;
    all.push_back(row);
    // A share opens behind midnight. So the first bar of all shows too early there, stamped on the Sunday.
    row.name = "a share", row.hours = share, row.minutes_early = 1050, row.date = -1;
    all.push_back(row);
    row = Row{"made while the script runs"};
    row.way = Way::made, row.minutes_early = 60, row.stamped = 1020;
    all.push_back(row);
    row = Row{"weeks"};
    row.unit = 'W', row.minutes_early = 60, row.date = 6, row.stamped = 1020;
    all.push_back(row);
    row.name = "weeks at the last close", row.file = File::last_close, row.minutes_early = 2940, row.date = 4;
    all.push_back(row);
    row = Row{"months"};
    row.unit = 'M', row.minutes_early = 60, row.date = 30, row.stamped = 1020;
    all.push_back(row);

    // A Saturday round the clock is over on the day before that market opens.
    row = Row{"a chart of days, days at the last close", File::last_close};
    row.chart_of_days = true, row.minutes_early = 2940, row.date = 4, row.stamped = 1020, row.second_shows = 24;
    all.push_back(row);
    row.name = "a chart of days, weeks at the last close", row.unit = 'W', row.second_shows = 120;
    all.push_back(row);
    // So is each day of a market in the Far East, on the first date already.
    row = Row{"a chart of days that end before a share opens"};
    row.hours = share, row.chart = far_east, row.chart_of_days = true;
    row.minutes_early = 1050, row.date = -1, row.stamped = 960, row.second_shows = 19;
    all.push_back(row);
    // This market opens an hour ahead of the other one, and a request for its days that looks ahead shows them then.
    row = Row{"inside a day that looks ahead"};
    row.chart = later_night, row.way = Way::inside_ahead, row.minutes_early = 60, row.date = -1, row.stamped = 1020;
    all.push_back(row);
    row = Row{"inside a day that is over", File::last_close};
    row.way = Way::inside, row.minutes_early = 2940, row.date = 4, row.stamped = 1020;
    all.push_back(row);

    // Each bar at its opening shows from there on.
    row = Row{"openings", File::openings};
    row.second_shows = 18;
    all.push_back(row);
    for (const char unit : {'W', 'M'}) {
        row = Row{unit == 'W' ? "weeks at their openings" : "months at their openings", File::openings, unit};
        all.push_back(row);
    }
    // A stamp with a date alone stands for the opening of that date, and may lie inside the session.
    all.push_back(Row{"dates", File::dates});
    row = Row{"dates of a share", File::dates};
    row.hours = share;
    all.push_back(row);
    // No chart bar opens in between, a chart bar holds the whole day, or the request waits for the closes.
    row = Row{"a chart with the same pause"};
    row.chart = night;
    all.push_back(row);
    row = Row{"a chart of days"};
    row.chart_of_days = true;
    all.push_back(row);
    row.name = "a chart of days that opens in the pause", row.chart = later_night, row.second_shows = 17;
    all.push_back(row);
    row = Row{"inside a day that opens in the pause"};
    row.chart = later_night, row.way = Way::inside;
    all.push_back(row);
    row = Row{"without lookahead"};
    row.way = Way::at_the_close;
    all.push_back(row);
    // The hours leave no pause.
    row = Row{"hours that meet"};
    row.hours = no_gap;
    all.push_back(row);
    row = Row{"round the clock", File::openings};
    row.hours = always;
    all.push_back(row);
    return all;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows()) ok = check(row) && ok;
    return ok ? 0 : 1;
}
