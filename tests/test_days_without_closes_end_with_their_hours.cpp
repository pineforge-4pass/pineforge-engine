#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file of another symbol's days can come without closes. Each of them lasts 24 hours then ("Each bar's close is its
// open plus the timeframe", docker/README.md). A share's day ends hours before, so a chart of days showed it one day
// late. Where the symbol's hours are told and a day is stamped exactly at its opening, the hours tell its end. A short
// day that is told has its own, and beside early and late trading the regular hours count. "On each chart bar the site
// sees the last bar of the other symbol that has closed by the chart bar's close" (docs/pages/mtf.md), and `time_close`
// inside the request is that end.
//
// Behind a weekend a market with a night apart from the day opens Monday on Friday's evening. That day lasts longer
// than 24 hours, and no chart may have its price before Monday. So it is behind a day off: its night counts for the
// next date, and the file has one bar for the two, stamped on the evening in front of the day off. Other markets trade
// by day on it, too, and the exchange joins that with the next date. Nobody has told the run of it. But the file goes
// on without a bar at the next opening, so this one is over with the date ahead of the bar that follows. A share trades
// within one date, and there a date without a bar joins nothing.
//
// All other days keep what they have: a close that the file gives, days stamped at midnight, and those of a symbol
// whose hours nobody has told.
//
// A coin's chart of half hours tells when a day shows, and the share's own chart of days shows each day on itself. The
// dates and the prices are made up: each day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, half_hour = 30 * minute, whole_day = 1440 * minute;
// Days are counted from 1 January 1970. This one is Monday, 2 December 2024, in winter time everywhere here.
constexpr int monday = 20'059, first_date = monday - 14, last_date = monday + 11;
constexpr int thanksgiving = monday - 4, day_behind = monday - 3;  // off, and a short one
constexpr bool weekday(int day) { return (day + 3) % 7 < 5; }

// What the market does on Thanksgiving: it trades as always, rests, or has one bar for it and the day behind it. And
// whether the run is told of that date, and that the day behind it is short.
enum class Off { never, told, untold, joined };
struct Market {
    const char *name, *zone, *hours;
    // In minutes from the date's midnight in UTC, the opening from that of the trading date before if a night is apart.
    int opens, closes, closes_early;
    bool night_apart;
    Off off;
    const char* regular_hours = "";  // of days that begin with early trading
};
constexpr Market markets[]{
    {"a share", "America/New_York", "0930-1600", 870, 1260, 1080, false, Off::told},
    {"a share with early and late trading", "America/New_York", "0400-2000", 870, 1260, 0, false, Off::never,
     "0930-1600"},
    {"a future that opens on the evening before", "America/Chicago", "1700-1600", -60, 1320, 0, false, Off::never},
    {"a future with a night apart", "Asia/Taipei", "1500-0500,0845-1345", 420, 345, 0, true, Off::never},
    {"a share with a day off that nobody told", "America/New_York", "0930-1600", 870, 1260, 1260, false, Off::untold},
    {"a future with a night apart and such a day off", "Asia/Taipei", "1500-0500,0845-1345", 420, 345, 345, true,
     Off::untold},
    {"the same with the weekday of each night", "Asia/Taipei", "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2",
     420, 345, 345, true, Off::untold},
    {"a future whose day off is joined with the next date", "America/Chicago", "1700-1600", -60, 1320, 1320, false,
     Off::joined},
};
constexpr const Market& share = markets[0];

enum class File { without_closes, own_closes, at_midnight };
constexpr const char* file_names[]{"no closes", "closes of its own", "no closes, stamped at midnight"};
// The hours can be told before the days are handed in or behind them, or not at all.
enum class Told { before, behind, never };
constexpr const char* told_names[]{"hours told", "hours told behind the days", "nobody told the hours"};

struct Scene {
    Market market;
    File file;
    Told told;
    bool short_day_told, lent, chart_of_days;

    std::string name() const {
        return std::string("days of ") + market.name + " with " + file_names[static_cast<int>(file)] + ", "
            + told_names[static_cast<int>(told)] + (short_day_told ? "" : ", but not the short day")
            + (lent ? ", lent" : "") + (chart_of_days ? ", a chart of days" : ", a coin's chart of half hours");
    }
};

struct Day {
    Bar bar;
    Stamp opens, closes;  // when it trades
    Stamp given;          // the close that is handed in
    Stamp ends;           // the one that counts
};
std::vector<Day> days_of(const Scene& scene) {
    const auto& market = scene.market;
    std::vector<Day> days;
    int before = first_date - 3;
    for (int date = first_date; date <= last_date; ++date) {
        if (!weekday(date) || (market.off != Off::never && date == thanksgiving)) continue;
        const bool early = market.off != Off::never && date == day_behind;
        const int opens_on = market.night_apart ? before
            : market.off == Off::joined && date == day_behind ? thanksgiving : date;
        Day day;
        day.opens = opens_on * whole_day + market.opens * minute;
        day.closes = date * whole_day + (early ? market.closes_early : market.closes) * minute;
        const double number = static_cast<double>(days.size() + 1);
        const Stamp stamp = scene.file == File::at_midnight ? date * whole_day : day.opens;
        day.bar = {number, number, number, number, 1, stamp};
        // A close of its own can be another one than that of the hours.
        day.given = scene.file == File::own_closes ? day.closes - 45 * minute : stamp + whole_day;
        const bool by_hours = scene.file == File::without_closes && scene.told != Told::never;
        const Stamp usual = date * whole_day + market.closes * minute;
        day.ends = !by_hours ? day.given : scene.short_day_told ? day.closes : usual;
        days.push_back(day);
        before = date;
    }
    return days;
}

