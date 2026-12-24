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
    int goes_on = 0;           // the last row of a date that is one day with the next one, or 0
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
        double last = 0;    // that of the outer bar's last row
    };
    std::vector<Shown> now;
    struct Read {
        Bar chart;
        std::vector<Shown> shown;
    };
    std::vector<Read> reads;
    std::vector<std::vector<Shown>> over;  // by inner request, with each outer bar that is over

    Host(const Scene& played, bool made)
        : scene(played), during(made), now(played.inner.size()), over(played.inner.size()) {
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
            now[i] = {rows_of(outer) + ':', 0, outer.close};
            for (const Bar& bar : dynamic_cast<Inner&>(service.published(handle)).bars) {
                now[i].text += ' ' + rows_of(bar);
                now[i].newest = std::max(now[i].newest, bar.close);
            }
            if (complete) over[i].push_back(now[i]);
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
                int day = scene.day_rows ? (before / scene.day_rows + 1) * scene.day_rows : 0;
                if (day && day == scene.goes_on) day += scene.day_rows;
                const double newest = day ? day : read.chart.close;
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
// request have them. Of one that is shorter than the chart's bars and made during the run the last of its
// bars would stand here, and a script reads the first: such a scene is played `registered` alone.
bool shows(const Scene& scene, const std::vector<std::vector<std::string>>& expected, bool registered = false) {
    const auto text = [](const std::vector<std::string>& readings) {
        std::string all;
        for (const auto& one : readings) all += (all.empty() ? "" : ", ") + one;
        return all;
    };
    bool ok = true;
    for (const bool during : {false, true}) {
        if (during && registered) break;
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

// "A lower-timeframe array holds the bars of the outer bar" (docs/pages/mtf.md), and what else is asked inside
// of it reads no other rows. So a request in the timeframe of the rows ends with the outer bar's own last row,
// whichever rows are missing. The run shows `bars` outer bars at least. Of several that share a chart bar the last
// one is looked at, or `each` that is over.
bool ends_with_its_bar(const Scene& scene, std::size_t bars, bool each = false) {
    bool ok = true;
    for (const bool during : {false, true}) {
        Host host(scene, during);
        if (!play(host)) return false;
        for (std::size_t i = 0; i < scene.inner.size(); ++i) {
            std::vector<std::string> shown;
            const auto fail = [&](const std::string& what) {
                ok = false;
                std::cerr << "FAIL [" << scene.name << "] " << scene.inner[i].timeframe
                          << (scene.inner[i].array ? ", array" : "") << " in " << scene.outer
                          << (during ? ", both made during the run" : "") << ": " << what << '\n';
            };
            std::vector<Host::Shown> seen;
            if (each) seen = host.over[i];
            else for (const auto& read : host.reads) seen.push_back(read.shown[i]);
            for (const auto& now : seen) {
                if (now.text.empty() || (!shown.empty() && shown.back() == now.text)) continue;
                shown.push_back(now.text);
                if (now.newest != now.last)
                    fail("expected the outer bar's last row at the end, got '" + now.text + '\'');
            }
            if (shown.size() < bars)
                fail("expected " + std::to_string(bars) + " outer bars, got " + std::to_string(shown.size()));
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

// One date trades for two hours in the evening alone, from the hour `from` on: the Saturday, day 5, of which
// nobody tells the run, or the Friday, day 4, a listed day off. "Such an evening is that date's own trading: a
// requested day, week or month takes it, and is over with the last of its bars" (docs/pages/mtf.md). So what is
// asked in such a bar reads the rows of the evening and none of the next date, which the hours name instead.
bool with_an_evening(bool listed, int from, const char* chart, bool official) {
    struct Date {
        int day, first, last;  // with its rows
    };
    std::vector<Date> dates;
    std::vector<Bar> rows;
    for (const int day : {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14}) {
        if (listed && day == 5) continue;
        const int first = static_cast<int>(rows.size()) + 1;
        if (day == (listed ? 4 : 5)) {
            trade(rows, day, from, from + 2);
        } else {
            trade(rows, day, 9, 12);
            trade(rows, day, 13, 15);
        }
        dates.push_back({day, first, static_cast<int>(rows.size())});
    }

    // What an hour and an array of hours show in each day, and those and the days in each week that is over.
    const auto bar = [](int first, int last) { return std::to_string(first) + '-' + std::to_string(last); };
    const std::string star = official ? "*" : "";
    std::vector<std::vector<std::string>> in_days(2), in_weeks(3);
    std::string days;
    int week_from = 1;
    for (std::size_t i = 0; i < dates.size(); ++i) {
        const Date& date = dates[i];
        std::string hours;
        for (int row = date.first; row <= date.last; ++row) hours += ' ' + bar(row, row);
        in_days[0].push_back(bar(date.first, date.last) + star + ": " + bar(date.last, date.last));
        in_days[1].push_back(bar(date.first, date.last) + star + ':' + hours);
        // An array goes by the hours. They open the Friday at 09:00, and the exchange's bar is stamped with the
        // evening, so the array has the prices of the rows there. The hours leave the Saturday out.
        days += ' ' + bar(date.first, date.last) + (listed && date.day == 4 ? "" : star);
        if (i + 1 == dates.size() || dates[i + 1].day / 7 == date.day / 7) continue;
        const std::string week = bar(week_from, date.last) + ':';
        in_weeks[0].push_back(week + ' ' + bar(date.last, date.last));
        in_weeks[1].push_back(week + ' ' + bar(date.first, date.last) + star);
        in_weeks[2].push_back(week + days);
        week_from = date.last + 1;
        days.clear();
    }

    const std::string name = std::string("an evening alone, ") + (listed ? "a listed day off" : "a Saturday")
        + ", from " + std::to_string(from) + ":00 on, chart " + chart + (official ? ", beside the exchange's days" : "");
    Scene scene{name.c_str(), "stock", "UTC", "0900-1200,1300-1500:23456", "", "60", chart, rows, "W",
                {{"60"}, {"D"}, {"D", true}}};
    if (listed) scene.day_off = 20250110;
    if (official)
        for (const Date& date : dates)
            scene.official.push_back(own_bar(rows, static_cast<std::size_t>(date.first - 1),
                                             static_cast<std::size_t>(date.last)));
    const bool ok = shows(scene, in_weeks);
    if (std::string(chart) == "1D") return ok;
    scene.outer = "D";
    scene.inner = {{"60"}, {"60", true}};
    scene.ahead = true;
    return shows(scene, in_days) && ok;
}

// The hours leave no close between two days, and the exchange's daily bars are stamped an hour behind the openings.
// "There a daily bar stamped at 18:00 lasts from 18:00 to 18:00 [...]. So Friday's bar ends with Friday, and the
// trading of a Sunday from 17:00 on belongs to Monday's" (docs/pages/mtf.md). So two weeks end with their last
// Friday, and what is asked in them reads no row of the Sunday behind it. Without lookahead a day comes with the
// chart bar of its last row, which is the one of 17:00 up to Thursday. Among bars at the openings a single one can
// be stamped at 18:00, that of day 10, which has no row before that. A date has 24 rows. This one has 23, and so
// has the first one of a file that stamps each of them at 18:00.
bool beside_days_stamped_behind_their_openings() {
    // An outer bar with the row that its open is from, and each row that an array holds in it.
    const auto each_row = [](int open, int first, int last) {
        auto text = std::to_string(open) + '-' + std::to_string(last) + ':';
        for (int row = first; row <= last; ++row) text += ' ' + std::to_string(row) + '-' + std::to_string(row);
        return text;
    };
    bool ok = true;
    for (const bool all : {true, false})
        for (const bool listed : {true, false})
            for (const char* const chart : {"1W", "60"}) {
                Scene pair{all ? "daily bars stamped at 18:00" : "one daily bar stamped at 18:00", "futures", "UTC",
                           "1700-1700", "", "60", chart, {}, "2W", {{"60"}, {"60", true}}};
                pair.ahead = true;
                for (int date = 0; date < 26; ++date) {
                    if (date % 7 > 4) continue;
                    trade(pair.rows, date, date == (all ? 0 : 10) ? -6 : -7, 17);
                    if (listed) pair.days.emplace_back(at(date, -7), at(date, 17));
                }
                // A bar has the prices of its own hours, from 18:00 to 18:00 with the first row of the next date.
                for (int date = 0; date < 26; ++date) {
                    if (date % 7 > 4) continue;
                    const Stamp opens = at(date, all || date == 10 ? -6 : -7);
                    const auto row_from = [&](Stamp from) {
                        return static_cast<std::size_t>(std::count_if(pair.rows.begin(), pair.rows.end(),
                                                        [&](const Bar& row) { return row.timestamp < from; }));
                    };
                    pair.official.push_back(own_bar(pair.rows, row_from(opens), row_from(at(date, all ? 18 : 17))));
                    pair.official.back().timestamp = opens;
                }
                // The second pair begins with row 240. The bar on file has its open from the next one, of 18:00.
                const int open = all ? 241 : 240;
                std::vector<std::vector<std::string>> expected{
                    {"1-239: 239-239", std::to_string(open) + "-479: 479-479"},
                    {each_row(1, 1, 239), each_row(open, 240, 479)}};
                const bool hours = chart == std::string("60");
                if (all && hours) {  // here the pair shows from its stamp on (the same page), behind its first row
                    pair.inner.pop_back();
                    expected.pop_back();
                }
                ok &= shows(pair, expected);
                if (listed || !hours) continue;
                pair.ahead = false;
                pair.outer = "D";
                pair.inner = {{"D"}, {"60"}};
                ok &= check(pair);
            }
    return ok;
}

// The outer bar has lookahead, and the next one begins at another time than the hours say, or in the same chart
// bar. The rows tell where it ends, also where one of them is missing.
bool with_the_next_bar_close_by() {
    const char* const hours = "0900-1500:23456";
    bool ok = true;

    // The list names the Saturday, day 5, and leaves out the 7th of January, day 1. So a chart bar of three days
    // holds the days 0, 2 and 3, the next one 4, 5 and 7, then 8, 9 and 10, and 11, 14 and 15. A day has six rows.
    // The first week has the rows 1 to 30, and the second one, from Monday, day 7, on, 31 to 60.
    Scene week{"a listed Saturday in one chart bar with Monday", "stock", "UTC", hours, "", "60", "3D",
               by_day({0, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14, 15}), "W", {{"60"}, {"D"}, {"D", true}}};
    week.ahead = true;
    for (const int date : {-5, -4, -3, 0, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14, 15, 16})
        week.days.emplace_back(at(date, 9), at(date, 15));
    ok &= shows(week, {{"1-30: 30-30", "31-60: 60-60"},
                       {"1-30: 25-30", "31-60: 55-60"},
                       {"1-30: 1-6 7-12 13-18 19-24 25-30", "31-60: 31-36 37-42 43-48 49-54 55-60"}});

    // The same with rows missing, from the one of the first number up to the one before the second.
    struct Missing {
        const char* name;
        int from, until;
    };
    week.inner = {{"60"}, {"60", true}};
    const auto whole = week.rows;
    for (const Missing& missing : {Missing{"the next week without its first row", 31, 32},
                                   Missing{"the week without its last row", 30, 31},
                                   Missing{"a quiet stretch inside the week", 14, 17}}) {
        week.name = missing.name;
        week.rows = whole;
        week.rows.erase(week.rows.begin() + (missing.from - 1), week.rows.begin() + (missing.until - 1));
        ok &= ends_with_its_bar(week, 2);
    }
    // The data end inside the second week, with row 45. A chart of an hour shows what there is of it.
    week.name = "data that end inside the week";
    week.chart = "60";
    week.rows.assign(whole.begin(), whole.begin() + 45);
    ok &= ends_with_its_bar(week, 2);

    // By the list Monday, day 7, closes at 13:00 and Tuesday opens at 08:00. A chart bar of a week shows its first
    // day, and what is asked in that reads Monday's four rows, 31 to 34, and not Tuesday's first one. The data end
    // on day 14, so the third week isn't over.
    Scene early{"a day that closes early ahead of one that opens early", "stock", "UTC", hours, "", "60", "1W", {},
                "D", {{"60"}, {"60", true}}};
    early.ahead = true;
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15, 16, 17, 18}) {
        const int opens = date == 8 ? 8 : 9, closes = date == 7 ? 13 : 15;
        if (date < 15) trade(early.rows, date, opens, closes);
        early.days.emplace_back(at(date, opens), at(date, closes));
    }
    ok &= shows(early, {{"1-6: 6-6", "31-34: 34-34"},
                        {"1-6: 1-1 2-2 3-3 4-4 5-5 6-6", "31-34: 31-31 32-32 33-33 34-34"}});

    // A day of the regular hours, 09:00 to 15:00, and what is asked in it reads the late rows of that date, too.
    // By the list day 3 opens at 04:00, two hours ahead of the others, and its early rows are the 25th and those
    // behind it. So the last row in day 2 is the 24th. Two days are counted from 1 January, day -5, on: day 2 ends
    // the pair with which the rows begin, and the days 3 and 4 are the next one.
    Scene sooner{"regular hours ahead of a date that opens early", "stock", "UTC", "0600-1800:23456",
                 "0900-1500:23456", "60", "60", {}, "D", {{"60"}}};
    sooner.ahead = true;
    std::vector<Bar> own;
    for (const int date : {-6, -5, -4, -3, 0, 1, 2, 3, 4, 7, 8, 9}) {
        const int opens = date == 3 ? 4 : 6;
        sooner.days.emplace_back(at(date, opens), at(date, 18));
        if (date < 1 || date > 8) continue;
        const auto regular = sooner.rows.size() + static_cast<std::size_t>(9 - opens);
        trade(sooner.rows, date, opens, 18);
        own.push_back(own_bar(sooner.rows, regular, regular + 6));
        own.back().volume = 6;
    }
    ok &= shows(sooner, {{"4-9: 12-12", "16-21: 24-24", "30-35: 38-38", "42-47: 50-50", "54-59: 62-62",
                          "66-71: 74-74"}});
    sooner.name = "two days of regular hours ahead of a date that opens early, beside the exchange's days";
    sooner.outer = "2D";
    sooner.official = own;
    ok &= shows(sooner, {{"4-21: 24-24", "30-47: 50-50", "54-71: 74-74"}});

    // A week of regular hours in front of a Friday off, day 11. That one trades all the same, and "trading on a day
    // that is off counts for the next trading day" (docs/pages/timeframes.md): the list joins it with the Monday. The
    // exchange's file has neither of the two. The week ends with the rows of its Thursday, up to the 108th.
    Scene joined{"a week in front of a day off that the exchange's file lacks", "stock", "UTC", "0600-1800:23456",
                 "0900-1500:23456", "60", "60", {}, "W", {{"60"}, {"D"}}};
    joined.ahead = true;
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15, 16, 17, 18, 21, 22}) {
        const auto first = joined.rows.size();
        trade(joined.rows, date, 6, 18);
        if (date == 11) continue;
        joined.days.emplace_back(at(date == 14 ? 11 : date, 6), at(date, 18));
        if (date != 14) joined.official.push_back(own_bar(joined.rows, first + 3, first + 9));
    }
    ok &= shows(joined, {{"4-57: 60-60", "64-105: 108-108", "136-177: 180-180", "184-201: 204-204"},
                         {"4-57: 52-57*", "64-105: 100-105*", "136-177: 172-177*", "184-201: 196-201*"}});

    // Rows of ten minutes, and day 1 opens at 07:40 by the list. Each chart bar of two hours, three a day at least,
    // shows the half hour at its opening.
    Scene half_hours{"half an hour on a date that opens early", "stock", "UTC", hours, "", "10", "120", {}, "30",
                     {{"10"}, {"10", true}}};
    half_hours.ahead = true;
    for (const int date : {0, 1, 2}) {
        const int opens = date == 1 ? 460 : 540;  // in minutes
        for (int minute = opens; minute < 900; minute += 10) {
            const auto k = static_cast<double>(half_hours.rows.size() + 1);
            half_hours.rows.push_back({k, k, k, k, 1, at(date, 0) + minute * Stamp{60'000}});
        }
        half_hours.days.emplace_back(at(date, 0) + opens * Stamp{60'000}, at(date, 15));
    }
    ok &= ends_with_its_bar(half_hours, 9);

    // The Saturday, day 5, trades for two hours in the evening alone, and nobody tells the run. In parts of a day
    // each of the eight dates is one outer bar.
    Scene evening{"1440 minutes with an evening alone", "stock", "UTC", hours, "", "60", "60",
                  by_day({0, 1, 2, 3, 4}), "1440", {{"60"}, {"60", true}}};
    evening.ahead = true;
    trade(evening.rows, 5, 18, 20);
    for (const int date : {7, 8}) trade(evening.rows, date, 9, 15);
    ok &= ends_with_its_bar(evening, 8);

    // Rows of days, stamped at their close. Three days are counted from 1 January, day -5, and the Saturday of the
    // list ends those from day 3 on.
    Scene closes{"days stamped at their close", "stock", "UTC", hours, "", "1D", "1D", {}, "3D",
                 {{"D"}, {"D", true}}};
    closes.ahead = true;
    for (const int date : {-5, -4, -3, 0, 1, 2, 3, 4, 5, 7, 8, 9, 10}) {
        if (date >= 0 && date < 10) trade(closes.rows, date, 15, 16);
        closes.days.emplace_back(at(date, 9), at(date, 15));
    }
    ok &= ends_with_its_bar(closes, 3);

    // Such rows beside a night and a day, and nobody tells the run that the Saturday, day 12, trades. By the hours it
    // counts for Monday, whose own bar has no end by them then. A chart bar of five days shows its first day, and the
    // other ones wait for the next chart bar. What is asked in one of these reads no row of that chart bar.
    Scene waits{"a Saturday in days stamped at their close, beside a night", "futures", "UTC", "1700-0100,0900-1500",
                "", "1D", "5D", {}, "D", {{"D"}, {"D", true}}};
    waits.ahead = true;
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 12, 14, 15, 16, 17, 18, 21, 22, 23})
        trade(waits.rows, date, 15, 16);
    ok &= ends_with_its_bar(waits, 4, true);

    // A date of the list can last longer than a day. Friday, day 4, begins on Wednesday's evening, since Thursday is a
    // holiday, and both of them stop trading at noon. A bar of 1440 minutes ends with its minutes there, so what is
    // asked in the first one, the rows 70 to 88, reads none of the second one's.
    Scene holiday{"1440 minutes of a date with a holiday in it", "futures", "UTC", "1700-1600", "", "60", "3D", {},
                  "1440", {{"60"}, {"60", true}}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10}) {
        const int until = date == 3 || date == 4 ? 12 : 16;
        trade(holiday.rows, date, -7, until);
        if (date != 3) holiday.days.emplace_back(at(date == 4 ? 3 : date, -7), at(date, until));
    }
    ok &= ends_with_its_bar(holiday, 7, true);  // the third chart bar isn't over
    // Or Tuesday, day 8, has the trading of Friday and Monday, too, which are off: the rows 25 to 42.
    Scene off{"1440 minutes of a date with two days off in it", "stock", "UTC", hours, "", "60", "1W",
              by_day({0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15}), "1440", {{"60"}, {"60", true}}};
    for (const int date : {0, 1, 2, 3, 8, 9, 10, 11, 14, 15})
        off.days.emplace_back(at(date == 8 ? 4 : date, 9), at(date, 15));
    ok &= ends_with_its_bar(off, 10, true);
    return ok;
}
}  // namespace

int main() {
    const char* const night = "1700-0100,0900-1500";
    bool ok = true;

    // Nobody tells the run that Wednesday, day 2, is off. Tuesday's evening, rows 29 to 36, trades for
    // Thursday, which has six more rows. So Tuesday and Thursday are the two days.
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
    // Thursday's has the rows 29 to 42, and with Tuesday's it makes the two days. "The chart's bars that the run
    // joins from them count" such a night "as a request does: for the next day that trades"
    // (docs/pages/timeframes.md). An array is cut by the usual hours. They end Wednesday with the night, so the
    // array has the rows themselves there, 29 to 36 and 37 to 42. A single day is the last one that is over.
    // expectation corrected: 15-36, 37-56 and 57-84 -> 15-42, 43-70 and 71-98, because a day off that has nothing
    // but its night is no longer one of the two days. So it is below, too, where the run is told of the day off.
    Scene own{"a day off that nobody has told, beside the exchange's days", "futures", "UTC", night, "", "60", "240",
              one_off, "2D", {{"D"}, {"D", true}}};
    for (std::size_t k = 0; k < one_off.size(); k += 14) own.official.push_back(own_bar(one_off, k, k + 14));
    ok &= shows(own, {{"15-42: 29-42*", "43-70: 57-70*", "71-98: 85-98*"},
                      {"15-42: 15-28* 29-36 37-42", "43-70: 43-56* 57-70*", "71-98: 71-84* 85-98*"}});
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
    // The same Saturday with two hours in the evening alone, the rows 139 and 140.
    month.name = "a month that ends with an evening alone";
    month.rows.clear();
    for (const int date : may) trade(month.rows, date, date == 145 ? 18 : 9, date == 145 ? 20 : 15);
    ok &= shows(month, {{"7-140: 139-140"}, {"7-140: 109-140"}});

    for (const bool listed : {false, true})
        for (const int from : {18, 15}) {
            for (const char* const chart : {"60", "240"})
                for (const bool official : {false, true}) ok &= with_an_evening(listed, from, chart, official);
            ok &= with_an_evening(listed, from, "1D", false);
        }

    // On a chart of days with early and late trading such an evening has a bar of its own, too. It is that of
    // Friday, 28 February, a listed day off or one that nobody has told, with the rows 505 and 506. The data begin
    // on 1 January. So this evening ends a month and a pair of months, although the date behind it, a Saturday, lies
    // in the next ones. These begin on Monday, with row 507.
    for (const std::int32_t off : {0, 20250228})
        for (const bool ahead : {false, true}) {
            Scene late{off ? "an evening alone behind late trading, a listed day off"
                           : "an evening alone behind late trading",
                       "stock", "UTC", "0600-1800:23456", "0900-1500:23456", "60", "1D", {}, "M", {{"60"}}};
            for (int date = -5; date <= 60; ++date)
                if ((date + 7) % 7 < 5) trade(late.rows, date, date == 53 ? 18 : 6, date == 53 ? 20 : 18);
            late.day_off = off;
            late.ahead = ahead;
            std::vector<std::string> months{"1-276: 276-276", "277-506: 506-506"}, pairs{"1-506: 506-506"};
            // With lookahead the last one shows as well, which isn't over.
            if (ahead)
                for (auto* const periods : {&months, &pairs}) periods->push_back("507-566: 566-566");
            ok &= shows(late, {months});
            late.outer = "2M";
            ok &= shows(late, {pairs});
        }

    // A night and a day that name their days. The bars of Friday's evening and of the Saturday, rows 71 to 84, go
    // on into Monday's day, 71 to 90, and Monday's week begins with them (docs/pages/mtf.md). A request in a week
    // reads the rows of that week: the last day, the last hour and the week itself show whether it ends too early or
    // too late.
    // expectation corrected: on a chart of an hour, and without lookahead on one of days, the Saturday in the week
    // before -> in Monday's week, because so it is recorded on TradingView: one daily bar runs from Friday's evening
    // over such a Saturday to Monday's close, and the new week opens with it. The Saturday's rows by day are made up:
    // within the day TradingView has none there.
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
        bool ahead;
    };
    for (const Chart& chart : {
             Chart{"a Saturday behind a night, chart of an hour", "60", false},
             Chart{"a Saturday behind a night, chart of an hour, lookahead", "60", true},
             Chart{"a Saturday behind a night, chart of days", "1D", false},
             Chart{"a Saturday behind a night, chart of days, lookahead", "1D", true},
             Chart{"a Saturday behind a night, chart of weeks", "1W", false},
             Chart{"a Saturday behind a night, chart of weeks, lookahead", "1W", true}}) {
        Scene apart{chart.name, "futures", "UTC", "1700-0100,0900-1500:23456", "", "60", chart.timeframe,
                    saturday, "W", {{"D", true}, {"D"}, {"60"}, {"W", true}}};
        apart.ahead = chart.ahead;
        std::vector<std::vector<std::string>> expected{
            {"1-70: 1-14 15-28 29-42 43-56 57-70", "71-146: 71-90 91-104 105-118 119-132 133-146"},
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
    // of days, and the Saturday is in Monday's week there, too.
    Scene in_a_day{"the week of such a Saturday inside a day", "futures", "UTC", "1700-0100,0900-1500:23456", "",
                   "60", "60", saturday, "D", {{"W", false, true}}};
    in_a_day.ahead = true;
    ok &= shows(in_a_day, {{"1-14: 1-70", "15-28: 1-70", "29-42: 1-70", "43-56: 1-70", "57-70: 1-70",
                            "71-90: 71-146", "91-104: 71-146", "105-118: 71-146", "119-132: 71-146",
                            "133-146: 71-146", "147-160: 71-146"}});
    in_a_day.name = "the week of such a Saturday inside two hours";
    in_a_day.chart = "1D";
    in_a_day.outer = "120";
    // expectation corrected: the weeks 1-84 and 85-146 -> 1-70 and 71-146, as above.
    ok &= shows(in_a_day, {{"1-2: 1-70", "15-16: 1-70", "29-30: 1-70", "43-44: 1-70", "57-58: 1-70", "71-72: 71-146",
                            "91-92: 71-146", "105-106: 71-146", "119-120: 71-146", "133-134: 71-146",
                            "147-148: 71-146"}});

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

    // The data end with the Saturday, beside the exchange's days. The last of these is stamped on Friday's evening
    // and doesn't say whose bar it is. A chart's own day and week hold the Saturday together with Monday, so the
    // week before ends with Friday, and so does what is asked in it.
    saturday.resize(84);
    for (const auto& [name, chart] : {std::pair("such a Saturday ends the data, chart of days", "1D"),
                                      std::pair("such a Saturday ends the data, chart of weeks", "1W")}) {
        Scene ends{name, "futures", "UTC", "1700-0100,0900-1500:23456", "", "60", chart, saturday, "W",
                   {{"D"}, {"60"}}};
        ends.ahead = true;
        for (std::size_t k = 0; k < saturday.size(); k += 14) ends.official.push_back(own_bar(saturday, k, k + 14));
        ok &= shows(ends, {{"1-70: 57-70*"}, {"1-70: 70-70"}});
    }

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

    // Nobody tells the run that Saturday, day 5, trades, and the hours name no days. Friday's evening, the
    // Saturday's day part, rows 71 to 84, and Monday's rows up to 98 are one day. With lookahead a chart bar
    // sees the period that holds its opening (docs/pages/mtf.md), so a request in that day reads none of
    // Tuesday's rows, 99 and later.
    // expectation corrected: the Saturday's day up to row 84 -> up to 98, because one daily bar over both dates is
    // recorded on TradingView.
    Scene extra{"a Saturday that trades", "futures", "UTC", night, "", "60", "60",
                with_nights({0, 1, 2, 3, 4, 5, 7, 8, 9}), "D", {{"3D"}, {"240", true}, {"60"}}};
    extra.ahead = true;
    extra.day_rows = 14;
    extra.goes_on = 84;
    ok &= check(extra);
    extra.name = "a Saturday that trades, on a chart of four hours";
    extra.chart = "240";
    ok &= check(extra);
    // Of 1440 minutes the first part of that day ends with the Saturday, before its evening.
    extra.name = "a Saturday that trades, in bars of 1440 minutes";
    extra.goes_on = 0;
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

    // A date can trade late alone. Friday, the 10th, is the second of two days, and "a requested day, week or
    // month, or several of them, holds these hours alone" (docs/pages/mtf.md). So the bar of the two ends with
    // Thursday, and a request inside it reads Thursday's late rows, up to 36, and not Friday's one, row 37.
    Scene two{"two days, the second one with a late row alone", "stock", "UTC", "0600-1800:23456",
              "0900-1500:23456", "60", "60", {}, "2D", {{"60"}, {"240"}}};
    for (const int date : {1, 2, 3, 4, 7, 8}) trade(two.rows, date, date == 4 ? 17 : 6, 18);
    two.ahead = true;
    ok &= shows(two, {{"4-21: 24-24", "28-33: 36-36", "41-58: 61-61"},
                      {"4-21: 21-24", "28-33: 33-36", "41-58: 58-61"}});

    // In a week such a date is one of its days. The regular hours of the week have no row of it, and a request inside
    // the week reads its late rows like those of every other day: here Friday's, the rows 49 to 51. On a chart of
    // days the week holds them itself, and what is asked inside of it is the same.
    Scene friday{"a week that ends with late rows alone", "stock", "UTC", "0600-1800:23456", "0900-1500:23456", "60",
                 "60", {}, "W", {{"60"}, {"240", true}}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11}) trade(friday.rows, date, date == 4 ? 15 : 6, 18);
    friday.ahead = true;
    const std::string first_week = "1-4 5-8 9-12 13-16 17-20 21-24 25-28 29-32 33-36 37-40 41-44 45-48 49-51";
    const std::string second_week =
        "52-55 56-59 60-63 64-67 68-71 72-75 76-79 80-83 84-87 88-91 92-95 96-99 100-103 104-107 108-111";
    ok &= shows(friday, {{"4-45: 51-51", "55-108: 111-111"}, {"4-45: " + first_week, "55-108: " + second_week}});
    friday.chart = "1D";
    ok &= shows(friday, {{"1-51: 51-51", "52-111: 111-111"}, {"1-51: " + first_week, "52-111: " + second_week}});

    // The same on the Monday behind a week. "The exchange's daily bars leave out a date that trades only beside
    // these hours" (docs/pages/mtf.md). Its row, the 61st, lies in the next week by its date, and a request
    // inside the first week shows the last one of that week, row 60.
    Scene monday{"a Monday with a late row alone, beside the exchange's days", "stock", "UTC", "0600-1800:23456",
                 "0900-1500:23456", "60", "1D", {}, "W", {{"60"}, {"240"}}};
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11}) {
        const auto first = monday.rows.size();
        trade(monday.rows, date, date == 7 ? 17 : 6, 18);
        if (date != 7) monday.official.push_back(own_bar(monday.rows, first + 3, first + 9));
    }
    // Without lookahead "a day, week or month ahead of it is over only with that date's last bar" (the same page), and
    // what is asked in the week ends with row 60 all the same.
    for (const bool ahead : {false, true}) {
        monday.ahead = ahead;
        ok &= shows(monday, {{"4-57: 60-60", "65-106: 109-109"}, {"4-57: 57-60", "65-106: 106-109"}});
    }
    monday.name = "a Monday with a late row alone, beside the exchange's days, on a chart of weeks";
    monday.chart = "1W";
    ok &= shows(monday, {{"1-60: 60-60", "61-109: 109-109"}, {"1-60: 57-60", "61-109: 106-109"}});
    monday.name = "a Monday with a late row alone, beside the exchange's weeks";
    monday.chart = "1D";
    monday.own = "W";
    monday.official = {own_bar(monday.rows, 3, 57), own_bar(monday.rows, 64, 106)};
    for (const bool ahead : {false, true}) {
        monday.ahead = ahead;
        ok &= shows(monday, {{"4-57*: 60-60", "65-106*: 109-109"}, {"4-57*: 57-60", "65-106*: 106-109"}});
    }
    // The Monday can have early rows alone, the 61st and the 62nd.
    monday.name = "a Monday with early rows alone, beside the exchange's weeks";
    monday.rows.clear();
    for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11}) trade(monday.rows, date, 6, date == 7 ? 8 : 18);
    monday.official = {own_bar(monday.rows, 3, 57), own_bar(monday.rows, 65, 107)};
    for (const bool ahead : {false, true}) {
        monday.ahead = ahead;
        ok &= shows(monday, {{"4-57*: 60-60", "66-107*: 110-110"}, {"4-57*: 57-60", "66-107*: 107-110"}});
    }
    // And the first date of a month can be such a one: Monday, the 3rd of February, day 28, with row 241.
    monday.name = "a month in front of a Monday with a late row alone, beside the exchange's months";
    monday.ahead = false;
    monday.outer = monday.own = "M";
    monday.rows.clear();
    for (int date = 0; date < 32; ++date)
        if (date % 7 < 5) trade(monday.rows, date, date == 28 ? 17 : 6, 18);
    monday.official = {own_bar(monday.rows, 3, 237), own_bar(monday.rows, 244, monday.rows.size())};
    ok &= shows(monday, {{"4-237*: 240-240"}, {"4-237*: 237-240"}});

    // Such a Monday can be a day off that trades, the rows 61 to 72. "What trades in them on a listed day off
    // belongs to the next trading day" (the same page), and that is Tuesday, with the late row 73 alone. So the
    // exchange has no bar for either date, and the first week ends with Friday's one and with row 60.
    for (const char* const chart : {"60", "1D"})
        for (const bool listed : {false, true}) {
            const auto name = std::string("a day off that trades for a date with a late row alone, chart of ") + chart
                + (listed ? ", with a list of all trading days" : "");
            Scene off{name.c_str(), "stock", "UTC", "0600-1800:23456", "0900-1500:23456", "60", chart, {}, "W",
                      {{"60"}, {"240"}}};
            off.day_off = 20250113;
            for (const int date : {0, 1, 2, 3, 4, 7, 8, 9, 10, 11}) {
                const auto first = off.rows.size();
                trade(off.rows, date, date == 8 ? 17 : 6, 18);
                if (date < 7 || date > 8) off.official.push_back(own_bar(off.rows, first + 3, first + 9));
                if (listed && date != 8) off.days.emplace_back(at(date, 6), at(date == 7 ? 8 : date, 18));
            }
            off.ahead = true;
            ok &= shows(off, {{"4-57: 60-60", "77-106: 109-109"}, {"4-57: 57-60", "77-106: 106-109"}});
        }

    // A date with a late row alone can be the last one of a longer period, too. That one is over with the outer bar
    // all the same: "a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md).
    // Here a week ends with Friday, the 24th of January, day 18, the second one of two days. Then February 2027 does
    // so with its last Friday, day 781, inside a week.
    Scene last{"a week that ends with a late row alone, inside two days", "stock", "UTC", "0600-1800:23456",
               "0900-1500:23456", "60", "60", {}, "2D", {{"W"}}};
    for (const int date : {11, 14, 15, 16, 17, 18, 21, 22}) trade(last.rows, date, date == 18 ? 17 : 6, 18);
    last.ahead = true;
    ok &= shows(last, {{"4-21:", "28-45:", "52-57: 16-57", "65-82: 16-57"}});
    last.name = "a month that ends with a late row alone, inside a week";
    last.outer = "W";
    last.inner = {{"M"}};
    last.rows.clear();
    for (int date = 756; date < 782; ++date)
        if (date % 7 < 5) trade(last.rows, date, date == 781 ? 17 : 6, 18);
    for (const int date : {784, 785}) trade(last.rows, date, 6, 18);
    ok &= shows(last, {{"4-57:", "64-117:", "124-177:", "184-225: 4-225", "233-250: 4-225"}});

    // On a chart of two days Friday, the 17th, shares its bar with Monday. By the list of all trading days it
    // closes at noon, with row 27. The week ends there, and a request inside it reads none of Monday's rows.
    Scene pairs{"a week that ends early inside a chart bar", "stock", "UTC", "0900-1500:23456", "", "60", "2D", {}, "W",
                {{"60"}, {"D", true}}};
    for (const int date : {7, 8, 9, 10, 11, 14, 15, 16, 17, 18}) {
        const int until = date == 11 ? 12 : 15;
        trade(pairs.rows, date, 9, until);
        pairs.days.emplace_back(at(date, 9), at(date, until));
    }
    pairs.ahead = true;
    ok &= shows(pairs, {{"1-27: 27-27", "28-57: 57-57"},
                        {"1-27: 1-6 7-12 13-18 19-24 25-27", "28-57: 28-33 34-39 40-45 46-51 52-57"}});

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

    // Beside such bars a Saturday that trades is the first date of a chart bar of two days, with Monday as the
    // second one. The usual hours open that bar on Monday. What is asked inside of it, or inside of the
    // Saturday's own day, reads the week that ends with the Saturday, also where the first row of it is missing.
    // The dates are counted from 1 January. So the first whole pair is that of the 13th and the 14th, days 7 and
    // 8, with which the rows begin, and the Saturday, day 19, is the first one of its pair.
    for (const int opens : {9, 10}) {
        Scene weekend{"a Saturday in front of a Monday, beside daily bars stamped at midnight", "stock", "UTC",
                      "0900-1500:23456", "", "60", "2D", {}, "2D", {{"W", false, true}}};
        for (const int date : {7, 8, 9, 10, 11, 14, 15, 16, 17, 18, 19, 21, 22, 23, 24, 25}) {
            const auto first = weekend.rows.size();
            trade(weekend.rows, date, date == 19 ? opens : 9, 15);
            weekend.official.push_back(own_bar(weekend.rows, first, weekend.rows.size()));
            weekend.official.back().timestamp = at(date, 0);
        }
        weekend.ahead = true;
        const bool whole = opens == 9;
        ok &= shows(weekend, whole
            ? std::vector<std::vector<std::string>>{
                {"1-12: 1-30", "13-24: 1-30", "25-36: 1-30", "37-48: 31-66", "49-60: 31-66", "61-72: 31-66",
                 "73-84: 67-96", "85-96: 67-96"}}
            : std::vector<std::vector<std::string>>{
                {"1-12: 1-30", "13-24: 1-30", "25-36: 1-30", "37-48: 31-65", "49-60: 31-65", "61-71: 31-65",
                 "72-83: 66-95", "84-95: 66-95"}});
        weekend.outer = "D";
        weekend.inner = {{"W", false, true}, {"60"}};
        ok &= shows(weekend, whole
            ? std::vector<std::vector<std::string>>{
                {"1-6*: 1-30", "13-18*: 1-30", "25-30*: 1-30", "37-42*: 31-66", "49-54*: 31-66", "61-66*: 31-66",
                 "73-78*: 67-96", "85-90*: 67-96"},
                {"1-6*: 6-6", "13-18*: 18-18", "25-30*: 30-30", "37-42*: 42-42", "49-54*: 54-54", "61-66*: 66-66",
                 "73-78*: 78-78", "85-90*: 90-90"}}
            : std::vector<std::vector<std::string>>{
                {"1-6*: 1-30", "13-18*: 1-30", "25-30*: 1-30", "37-42*: 31-65", "49-54*: 31-65", "61-65*: 31-65",
                 "72-77*: 66-95", "84-89*: 66-95"},
                {"1-6*: 6-6", "13-18*: 18-18", "25-30*: 30-30", "37-42*: 42-42", "49-54*: 54-54", "61-65*: 65-65",
                 "72-77*: 77-77", "84-89*: 89-89"}}, true);
    }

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

    ok &= with_the_next_bar_close_by();
    ok &= beside_days_stamped_behind_their_openings();
    return ok ? 0 : 1;
}
