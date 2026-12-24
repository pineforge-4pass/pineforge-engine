#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end"
// (docs/pages/mtf.md), and a request in the expression of another one sees no more. The outer bar
// can be given out ahead of the end that the hours name, while more rows come before that end. The
// inner request showed them then, days before the chart had them.
//
// The k-th row of a run trades at k. So the close of a chart bar is the number of the newest row
// that the chart has, and a greater number is one of the future. The hours, the days off and the
// prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// An hour of a day, in UTC. Day 0 is Monday, 6 January 2025.
constexpr Stamp at(int day, int hour) { return 1'736'121'600'000 + (day * 24 + hour) * Stamp{3'600'000}; }

struct Request {
    const char* timeframe;
    bool array = false;
    bool ahead = false;  // with lookahead
};

struct Scene {
    const char* name;
    const char *type, *zone, *hours;
    const char* regular;  // the regular hours of a chart with early and late bars, or ""
    const char *timeframe, *chart;  // of the rows and of the chart
    std::vector<Bar> rows;
    const char* outer;
    std::vector<Request> inner;
    std::vector<Bar> finer{};     // rows of an hour beside the chart's own bars
    SessionDates days{};          // the list of all trading days
    std::vector<Bar> official{};  // the exchange's daily bars
    // From this chart bar on, what the outer bar holds and what each inner request shows in it.
    // Without it both ways of making the outer request have to show the same.
    Stamp from = 0;
    std::vector<std::string> shown{};
    bool same = true;
    bool ahead = false;  // whether the outer request has lookahead
    int day_rows = 0;    // the rows of an outer day that is seen to its end, or 0
    const char* own = "D";     // the timeframe of the exchange's bars
    std::int32_t day_off = 0;  // a date that the run is told to be off, or 0
};

constexpr double kOwnVolume = 1000;  // that of the exchange's bars, where a test tells them apart

// The first and the last row of a bar, and a star for one of the exchange's.
std::string rows_of(const Bar& bar) {
    return std::to_string(static_cast<int>(bar.open)) + '-' + std::to_string(static_cast<int>(bar.close))
        + (bar.volume == kOwnVolume ? "*" : "");
}

// What generated code builds for a request that is made while the script runs.
struct Inner final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::vector<Bar> bars;  // the last one that is over, or those of the array

    explicit Inner(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (!complete) return;
            if (!cursor.lower_array) bars.clear();
            bars.push_back(bar);
        }, [&] { if (cursor.lower_array) bars.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    const Scene& scene;
    const bool during;  // whether the outer request is made while the script runs as well
    struct Shown {
        std::string text;
        double newest = 0;  // the greatest number that the inner request shows
    };
    std::vector<Shown> now;
    struct Read {
        Bar chart;
        std::vector<Shown> shown;
    };
    std::vector<Read> reads;

    Host(const Scene& played, bool made) : scene(played), during(made), now(played.inner.size()) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone(scene.zone);
        set_syminfo_session(scene.hours);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, scene.outer, input_tf_, scene.ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { ask(bar, complete); }
    void on_source_bar(const Bar& bar) override {
        if (during) make();
        reads.push_back({bar, now});
    }
    void make();  // the outer request
    void ask(const Bar& outer, bool complete) {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < scene.inner.size(); ++i) {
            const Request& inner = scene.inner[i];
            const auto handle = service.get_or_create({100 + i, inner.timeframe, service.active_context()}, [&] {
                return std::make_unique<Inner>(
                    make_runtime_security_cursor(inner.timeframe, inner.ahead, false, inner.array));
            });
            service.advance(handle, runtime_security_frontier());
            if (!complete && !scene.ahead) continue;
            now[i] = {rows_of(outer) + ':'};
            for (const Bar& bar : dynamic_cast<Inner&>(service.published(handle)).bars) {
                now[i].text += ' ' + rows_of(bar);
                now[i].newest = std::max(now[i].newest, bar.close);
            }
        }
    }
};

