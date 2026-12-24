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

// "A bar belongs to the chart bar in which it closes, even if it opens earlier" (docs/pages/mtf.md). A chart bar of a
// day or longer closes with the last of its dates that trades, and time_close shows that close. The list of all
// trading days names that date, or the days off and the hours of single dates do. So behind its close the chart bar
// has no bar of another symbol: none of a day off that comes next, none in front of a next day that opens late, and
// none behind an early close. As recorded on TradingView, a chart bar that is cut short shows what ends at the cut.
// The other symbol trades around the clock here, in bars of an hour. It is the same whether the request is known
// before the run or made by the script while it runs, and in an array. With lookahead a request shows the bar that
// opens with the chart bar.
//
// A chart bar within the day ends in front of a break of the hours, and time_close shows that, too. So it is on a
// Saturday that the hours leave out and the list has. There the last bar of the morning was taken with its whole hour,
// and showed the other symbol's bar that ends in the break.
//
// In the first scenes the list joins days 2 and 3 to one, as where the 2nd is off and trades for the 3rd. The hours,
// the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
// A time of a day in UTC, in hours. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int hours) { return 1'736'121'600'000 + (day * 24 + hours) * hour; }

struct ChartBar {
    Stamp opens, closes;
};

struct Scene {
    std::string name;
    const char *type, *hours, *chart;
    std::vector<Stamp> rows;  // of an hour, or the chart's own bars
    std::vector<ChartBar> bars;
    SessionDates days{};  // the list of all trading days
    std::vector<std::int32_t> off{};  // without it: days off, and the hours of single dates
    std::vector<std::pair<std::int32_t, const char*>> own_hours{};
    const char* input = "60";  // the timeframe of the rows
    bool only_the_other = false;  // where time_close goes by a count that has a day off, only the other symbol is asked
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
        Stamp opens, closes, known, made, element, ahead;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0, ahead = 0;

    explicit Host(const Scene& scene) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("60"), input_tf_, false, false, false);
        register_security_lower_tf_eval(1, std::string("TEST:B"), std::string("60"), input_tf_);
        register_security_eval(2, std::string("TEST:B"), std::string("60"), input_tf_, true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 2) ahead = bar.timestamp;
        else if (complete) (id == 0 ? known : element) = bar.timestamp;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "60", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), std::string("60"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back({bar.timestamp, chart_time_close(), known,
                         dynamic_cast<Made&>(service.published(handle)).opened, element, ahead});
    }
};

bool check(const Scene& scene) {
    std::vector<Bar> rows, others;
    std::vector<Stamp> closes;
    for (const Stamp row : scene.rows) rows.push_back({1, 1, 1, 1, 1, row});
    for (Stamp time = at(-7, 0); time < scene.bars.back().closes + 48 * hour; time += hour) {
        others.push_back({1, 1, 1, 1, 1, time});
        closes.push_back(time + hour);
    }
    Host host(scene);
    bool taken = scene.days.empty() || host.set_symbol_calendar(scene.days);
    for (const auto date : scene.off) taken = taken && host.add_session_holiday(date);
    for (const auto& [date, hours] : scene.own_hours) taken = taken && host.add_session_correction(date, hours);
    taken = taken
        && host.set_symbol_feed("TEST:B", "60", others.data(), closes.data(), static_cast<int>(others.size()));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), scene.input, scene.chart);
    if (!taken || !host.last_error().empty() || host.reads.size() != scene.bars.size()) {
        std::cerr << "NOT COMPARED [" << scene.name << "]: expected " << scene.bars.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto told = [](Stamp time) {
        const auto hours = (time - at(-7, 0)) / hour;
        return "day " + std::to_string(hours / 24 - 7) + ", hour " + std::to_string(hours % 24);
    };
    for (std::size_t i = 0; i < scene.bars.size(); ++i) {
        const auto& bar = scene.bars[i];
        const auto& read = host.reads[i];
        const auto compare = [&](const char* what, Stamp got, Stamp expected) {
            if (got == expected) return;
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] chart bar of " << told(bar.opens) << ", " << what
                      << ": expected " << told(expected) << ", got " << told(got) << '\n';
        };
        // The other symbol's bars begin on whole hours.
        const auto last = bar.closes / hour * hour - hour;
        compare("the last hour", read.known, last);
        compare("the last hour, requested during the run", read.made, last);
        compare("the last element", read.element, last);
        if (scene.only_the_other) continue;
        compare("its opening", read.opens, bar.opens);
        compare("time_close", read.closes, bar.closes);
        compare("the hour with lookahead", read.ahead, bar.opens / hour * hour);
    }
    return ok;
}

// Trades from Monday to Friday, in hours of the date. Where a day begins in the evening before, Monday does on Sunday.
// A night apart from the day lasts from 15:00 to 05:00, behind the last date that traded.
struct Market {
    const char *type, *hours, *short_hours;
    int opens, closes, closes_early;
    bool night;
};
}  // namespace

