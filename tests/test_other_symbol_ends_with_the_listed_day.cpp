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

// "A bar belongs to the chart bar in which it closes, even if it opens earlier" (docs/pages/mtf.md). A chart bar of a
// day or longer closes with the last of its dates that trades, and time_close shows that close. The list of all
// trading days names that date, or the days off and the hours of single dates do. So behind its close the chart bar
// has no bar of another symbol: none of a day off that comes next, none in front of a next day that opens late, and
// none behind an early close. As recorded on TradingView, a chart bar that is cut short shows what ends at the cut.
// The other symbol trades around the clock here, in bars of an hour. It is the same whether the request is known
// before the run or made by the script while it runs, and in an array. With lookahead a request shows the bar that
// opens with the chart bar: an hour and, on a chart of a day or longer, a day.
//
// A chart bar within the day ends in front of a break of the hours, and time_close shows that, too. So it is on a
// Saturday that the hours leave out and the list has. There the last bar of the morning was taken with its whole hour,
// and showed the other symbol's bar that ends in the break. A Saturday that nobody has told the run ends with the usual
// close, and its last bar of two or four hours showed what ends behind that.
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
    bool may_lag = false;  // a request made during the run can show an older hour here, and an array nothing new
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
        Stamp opens, closes, known, made, element, ahead, day_ahead;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0, ahead = 0, day_ahead = 0;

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
        register_security_eval(3, std::string("TEST:B"), std::string("1D"), input_tf_, true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id > 1) (id == 2 ? ahead : day_ahead) = bar.timestamp;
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
                         dynamic_cast<Made&>(service.published(handle)).opened, element, ahead, day_ahead});
    }
};

bool check(const Scene& scene) {
    constexpr Stamp whole_day = 24 * hour;
    std::vector<Bar> rows, others, days;
    std::vector<Stamp> closes, day_closes;
    for (const Stamp row : scene.rows) rows.push_back({1, 1, 1, 1, 1, row});
    for (Stamp time = at(-7, 0); time < scene.bars.back().closes + 2 * whole_day; time += hour) {
        others.push_back({1, 1, 1, 1, 1, time});
        closes.push_back(time + hour);
        if (time % whole_day) continue;
        days.push_back({1, 1, 1, 1, 1, time});
        day_closes.push_back(time + whole_day);
    }
    Host host(scene);
    bool taken = scene.days.empty() || host.set_symbol_calendar(scene.days);
    for (const auto date : scene.off) taken = taken && host.add_session_holiday(date);
    for (const auto& [date, hours] : scene.own_hours) taken = taken && host.add_session_correction(date, hours);
    taken = taken
        && host.set_symbol_feed("TEST:B", "60", others.data(), closes.data(), static_cast<int>(others.size()))
        && host.set_symbol_feed("TEST:B", "1D", days.data(), day_closes.data(), static_cast<int>(days.size()));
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
        if (!bar.may_lag || read.made > last) compare("the last hour, requested during the run", read.made, last);
        if (!bar.may_lag || read.element > last) compare("the last element", read.element, last);
        if (scene.only_the_other) continue;
        compare("its opening", read.opens, bar.opens);
        compare("time_close", read.closes, bar.closes);
        compare("the hour with lookahead", read.ahead, bar.opens / hour * hour);
        if (std::string(scene.chart).find_first_of("DWM") != std::string::npos)
            compare("the day with lookahead", read.day_ahead, bar.opens / whole_day * whole_day);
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

// A share's chart of weeks beside the weeks of a future, each from its exchange's own bars.
struct Weeks final : source::PineStrategyHost {
    std::vector<std::pair<Stamp, Stamp>> reads;  // time_close, and the opening of the future's week
    Stamp shown = 0;

    Weeks() {
        set_syminfo_type("stock");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600");
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first week of the future counts.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(-2000, 0)));
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("1W"), input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown = bar.timestamp;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override { reads.emplace_back(chart_time_close(), shown); }
};