struct Outer final : RuntimeContextEvaluator {
    Host& host;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Host& script, source::PineRuntimeSecurityCursor made) : host(script), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(host, cursor);
            host.ask(bar, complete);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Host::make() {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({1, scene.outer, service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor(scene.outer, scene.ahead, false, false));
    });
    service.advance(handle, runtime_security_frontier());
}

bool play(Host& host) {
    const Scene& scene = host.scene;
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    bool taken = true;
    if (*scene.regular)
        taken = host.set_syminfo_string("session_kind", "extended")
            && host.set_syminfo_string("extended_hours", scene.hours)
            && host.set_syminfo_string("regular_hours", scene.regular);
    if (!scene.days.empty()) taken = taken && host.set_symbol_calendar(scene.days);
    if (scene.day_off) taken = taken && host.add_session_holiday(scene.day_off);
    if (!scene.official.empty())
        taken = taken && host.set_native_security_feed(scene.own, scene.official.data(), count(scene.official));
    if (!scene.finer.empty())
        taken = taken && host.set_aux_security_feed(scene.finer.data(), count(scene.finer), "60");
    if (taken) host.run(scene.rows.data(), count(scene.rows), scene.timeframe, scene.chart);
    if (taken && host.last_error().empty() && !host.reads.empty()) return true;
    std::cerr << "NOT PLAYED [" << scene.name << "]: '" << host.last_error() << "'\n";
    return false;
}

bool check(const Scene& scene) {
    Host known(scene, false), made(scene, true);
    if (!play(known) || !play(made)) return false;
    bool ok = true;
    for (std::size_t i = 0; i < scene.inner.size(); ++i) {
        const auto fail = [&](const Host& host, const Host::Read& read, const std::string& expected) {
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] " << scene.inner[i].timeframe
                      << (scene.inner[i].array ? ", array" : "") << " in " << scene.outer
                      << (scene.ahead ? " with lookahead" : "")
                      << (host.during ? ", both made during the run" : "") << ", chart bar of hour "
                      << (read.chart.timestamp - at(0, 0)) / 3'600'000 << " with rows up to "
                      << static_cast<int>(read.chart.close) << ": expected " << expected << ", got '"
                      << read.shown[i].text << "'\n";
        };
        for (const Host* host : {&known, &made})
            for (const auto& read : host->reads) {
                const bool begun = scene.from && read.chart.timestamp >= scene.from;
                const std::string expected = begun ? scene.shown[i] : "";
                const int before = static_cast<int>(read.chart.open) - 1;
                const double newest = scene.day_rows ? (before / scene.day_rows + 1) * scene.day_rows
                                                     : read.chart.close;
                if (read.shown[i].newest > newest) fail(*host, read, "no later row");
                else if (scene.from && read.shown[i].text != expected) fail(*host, read, '\'' + expected + '\'');
                else continue;
                break;
            }
        for (std::size_t bar = 0; scene.same && bar < std::min(known.reads.size(), made.reads.size()); ++bar) {
            if (made.reads[bar].shown[i].text == known.reads[bar].shown[i].text) continue;
            fail(made, made.reads[bar], "as registered '" + known.reads[bar].shown[i].text + '\'');
            break;
        }
    }
    return ok;
}