int main() {
    // Days 1 and 11 are off, day 8 opens at 07:00, and day 10 closes at 13:00. The list goes on behind the rows.
    Scene days{"a chart of days", "futures", "0600-1800:23456", "1D", {}, {}};
    for (const int date : {0, 2, 3, 4, 7, 8, 9, 10, 14, 15, 16, 17, 18, 21, 22}) {
        const int opens = date == 8 ? 7 : 6, closes = date == 10 ? 13 : 18;
        if (date != 3) days.days.emplace_back(at(date, opens), at(date == 2 ? 3 : date, closes));
        if (date > 18) continue;
        for (int time = opens; time < closes; ++time) days.rows.push_back(at(date, time));
        if (date != 3) days.bars.push_back({at(date, opens), at(date == 2 ? 3 : date, closes)});
    }

    // The second week ends on Thursday, at 13:00.
    Scene weeks = days;
    weeks.name = "a chart of weeks";
    weeks.chart = "1W";
    weeks.bars = {{at(0, 6), at(4, 18)}, {at(7, 6), at(10, 13)}, {at(14, 6), at(18, 18)}};

    // Every date trades from midnight to midnight, but day 3 opens at 05:00. Of the dates of a year the odd ones
    // open a pair, and day 1 is the seventh of January.
    Scene pairs{"a chart of two days", "crypto", "24x7", "2D", {}, {}};
    for (int date = 1; date < 12; ++date) {
        const int opens = date == 3 ? 5 : 0;
        pairs.days.emplace_back(at(date, opens), at(date + 1, 0));
        if (date > 6) continue;
        for (int time = opens; time < 24; ++time) pairs.rows.push_back(at(date, time));
        if (date % 2) pairs.bars.push_back({at(date, opens), at(date + 2, 0)});
    }

    // Day 5 is a Saturday. The bars of 11:00 and 14:30 last half an hour.
    Scene breaks{"a chart of an hour with a break", "futures", "0900-1130,1230-1500:23456", "60", {}, {}};
    for (const int date : {3, 4, 5, 7, 8, 9}) {
        breaks.days.emplace_back(at(date, 9), at(date, 15));
        if (date > 7) continue;
        for (const int time : {9, 10, 11, 12, 13, 14}) {
            const auto opens = at(date, time) + (time < 12 ? 0 : hour / 2);
            const bool half = time == 11 || time == 14;
            breaks.rows.push_back(opens);
            breaks.bars.push_back({opens, opens + (half ? hour / 2 : hour)});
        }
    }

    bool ok = check(days);
    ok &= check(weeks);
    ok &= check(pairs);
    ok &= check(breaks);

    // Several days count from 1 January, and a day off isn't counted. So it can lie inside a chart bar, as day 14 does
    // in the pair of 11 and 15, or behind its last date, as day 8 behind 4 and 7. Day 2 closes early in front of one,
    // and day 10 closes early at the end of a pair. Where a night stands apart, that of the day behind a day off opens
    // in front of it, and with day 18 or 25 off so does the next week or month.
    constexpr int off[]{3, 8, 14, 18, 22, 25}, early[]{2, 9, 10, 11};
    const struct {
        const char* chart;
        std::vector<std::pair<int, int>> bars;  // the first and the last date that trades in each
    } charts[]{
        {"2D", {{1, 2}, {4, 7}, {9, 10}, {11, 15}, {16, 17}, {21, 23}}},
        {"3D", {{0, 2}, {4, 9}, {10, 15}, {16, 21}, {23, 28}, {29, 31}}},
        {"5D", {{2, 10}, {11, 21}, {23, 30}}},
        {"1W", {{0, 4}, {7, 11}, {15, 17}, {21, 24}, {28, 32}}},
        {"1M", {{-5, 24}, {28, 53}}},
    };
    const auto among = [](const auto& dates, int date) {
        return std::find(std::begin(dates), std::end(dates), date) != std::end(dates);
    };
    const auto trades = [&](int date) { return (date + 7) % 7 < 5 && !among(off, date); };
    constexpr Market markets[]{{"stock", "0900-1600", "0900-1200", 9, 16, 12, false},
                               {"futures", "1700-1600", "1700-1200", -7, 16, 12, false},
                               {"futures", "1500-0500,0900-1400", "1500-0500,0900-1200", 9, 14, 12, true}};
    for (const Market& market : markets) {
        const auto opening = [&](int date) {
            if (!market.night) return at(date, market.opens);
            do --date; while (!trades(date));
            return at(date, 15);
        };
        const auto closes = [&](int date) {
            return at(date, among(early, date) ? market.closes_early : market.closes);
        };
        for (const auto& [chart, bars] : charts)
            for (const bool listed : {false, true})
                for (const bool own : {false, true}) {
                    Scene scene{std::string(market.hours) + ", a chart of " + chart + (own ? " from its own bars" : "")
                                    + (listed ? ", by the list" : ", by single dates"),
                                market.type, market.hours, chart, {}, {}};
                    for (const auto& [from, to] : bars) scene.bars.push_back({opening(from), closes(to)});
                    const auto hours_from = [&](Stamp from, Stamp to) {
                        for (Stamp time = from; time < to; time += hour) scene.rows.push_back(time);
                    };
                    const int last = bars.back().second;
                    for (int date = bars.front().first; date <= last + 14; ++date) {
                        if (!trades(date)) continue;
                        if (listed) scene.days.emplace_back(opening(date), closes(date));
                        if (own || date > last) continue;
                        if (market.night) hours_from(opening(date), opening(date) + 14 * hour);
                        hours_from(at(date, market.opens), closes(date));
                    }
                    if (own) {
                        scene.input = chart;
                        for (const auto& bar : scene.bars) scene.rows.push_back(bar.opens);
                    }
                    if (!listed) {
                        for (const int date : off) scene.off.push_back(20250106 + date);
                        for (const int date : early) scene.own_hours.emplace_back(20250106 + date, market.short_hours);
                    }
                    ok &= check(scene);
                }
    }

    // Days off that nobody told: the rows show where such a bar ends. A run that hears of one date, here of the early
    // close of day 2, counts every weekday. So the pair of 7 and 8 has a day off at its end, and is over with day 7. A
    // run that hears of none counts the dates with rows, but the hours take the night that opens day 11 for the day
    // off in front of it. The three days of 8, 9 and 11 are over with day 11.
    const struct {
        const char* chart;
        bool told;
        int before;  // the date that traded ahead of the first one
        std::vector<int> dates;
        std::vector<std::pair<int, int>> bars;
    } untold[]{
        {"2D", true, 0, {1, 2, 3, 4, 7, 9, 10, 11, 14}, {{1, 2}, {3, 4}, {7, 7}, {9, 10}, {11, 14}}},
        {"3D", false, -3, {0, 1, 2, 3, 4, 7, 8, 9, 11, 14, 15, 16}, {{0, 2}, {3, 7}, {8, 11}, {14, 16}}},
    };
    for (const Market& market : markets)
        for (const auto& [chart, told, first_before, dates, bars] : untold)
            for (const bool by_days : {false, true}) {
                // In the hours of that night day 8 has rows, and counts with them.
                if (market.night && told && !by_days) continue;
                Scene scene{std::string(market.hours) + ", a chart of " + chart + " joined from "
                                + (by_days ? "days" : "hours") + " beside a day off that nobody told",
                            market.type, market.hours, chart, {}, {}};
                const auto closes = [&, told = told](int date) {
                    return at(date, told && date == 2 ? market.closes_early : market.closes);
                };
                const auto hours_from = [&](Stamp from, Stamp to) {
                    for (Stamp time = from; time < to; time += hour) scene.rows.push_back(time);
                };
                int before = first_before;
                for (const int date : dates) {
                    const auto night = at(before, 15), opens = market.night ? night : at(date, market.opens);
                    if (by_days) scene.rows.push_back(told ? at(date, 0) : opens);
                    if (!by_days && market.night) hours_from(night, night + 14 * hour);
                    if (!by_days) hours_from(at(date, market.opens), closes(date));
                    before = date;
                }
                for (const auto& [from, to] : bars) scene.bars.push_back({at(from, 0), closes(to)});
                if (told) scene.own_hours.emplace_back(20250108, market.short_hours);
                if (by_days) scene.input = "1D";
                scene.only_the_other = true;
                ok &= check(scene);
            }

    // A night can also open on the evening before its own date, as that of corn does, and not behind the last date
    // that traded. Behind day 3, which is off in the first row, that is the evening of day 3 itself, and behind Friday,
    // day 11, the Sunday's. The bar in front of it is over with its own last date all the same, whether the day off is
    // told or only the rows show it. Before this it went on to the usual close of the day off.
    enum class Told { by_date, by_list, not_told };
    const struct {
        const char* chart;
        int off;
        std::vector<std::pair<int, int>> bars;
    } evenings[]{{"2D", 3, {{1, 2}, {4, 7}, {8, 9}}}, {"3D", 11, {{3, 7}, {8, 10}, {14, 16}}}};
    for (const char* hours : {"1900-0700,0900-1300", "1900-0700,0900-1300:23456"})
        for (const auto told : {Told::by_date, Told::by_list, Told::not_told})
            for (const auto& [chart, off_date, bars] : evenings) {
                const char* const how = told == Told::by_date ? ", a day off told by its date"
                    : told == Told::by_list ? ", a day off told by the list" : ", a day off that nobody told";
                Scene scene{std::string(hours) + ", a chart of " + chart + how, "futures", hours, chart, {}, {}};
                const int last = bars.back().second;
                for (int date = bars.front().first; date <= last + 14; ++date) {
                    if (date % 7 > 4 || date == off_date) continue;
                    if (told == Told::by_list) scene.days.emplace_back(at(date - 1, 19), at(date, 13));
                    if (date > last) continue;
                    for (int time = -5; time < 13; ++time)
                        if (time < 7 || time > 8) scene.rows.push_back(at(date, time));
                }
                for (const auto& [from, to] : bars) scene.bars.push_back({at(from - 1, 19), at(to, 13)});
                if (told == Told::by_date) scene.off.push_back(20250106 + off_date);
                scene.only_the_other = true;
                ok &= check(scene);
            }
    return ok ? 0 : 1;
}