// Recorded on TradingView over fifteen hundred weeks without an exception: a week shows the last week of the other
// symbol whose time_close isn't behind its own one. The future closes an hour after the share, so an ordinary week
// shows the one before. So does the week of a Good Friday, for the future's ends an hour or a day after Thursday's
// close of the share. Ahead of Christmas in 2020 the future's week ended at 13:45 on the Thursday, and the share's bar
// at 16:00: that one shows the same week. These dates and hours are real, and the run is told of the Friday.
bool weeks_of_a_day_off() {
    struct Week {
        int year, month, day;  // the Friday that is off
        int behind_utc;        // the hours of New York's clock
        int ends_on, ends_at;  // the future's last day of the week, 3 is Thursday, in minutes
        bool same;
    };
    constexpr int an_hour_later = 17 * 60, a_day_later = 9 * 60 + 15, christmas = 13 * 60 + 45;
    constexpr Week weeks[]{
        {2023, 4, 7, 4, 3, an_hour_later, false},  {2023, 4, 7, 4, 4, a_day_later, false},
        {2024, 3, 29, 4, 3, an_hour_later, false}, {2024, 3, 29, 4, 4, a_day_later, false},
        {2025, 4, 18, 4, 3, an_hour_later, false}, {2025, 4, 18, 4, 4, a_day_later, false},
        {2026, 4, 3, 4, 3, an_hour_later, false},  {2026, 4, 3, 4, 4, a_day_later, false},
        {2020, 12, 25, 5, 3, christmas, true}};
    bool ok = true;
    for (const Week& week : weeks)
        for (const bool listed : {true, false}) {
            const Stamp friday = native_calendar::native_civil_days(week.year, week.month, week.day);
            // A time of New York in minutes, on a day counted from the Monday of that week.
            const auto time = [&](int day, int minutes) {
                return ((friday - 4 + day) * 1440 + minutes + 60 * week.behind_utc) * 60'000;
            };
            std::vector<Bar> rows, future;
            std::vector<Stamp> closes;
            SessionDates days;
            for (int monday = -21; monday <= 7; monday += 7) {
                future.push_back({1, 1, 1, 1, 1, time(monday - 1, 18 * 60)});
                closes.push_back(monday ? time(monday + 4, 17 * 60) : time(week.ends_on, week.ends_at));
                if (monday > -21) rows.push_back({1, 1, 1, 1, 1, time(monday, 570)});
            }
            for (int day = -21; day < 21; ++day)
                if ((day + 21) % 7 < 5 && day != 4) days.emplace_back(time(day, 570), time(day, 960));
            Weeks host;
            const std::int32_t off = week.year * 10000 + week.month * 100 + week.day;
            const bool taken = (listed ? host.set_symbol_calendar(days) : host.add_session_holiday(off))
                && host.set_symbol_feed("TEST:B", "1W", future.data(), closes.data(), static_cast<int>(future.size()));
            if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "1W", "1W");
            const std::string name = "the week in front of " + std::to_string(off)
                + (listed ? ", by the list" : ", by its date") + ", the future's until day "
                + std::to_string(week.ends_on) + ", minute " + std::to_string(week.ends_at);
            if (!taken || !host.last_error().empty() || host.reads.size() != rows.size()) {
                std::cerr << "NOT COMPARED [" << name << "]: got " << host.reads.size() << " chart bars and '"
                          << host.last_error() << "'\n";
                return false;
            }
            for (std::size_t bar = 0; bar < rows.size(); ++bar) {
                const bool its = bar == 2;  // the week of that Friday
                const auto& [ends, shown] = host.reads[bar];
                const auto wanted = future[bar + (its && week.same ? 1 : 0)].timestamp;
                if (shown != wanted) {
                    ok = false;
                    std::cerr << "FAIL [" << name << "] chart bar " << bar << ": expected the future's week of "
                              << wanted << ", got " << shown << '\n';
                }
                if (its && ends != time(3, 960)) {
                    ok = false;
                    std::cerr << "FAIL [" << name << "] time_close: expected " << time(3, 960) << ", got " << ends
                              << '\n';
                }
            }
        }
    return ok;
}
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
    ok &= weeks_of_a_day_off();

    // The same Saturday, told by nobody, on hours in one piece. The bar of 13:30 ends at 16:00, and so does that of
    // 15:30.
    for (const int length : {2, 4})
        for (const bool joined : {false, true}) {
            const std::string chart = std::to_string(length * 60);
            Scene untold{"a chart of " + chart + (joined ? ", joined" : "") + ", over a Saturday that nobody told",
                         "futures", "0930-1600:23456", chart.c_str(), {}, {}};
            for (const int date : {3, 4, 5, 7, 8})
                for (int time = 9; time < 16; ++time) {
                    const auto opens = at(date, time) + hour / 2;
                    const bool begins = (time - 9) % length == 0;
                    if (joined || begins) untold.rows.push_back(opens);
                    if (begins) untold.bars.push_back({opens, std::min(opens + length * hour, at(date, 16))});
                }
            if (!joined) untold.input = untold.chart;
            ok &= check(untold);
        }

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
    enum class Told { by_date, by_list, not_told };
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
        // A file can stamp each day at its own close. Then the bar is over there, whether the run was told of a short
        // day or not. It is over ahead of its stamp where the file has the usual close on a day that its own hours or
        // the list end early. The list can join two dates to one day, here 29 and 30, and the file still has a bar for
        // each. Where a night stands apart from the day the run takes these stamps for closes of their own, too ("Three
        // kinds of files look like another one", docs/pages/mtf.md). Before this a short day went on to its usual close
        // there, and one of the two bars of a joined day showed the whole day behind it. On these bars a request made
        // during the run can show the day before, and an array nothing.
        for (const auto told : {Told::by_date, Told::by_list, Told::not_told})
            for (const bool usual : {false, true}) {
                if (usual && told == Told::not_told) continue;
                const char* const how = told == Told::by_date ? ", by single dates"
                    : told == Told::by_list ? ", by the list" : ", told by nobody";
                Scene scene{std::string(market.hours) + ", a chart of days stamped at "
                                + (usual ? "the usual close" : "their own close") + how,
                            market.type, market.hours, "1D", {}, {}};
                for (int date = 0; date < 47; ++date) {
                    if (!trades(date)) continue;
                    const bool joined = told == Told::by_list && date == 30;
                    if (told == Told::by_list && !joined)
                        scene.days.emplace_back(opening(date), closes(date == 29 ? 30 : date));
                    if (date > 32) continue;
                    scene.rows.push_back(usual ? at(date, market.closes) : closes(date));
                    scene.bars.push_back({scene.rows.back(), closes(date), market.night || joined});
                }
                if (told == Told::by_date) {
                    for (const int date : off) scene.off.push_back(20250106 + date);
                    for (const int date : early) scene.own_hours.emplace_back(20250106 + date, market.short_hours);
                }
                scene.input = "1D";
                scene.only_the_other = true;
                ok &= check(scene);
            }
    }

    // Day 5 is a Saturday that trades. With a night apart from the day its evening is the one that the hours give to
    // Monday, day 7, and the exchange has a daily bar of its own for each of the two. The list names the Saturday, or
    // its own hours do. The file can also end with it.
    const Market& apart = markets[2];
    for (const bool listed : {true, false})
        for (const bool own : {true, false})
            for (const int last : {8, 5}) {
                if (!own && last == 5) continue;
                Scene scene{std::string(apart.hours) + ", a chart of days" + (own ? " from its own bars" : "")
                                + (last == 5 ? " that ends with a Saturday" : " over a Saturday")
                                + (listed ? ", by the list" : ", by its own hours"),
                            apart.type, apart.hours, "1D", {}, {}};
                int before = 1;
                for (const int date : {2, 3, 4, 5, 7, 8, 9, 10}) {
                    const auto opens = at(before, 15), closes = at(date, apart.closes);
                    before = date;
                    if (listed) scene.days.emplace_back(opens, closes);
                    if (date > last) continue;
                    scene.bars.push_back({opens, closes});
                    if (own) scene.rows.push_back(opens);
                    for (Stamp time = opens; !own && time < closes; time += hour)
                        if (time < opens + 14 * hour || time >= at(date, apart.opens)) scene.rows.push_back(time);
                }
                if (own) scene.input = "1D";
                if (!listed) scene.own_hours.emplace_back(20250106 + 5, apart.hours);
                ok &= check(scene);
            }

    // Day 3 is off, and its trading counts for day 4. The exchange has one daily bar for both, whether the list has
    // them as one day or the run lists the day off, or it has a bar for each beside a run that lists the day off.
    const Market& through = markets[1];
    for (const bool listed : {true, false})
        for (const bool joined : {true, false}) {
            if (listed && !joined) continue;
            Scene scene{std::string(through.hours) + ", a chart of days from its own bars, "
                            + (joined ? "one" : "two") + " for a day off and the next" + (listed ? ", by the list" : ""),
                        through.type, through.hours, "1D", {}, {}};
            for (const int date : {1, 2, 3, 4, 7, 8, 9}) {
                if (joined && date == 3) continue;
                const auto opens = at(joined && date == 4 ? 3 : date, through.opens);
                const auto closes = at(date, through.closes);
                if (listed) scene.days.emplace_back(opens, closes);
                if (date > 7) continue;
                scene.bars.push_back({opens, closes});
                scene.rows.push_back(opens);
            }
            if (!listed) scene.off.push_back(20250106 + 3);
            scene.input = "1D";
            scene.only_the_other = true;
            ok &= check(scene);
        }

    // Friday, day 4, ends a week, and Friday, day 25, a month. Both are off, and nobody has told the run. So the bar
    // lasts to its usual end on that Friday, but "no bar of the exchange's own goes on over the opening of the next
    // one" (docs/pages/mtf.md). With a night apart from the day that one opens on Thursday's evening. On other hours it
    // opens behind the weekend, or with the Friday where the trading on it counts for Monday. Then the hours alone tell
    // the end of this next bar, too: they take it for the Friday's.
    // expectation corrected: the close of Thursday -> the opening of the next bar, because what the other symbol closes
    // between the two is over before that bar opens, and time_close of this one names the Friday.
    struct OwnBar {
        int before, from, to;  // the date that traded ahead of it, its first one and its last one
    };
    const struct {
        const char* chart;
        int off;
        std::vector<OwnBar> bars;
    } fridays[]{{"1W", 4, {{-3, 0, 3}, {3, 7, 11}, {11, 14, 18}}}, {"1M", 25, {{-6, -5, 24}, {24, 28, 53}}}};
    for (const Market& market : markets)
        for (const bool on_friday : {false, true})
            for (const auto& [chart, off_date, bars] : fridays) {
                if (market.night && on_friday) continue;  // the evening in front of it opens the next bar anyway
                Scene scene{std::string(market.hours) + ", a chart of " + chart
                                + " from its own bars beside a Friday off that nobody told"
                                + (on_friday ? ", whose trading counts for Monday" : ""),
                            market.type, market.hours, chart, {}, {}};
                for (const OwnBar& bar : bars) {
                    const bool first = scene.bars.empty(), with_it = on_friday && scene.bars.size() == 1;
                    const int from = with_it ? off_date : bar.from;
                    scene.rows.push_back(market.night ? at(bar.before, 15) : at(from, market.opens));
                    scene.bars.push_back({scene.rows.back(), at(first || with_it ? off_date : bar.to, market.closes)});
                }
                scene.bars[0].closes = std::min(scene.bars[0].closes, scene.rows[1]);
                scene.input = chart;
                scene.only_the_other = true;
                ok &= check(scene);
            }

    // Days off that nobody told: the rows show where such a bar ends. A run that hears of another day off, here of day
    // 21 behind the rows, counts every other weekday. So the pair of 7 and 8 has a day off at its end, and is over with
    // day 7. A run that hears of none counts the dates with rows, but the hours take the night that opens day 11 for
    // the day off in front of it. The three days of 8, 9 and 11 are over with day 11.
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
                if (told) scene.off.push_back(20250106 + 21);
                if (told) scene.own_hours.emplace_back(20250108, market.short_hours);
                if (by_days) scene.input = "1D";
                scene.only_the_other = true;
                ok &= check(scene);
            }

    // A night can also open on the evening before its own date, as that of corn does, and not behind the last date
    // that traded. Behind a day off, here day 3 or day 8, that is the evening of the day off itself. The bar in front
    // of it is over with its own last date all the same, whether the day off is told or only the rows show it. Before
    // this it went on to the usual close of the day off, unless the list told it.
    const struct {
        const char* chart;
        int off;
        std::vector<std::pair<int, int>> bars;
    } evenings[]{{"2D", 3, {{1, 2}, {4, 7}, {8, 9}}}, {"3D", 8, {{3, 7}, {9, 11}, {14, 16}}}};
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