// Whether a run shows these readings of each inner request, in this order. Both ways of making the outer
// request have them.
bool shows(const Scene& scene, const std::vector<std::vector<std::string>>& expected) {
    const auto text = [](const std::vector<std::string>& readings) {
        std::string all;
        for (const auto& one : readings) all += (all.empty() ? "" : ", ") + one;
        return all;
    };
    bool ok = true;
    for (const bool during : {false, true}) {
        Host host(scene, during);
        if (!play(host)) return false;
        for (std::size_t i = 0; i < scene.inner.size(); ++i) {
            std::vector<std::string> shown;
            for (const auto& read : host.reads) {
                const auto& now = read.shown[i].text;
                if (!now.empty() && (shown.empty() || shown.back() != now)) shown.push_back(now);
            }
            if (shown == expected[i]) continue;
            ok = false;
            std::cerr << "FAIL [" << scene.name << "] " << scene.inner[i].timeframe
                      << (scene.inner[i].array ? ", array" : "") << " in " << scene.outer
                      << (during ? ", both made during the run" : "") << ": expected '" << text(expected[i])
                      << "', got '" << text(shown) << "'\n";
        }
    }
    return ok;
}

// The exchange's own bar of the rows from the one at `first` on, up to the one before `behind`.
Bar own_bar(const std::vector<Bar>& rows, std::size_t first, std::size_t behind) {
    const double open = rows[first].open, close = rows[behind - 1].close;
    return {open, close, open, close, kOwnVolume, rows[first].timestamp};
}

// A row for each hour from `from` up to `until`.
void trade(std::vector<Bar>& rows, int day, int from, int until) {
    for (int hour = from; hour < until; ++hour) {
        const auto k = static_cast<double>(rows.size() + 1);
        rows.push_back({k, k, k, k, 1, at(day, hour)});
    }
}

// With the hours 1700-0100,0900-1500 a night counts for the next date that trades. So it lies on the
// evening of the date before, for day 0 on a Friday's. A date has 14 rows: 8 at night, 6 by day.
std::vector<Bar> with_nights(const std::vector<int>& dates) {
    std::vector<Bar> rows;
    int before = -3;
    for (const int date : dates) {
        trade(rows, before, 17, 25);
        trade(rows, date, 9, 15);
        before = date;
    }
    return rows;
}
SessionDates list_with_nights(const std::vector<int>& dates) {
    SessionDates list;
    int before = -3;
    for (const int date : dates) {
        list.emplace_back(at(before, 17), at(date, 15));
        before = date;
    }
    return list;
}

// The chart's own bars of four hours: from 17:00, 21:00, 09:00 and, with two rows, 13:00 on.
std::vector<Bar> fours_with_nights(const std::vector<Bar>& rows) {
    std::vector<Bar> bars;
    for (std::size_t k = 0; k < rows.size(); ++k) {
        const auto place = k % 14;
        if (place % 4 == 0) {
            bars.push_back(rows[k]);
            continue;
        }
        bars.back().high = bars.back().close = rows[k].close;
        bars.back().volume += 1;
    }
    return bars;
}

// With the hours 0900-1500 a date has six rows, and a week of the chart those of its dates.
std::vector<Bar> by_day(const std::vector<int>& dates) {
    std::vector<Bar> rows;
    for (const int date : dates) trade(rows, date, 9, 15);
    return rows;
}
std::vector<Bar> weeks_of(const std::vector<Bar>& rows) {
    std::vector<Bar> weeks;
    Stamp ends = at(0, 0);
    for (const Bar& row : rows) {
        if (row.timestamp >= ends) {
            weeks.push_back(row);
            while (ends <= row.timestamp) ends += at(7, 0) - at(0, 0);
            continue;
        }
        weeks.back().high = weeks.back().close = row.close;
        weeks.back().volume += 1;
    }
    return weeks;
}
}  // namespace