struct Look {
    double price = 0;
    Stamp closes = 0;  // time_close inside the request

    bool operator==(const Look& other) const { return price == other.price && closes == other.closes; }
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// The request is known before the run, and the same one is made again during it.
struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    std::vector<double> made;

    explicit Script(bool chart_of_days) {
        set_syminfo_type(chart_of_days ? "stock" : "crypto");
        set_syminfo_timezone(chart_of_days ? share.zone : "UTC");
        set_syminfo_session(chart_of_days ? share.hours : "24x7");
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first days of the other symbol count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>((first_date - 40) * whole_day));
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("1D"), input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { now_ = {bar.close, time_close()}; }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        looks.push_back(now_);
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "1D", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), std::string("1D"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        made.push_back(dynamic_cast<Made&>(service.published(handle)).price);
    }

    Look now_;
};

std::string moment(Stamp time) {
    constexpr const char* names[]{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
    const auto day = time / whole_day, minutes = time % whole_day / minute;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return std::string(names[(day + 3) % 7]) + " in week " + std::to_string((day - first_date) / 7 + 1) + ", "
        + two(minutes / 60) + ':' + two(minutes % 60) + " UTC";
}

bool check(const Scene& scene) {
    const auto days = days_of(scene);
    std::vector<Bar> bars, chart;
    std::vector<Stamp> closes, ends;  // of the file, and when each chart bar ends
    for (const Day& day : days) {
        bars.push_back(day.bar);
        closes.push_back(day.given);
        if (!scene.chart_of_days) continue;
        chart.push_back({1, 1, 1, 1, 1, day.opens});
        ends.push_back(day.closes);
    }
    for (Stamp time = first_date * whole_day; !scene.chart_of_days && time < (last_date + 3) * whole_day;
         time += half_hour) {
        chart.push_back({1, 1, 1, 1, 1, time});
        ends.push_back(time + half_hour);
    }

    Script script(scene.chart_of_days);
    bool taken = true;
    if (scene.chart_of_days)
        taken = script.add_session_holiday(20241128) && script.add_session_correction(20241129, "0930-1300");
    const auto tell = [&] {
        const auto fact = [&](const char* field, const char* text) {
            taken = taken && script.set_symbol_facts("TEST:B", field, text);
        };
        fact("timezone", scene.market.zone);
        fact("session", scene.market.hours);
        if (*scene.market.regular_hours) {
            fact("session_kind", "extended");
            fact("regular_hours", scene.market.regular_hours);
        }
        if (scene.market.off != Off::told) return;
        fact("session_holidays", "20241128");
        if (scene.short_day_told) fact("session_corrections", "20241129=0930-1300");
    };
    if (scene.told == Told::before) tell();
    const auto count = static_cast<int>(bars.size());
    taken = taken && (scene.lent
        ? script.set_symbol_feed_borrowed("TEST:B", "1D", bars.data(), closes.data(), count)
        : script.set_symbol_feed("TEST:B", "1D", bars.data(), closes.data(), count));
    if (scene.told == Told::behind) tell();
    const std::string timeframe = scene.chart_of_days ? "1D" : "30";
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!taken || !script.last_error().empty() || script.looks.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << scene.name() << "]: expected " << chart.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0, early = 0;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        Look right;
        for (const Day& day : days)
            if (day.ends <= ends[i]) right = {day.bar.close, day.ends};
        const Look& got = script.looks[i];
        if (got == right && script.made[i] == right.price) continue;
        early += got.price > right.price || script.made[i] > right.price;
        if (wrong++) continue;
        std::cerr << "FAIL [" << scene.name() << "] chart bar of " << moment(chart[i].timestamp) << ": expected day "
                  << right.price << " that closes on " << moment(right.closes) << ", got day " << got.price << ", "
                  << moment(got.closes) << ", and day " << script.made[i] << " by the request made during the run";
    }
    if (wrong)
        std::cerr << "; wrong on " << wrong << " of " << chart.size() << " chart bars, on " << early
                  << " of them ahead of its time\n";
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const File file : {File::without_closes, File::own_closes, File::at_midnight})
            for (const Told told : {Told::before, Told::behind, Told::never}) {
                // From when on a date alone of such a market counts is another question.
                if (file == File::at_midnight && told != Told::never && &market != &share) continue;
                for (const bool lent : {false, true}) ok &= check({market, file, told, true, lent, false});
            }
    ok &= check({share, File::without_closes, Told::before, false, false, false});
    // The share's own chart shows each day on itself.
    ok &= check({share, File::without_closes, Told::before, true, false, true});
    ok &= check({share, File::without_closes, Told::behind, true, true, true});
    ok &= check({share, File::own_closes, Told::before, true, false, true});
    return ok ? 0 : 1;
}
