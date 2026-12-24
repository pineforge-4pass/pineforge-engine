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

// A file can stamp its days, weeks and months at midnight, by the exchange's clock or by UTC. Such a stamp carries only
// a date, and lies ahead of the session of that date, in the time that the hours count for the day before. The chart
// bar ends with its own last date all the same: "A chart bar of days, weeks or months ends with its last day"
// (docs/pages/mtf.md), and time_close shows that close. So it has the other symbol up to there, not up to the close of
// the day before, and nothing from behind an early close or of a day off at its end. The list of all trading days
// names them, or the days off and the hours of single dates do. It is the same for the chart's own bars and for weeks
// and months that the run joins from such days, whether the request is known before the run or made by the script while
// it runs, and in an array.
//
// One other symbol trades around the clock, in bars of an hour. The other one has days: its bar of a date closes with
// the chart's own. The hours, the dates and the prices are made up.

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

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) opened = bar.timestamp; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Read {
        Stamp closes, known, made, element, date;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0, date = 0;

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
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) (id == 0 ? known : id == 1 ? element : date) = bar.timestamp;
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
        reads.push_back({chart_time_close(), known, made, element, date});
    }
};

bool check(const Scene& scene) {
    const Market& market = scene.market;
    const int first = scene.bars.front().first, last = scene.bars.back().second;
    const auto stamp = [&](int date) {
        return scene.stamped == Stamped::opening ? market.opening(date)
            : scene.stamped == Stamped::midnight ? market.local(date, 0) : at(date, 0);
    };
    std::vector<Bar> rows, hours, days;
    std::vector<Stamp> hour_closes, day_closes;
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
        && host.set_symbol_feed("TEST:C", "1D", days.data(), day_closes.data(), static_cast<int>(days.size()));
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
    return ok ? 0 : 1;
}