int main() {
    const char* const night = "1700-0100,0900-1500";
    bool ok = true;

    // Nobody tells the run that Wednesday, day 2, is off. So Tuesday's evening, rows 29 to 36, ends the
    // two days for it. The day that this evening trades for has six more rows, on Thursday.
    const std::vector<int> dates{0, 1, 3, 4, 7, 8, 9};
    const auto one_off = with_nights(dates);
    const std::vector<Request> all{{"60"}, {"60", true}, {"D"}, {"D", true}};
    Scene off{"a day off that nobody has told", "futures", "UTC", night, "", "60", "240", one_off, "2D", all};
    ok &= check(off);
    // The same with a list of all trading days.
    off.name = "a day off told by a list";
    off.chart = "60";
    off.days = list_with_nights(dates);
    ok &= check(off);
    // The same with the chart's own bars and the rows beside them.
    ok &= check({"a day off that nobody has told, rows beside the chart", "futures", "UTC", night, "", "240", "240",
                 fours_with_nights(one_off), "2D", {{"60"}, {"60", true}}, one_off});

    // The exchange's daily bars beside the run, marked with a star. Each has the 14 rows of its date, so
    // Thursday's has the rows 29 to 42 and goes on behind the two days that end with row 36. Its prices are
    // not known there. An array, which is cut by the usual hours, then has the rows themselves: 29 to 36
    // there, and 37 to 42 in the next two days. A single day is the last one that is over.
    Scene own{"a day off that nobody has told, beside the exchange's days", "futures", "UTC", night, "", "60", "240",
              one_off, "2D", {{"D"}, {"D", true}}};
    for (std::size_t k = 0; k < one_off.size(); k += 14) own.official.push_back(own_bar(one_off, k, k + 14));
    ok &= shows(own, {{"15-36: 15-28*", "37-56: 43-56*", "57-84: 71-84*"},
                      {"15-36: 15-28* 29-36", "37-56: 37-42 43-56*", "57-84: 57-70* 71-84*"}});
    // Told of the day off, the run takes Tuesday and Thursday for the two days. They have whole bars alone.
    own.name = "a day off that the run is told, beside the exchange's days";
    own.day_off = 20250108;
    own.rows = with_nights({0, 1, 3, 4, 7, 8});
    own.official.pop_back();
    ok &= shows(own, {{"15-42: 29-42*", "43-70: 57-70*"}, {"15-42: 15-28* 29-42*", "43-70: 43-56* 57-70*"}});

    // The exchange's weeks. The hours name their days, and nobody tells the run that Saturday, day 12,
    // trades. "The bars from Friday 17:00 to Saturday 16:00 are Saturday's day" (docs/pages/mtf.md), so the
    // second week has its 23 rows, too, 231 to 253, and the two weeks end with them.
    // expectation corrected: 1-230 and 116-230 -> 1-253 and 116-253*, because hours over midnight that name
    // their days no longer leave such a date out of its week.
    Scene weekly{"a Saturday that nobody has told, beside the exchange's weeks", "futures", "UTC",
                 "1700-1600:23456", "", "60", "60", {}, "2W", {{"W", true}}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 12, 14, 15}) trade(weekly.rows, date, -7, 16);
    weekly.own = "W";
    weekly.official = {own_bar(weekly.rows, 0, 115), own_bar(weekly.rows, 115, 253), own_bar(weekly.rows, 253, 299)};
    ok &= shows(weekly, {{"1-253: 1-115* 116-253*"}});

    // Hours within one date. The first week holds the Saturday, day 5, and what is asked in it reads its rows.
    Scene one_date{"a Saturday that nobody has told, beside hours within one date", "stock", "UTC",
                   "0900-1500:23456", "", "60", "60", by_day({0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14, 15}), "W",
                   {{"D", true}, {"D"}}};
    ok &= shows(one_date, {{"1-36: 1-6 7-12 13-18 19-24 25-30 31-36", "37-66: 37-42 43-48 49-54 55-60 61-66"},
                           {"1-36: 31-36", "37-66: 61-66"}});
    // So it is on a chart of days and on one of weeks.
    for (const char* const chart : {"1D", "1W"}) {
        one_date.chart = chart;
        ok &= shows(one_date, {{"1-36: 1-6 7-12 13-18 19-24 25-30 31-36", "37-66: 37-42 43-48 49-54 55-60 61-66"},
                               {"1-36: 31-36", "37-66: 61-66"}});
    }
    // And in rows of days, stamped at midnight or at the opening.
    one_date.name = "a Saturday that nobody has told, in rows of days";
    one_date.timeframe = one_date.chart = "1D";
    for (const int hour : {0, 9}) {
        one_date.rows.clear();
        for (const int date : {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14, 15})
            trade(one_date.rows, date, hour, hour + 1);
        ok &= shows(one_date, {{"1-6: 1-1 2-2 3-3 4-4 5-5 6-6", "7-11: 7-7 8-8 9-9 10-10 11-11"},
                               {"1-6: 6-6", "7-11: 11-11"}});
    }

    // A month that ends with such a Saturday, 31 May, day 145. The data begin on 30 April, day 114, so May has
    // the rows 7 to 144.
    std::vector<int> may;
    for (int date = 114; date < 150; ++date)
        if (date % 7 < 5 || date == 145) may.push_back(date);
    Scene month{"a month that ends with a Saturday that nobody has told", "stock", "UTC", "0900-1500:23456", "",
                "60", "60", by_day(may), "M", {{"D"}, {"W"}}};
    ok &= shows(month, {{"7-144: 139-144"}, {"7-144: 109-144"}});

    // A night and a day that name their days. The bars of Friday's evening and of the Saturday, rows 71 to 84, go
    // on into Monday's day, 71 to 90. Their week stays the first one. Only with lookahead on a chart of days, and
    // on a chart of weeks, it is Monday's (docs/pages/mtf.md). A request in a week reads the rows of that week:
    // the last day, the last hour and the week itself show whether it ends too early or too late.
    auto saturday = with_nights({0, 1, 2, 3, 4, 5});
    trade(saturday, 7, 9, 15);  // Monday has no night
    int evening = 7;
    for (const int date : {8, 9, 10, 11, 14}) {
        trade(saturday, evening, 17, 25);
        trade(saturday, date, 9, 15);
        evening = date;
    }
    struct Chart {
        const char *name, *timeframe;
        bool ahead, with_monday;
    };
    for (const Chart& chart : {
             Chart{"a Saturday behind a night, chart of an hour", "60", false, false},
             Chart{"a Saturday behind a night, chart of an hour, lookahead", "60", true, false},
             Chart{"a Saturday behind a night, chart of days", "1D", false, false},
             Chart{"a Saturday behind a night, chart of days, lookahead", "1D", true, true},
             Chart{"a Saturday behind a night, chart of weeks", "1W", false, true},
             Chart{"a Saturday behind a night, chart of weeks, lookahead", "1W", true, true}}) {
        Scene apart{chart.name, "futures", "UTC", "1700-0100,0900-1500:23456", "", "60", chart.timeframe,
                    saturday, "W", {{"D", true}, {"D"}, {"60"}, {"W", true}}};
        apart.ahead = chart.ahead;
        std::vector<std::vector<std::string>> expected{
            {"1-84: 1-14 15-28 29-42 43-56 57-70", "85-146: 71-90 91-104 105-118 119-132 133-146"},
            {"1-84: 57-70", "85-146: 133-146"}, {"1-84: 84-84", "85-146: 146-146"},
            {"1-84: 1-84", "85-146: 85-146"}};
        if (chart.with_monday)
            expected = {{"1-70: 1-14 15-28 29-42 43-56 57-70", "71-146: 71-90 91-104 105-118 119-132 133-146"},
                        {"1-70: 57-70", "71-146: 133-146"}, {"1-70: 70-70", "71-146: 146-146"},
                        {"1-70: 1-70", "71-146: 71-146"}};
        // With lookahead a chart shorter than a week shows the last week as well, which isn't over.
        if (chart.ahead && std::string(chart.timeframe) != "1W") {
            expected[0].push_back("147-160: 147-160");
            expected[1].push_back("147-160: 147-160");
            expected[2].push_back("147-160: 160-160");
            expected[3].push_back("147-160:");
        }
        ok &= shows(apart, expected);
    }

    // "A request inside the expression of another one runs as on a chart of the outer timeframe"
    // (docs/pages/mtf.md). In a day the week with lookahead is the one of a chart of days, on every chart.
    // The last week isn't over, so the one before it stays. Two hours are within the day, also on a chart
    // of days, and the Saturday keeps its own week.
    Scene in_a_day{"the week of such a Saturday inside a day", "futures", "UTC", "1700-0100,0900-1500:23456", "",
                   "60", "60", saturday, "D", {{"W", false, true}}};
    in_a_day.ahead = true;
    ok &= shows(in_a_day, {{"1-14: 1-70", "15-28: 1-70", "29-42: 1-70", "43-56: 1-70", "57-70: 1-70",
                            "71-90: 71-146", "91-104: 71-146", "105-118: 71-146", "119-132: 71-146",
                            "133-146: 71-146", "147-160: 71-146"}});
    in_a_day.name = "the week of such a Saturday inside two hours";
    in_a_day.chart = "1D";
    in_a_day.outer = "120";
    ok &= shows(in_a_day, {{"1-2: 1-84", "15-16: 1-84", "29-30: 1-84", "43-44: 1-84", "57-58: 1-84", "71-72: 1-84",
                            "91-92: 85-146", "105-106: 85-146", "119-120: 85-146", "133-134: 85-146",
                            "147-148: 85-146"}});

    // The exchange's own weeks, stamped at midnight. They hold the Saturday together with Monday, and a week
    // that shows such a bar "ends with the last chart bar that these cover" (docs/pages/mtf.md).
    saturday.resize(146);
    Scene filed{"such a Saturday beside the exchange's weeks", "futures", "UTC", "1700-0100,0900-1500:23456", "",
                "60", "60", saturday, "W", {{"60"}, {"D", true}}};
    filed.ahead = true;
    filed.own = "W";
    filed.official = {own_bar(saturday, 0, 70), own_bar(saturday, 70, 146)};
    filed.official[0].timestamp = at(0, 0);
    filed.official[1].timestamp = at(7, 0);
    ok &= shows(filed, {{"1-70*: 70-70", "71-146*: 146-146"},
                        {"1-70*: 1-14 15-28 29-42 43-56 57-70", "71-146*: 71-90 91-104 105-118 119-132 133-146"}});

    // "A bar of 1440 minutes is one part of a trading day" (docs/pages/timeframes.md). The exchange's daily
    // bars hold the Saturday together with Monday, whose night lies on the Saturday's evening here. The day
    // part of the Saturday, the rows 23 to 28, ends before both, and what is asked in it reads its rows alone.
    std::vector<Bar> weekend;
    evening = 3;
    for (const int date : {4, 5, 7, 8}) {
        trade(weekend, evening, 17, 25);
        trade(weekend, date, 9, 15);
        evening = date;
    }
    Scene parts{"such a Saturday in parts of a day, beside the exchange's days", "futures", "UTC",
                "1700-0100,0900-1500:23456", "", "60", "60", weekend, "1440", {{"60"}, {"240", true}}};
    parts.ahead = true;
    parts.official = {own_bar(weekend, 0, 14), own_bar(weekend, 14, 42), own_bar(weekend, 42, 56)};
    ok &= shows(parts, {{"1-8: 8-8", "9-14: 14-14", "15-22: 22-22", "23-28: 28-28", "29-36: 36-36", "37-42: 42-42",
                         "43-50: 50-50", "51-56: 56-56"},
                        {"1-8: 1-4 5-8", "9-14: 9-12 13-14", "15-22: 15-18 19-22", "23-28: 23-26 27-28",
                         "29-36: 29-32 33-36", "37-42: 37-40 41-42", "43-50: 43-46 47-50", "51-56: 51-54 55-56"}});

    // Nobody tells the run that Saturday, day 5, trades. The bars show it: Friday's evening and the
    // Saturday's day part are one day then, rows 71 to 84, and Monday's is another one. With lookahead a
    // chart bar sees the period that holds its opening (docs/pages/mtf.md), so a request in that day reads
    // none of Monday's rows, 85 and later.
    Scene extra{"a Saturday that trades", "futures", "UTC", night, "", "60", "60",
                with_nights({0, 1, 2, 3, 4, 5, 7, 8, 9}), "D", {{"3D"}, {"240", true}, {"60"}}};
    extra.ahead = true;
    extra.day_rows = 14;
    ok &= check(extra);
    extra.name = "a Saturday that trades, on a chart of four hours";
    extra.chart = "240";
    ok &= check(extra);
    extra.name = "a Saturday that trades, in bars of 1440 minutes";
    extra.chart = "60";
    extra.outer = "1440";
    extra.inner = {{"240", true}};
    ok &= check(extra);

    // On a chart with early and late bars a requested day holds the regular hours alone, and these name
    // their days. Nobody tells the run that Saturday, the 11th, trades. It is the last of the three days
    // from the 9th on, but none of its rows are in the regular hours. So the bar of three days ends with
    // Friday, and a request inside it reads Friday's late rows, up to 24, and none of Saturday's.
    Scene beside{"a Saturday beside the regular hours", "stock", "UTC", "0600-1800:23456", "0900-1500:23456", "60",
                 "60", {}, "3D", {{"60"}, {"120"}}};
    for (const int date : {3, 4, 5, 7}) trade(beside.rows, date, 6, 18);
    beside.ahead = true;
    beside.day_rows = 24;
    ok &= check(beside);

    // The exchange's daily bars are stamped at midnight in UTC, an hour behind the opening at 17:00 in
    // Chicago. They cut Friday's first row off from the others, and the week ends with it.
    Scene midnight{"daily bars stamped at midnight", "futures", "America/Chicago", "1700-1600", "", "60", "240",
                   {}, "W", {{"240"}, {"60"}}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8}) {
        const auto first = static_cast<double>(midnight.rows.size() + 1), last = first + 22;
        trade(midnight.rows, date, -1, 22);
        midnight.official.push_back({first, last, first, last, 23, at(date, 0)});
    }
    midnight.same = false;  // the chart bar goes on behind that row, and a registered request doesn't see it
    ok &= check(midnight);

    // An outer request of several days on a chart of weeks, with lookahead. A week shows the bar at its
    // opening (docs/pages/mtf.md). Three days are counted from 1 January: the 6th to the 8th, then the 9th,
    // the 10th and the 13th. So the first week shows the 6th to the 8th, and no row of the next week.
    const char* const day = "0900-1500:23456";
    Scene weeks{"three days in a week", "stock", "UTC", day, "", "60", "1W",
                by_day({0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15, 16, 17, 18}), "3D", all};
    weeks.ahead = true;
    ok &= check(weeks);
    // The 14th and the 15th are off. So the four days of the 13th end on the 20th, and the week that they
    // open shows them up to its own end.
    weeks.name = "four days that go on behind their week";
    weeks.outer = "4D";
    weeks.rows = by_day({0, 1, 2, 3, 4, 7, 10, 11, 14, 15, 16, 17, 18});
    for (const int date : {-5, -4, -3, 0, 1, 2, 3, 4, 7, 10, 11, 14, 15, 16, 17, 18, 21})
        weeks.days.emplace_back(at(date, 9), at(date, 15));
    ok &= check(weeks);
    // The same with the chart's own weeks and the rows beside them.
    weeks.name = "four days that go on behind their week, rows beside the chart";
    weeks.finer = weeks.rows;
    weeks.rows = weeks_of(weeks.finer);
    weeks.timeframe = "1W";
    weeks.inner = {{"60"}, {"60", true}};
    ok &= check(weeks);
    return ok ? 0 : 1;
}
