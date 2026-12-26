#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Where the hours put a night in front of the day, as 1700-0100,0900-1500:23456 does, a Saturday that
// trades goes on into Monday's day, week and month where nobody says anything else
// (docs/pages/mtf.md). The exchange's own daily bars can say more. Where they have no bar for that date,
// the next one holds its rows, and that bar tells their day, their week and their month (the same page).
// It opens with Friday's evening, whatever its stamp is: that evening, or midnight, which "carries only a
// date" (docs/pages/timeframes.md). So a request shows no price of the Saturday in the week before, known
// before the run or made during it, with lookahead or without, on a chart of an hour and on one of days,
// also while the data end with the Saturday. A file that has a bar for the Saturday says the other thing:
// the date is a day of its own, in the week and the month of its date. The same goes for a run that is told
// of the date by the list of all trading days or by hours of its own. Monday's night can trade on the
// Saturday's evening then, though the hours have it on Friday's, and it is Monday's all the same. The exchange's
// weeks can lie beside its days, and one of them ends with the Saturday. On a chart of an hour all this is the
// same whether the hours come in one entry or by weekday.
//
// A night on Friday's evening that is Monday's by the text stays that, also if nobody trades on the Monday and nobody
// has told of the day off: it opens the new week, whether the exchange has a bar for that night alone or one for it
// and the Tuesday. And a month can begin with a Saturday or a Sunday that trades. It opens there, and the one before is
// over by then, also where the bars come from another seller, with the same times and other prices. So it is with a
// week or a month whose first date trades in its evening alone. The exchange's bar has the stamp of that evening.
//
// On a chart of days a request for a day without lookahead "gives the chart's own bars" (the same page), one for
// each of them. A run that nobody told has the Saturday in Monday's bar, and the file's two bars are one there,
// from the open of the first to the close of the last. Beside hours without a night a Sunday's few rows are a
// chart bar of their own. Where the file has none for it, the request has the chart bar itself. By weekday the
// hours still have a Saturday on file in Monday's week there if nobody tells the run of it. That is wrong, and it
// isn't asked here. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

// An hour of a day, in UTC. Day 0 is Monday, 27 January 2025, and the Saturday, day 5, is 1 February.
constexpr Stamp at(int day, int hour) { return 1'737'936'000'000 + (day * 24 + hour) * Stamp{3'600'000}; }

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};
constexpr Request requests[]{{"D", true}, {"D", false}, {"W", true}, {"W", false}, {"M", true}, {"M", false}};
constexpr std::size_t count = std::size(requests), plain_day = 1;  // the place of "D" without lookahead

// The same hours twice. The night of a Monday is on Friday's evening in both.
constexpr const char* texts[]{"1700-0100,0900-1500:23456", "1700F-0100,0900-1500:3456|1700F3-0100F2,0900-1500:2"};

// What generated code builds for a request that is made while the script runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = none;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the requests are made while the script runs
    struct Read {
        int first, last;  // the rows of the chart bar
        std::vector<double> values;
        Stamp opens;
        Bar day;           // the last bar of the plain request for a day that is known before the run
        std::size_t days;  // how many it has had
    };
    std::vector<Read> reads;
    std::vector<double> now = std::vector<double>(count, none), first_ones = now;
    Bar last_day{};
    std::size_t days = 0;

    Script(bool made, const char* hours) : during(made) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < count; ++i)
            register_security_eval(static_cast<int>(i), requests[i].timeframe, input_tf_, requests[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto i = static_cast<std::size_t>(id);
        if (i == plain_day) {
            last_day = bar;
            ++days;
        }
        now[i] = bar.close;
        if (current_request_delivery(id).eligible) first_ones[i] = bar.close;
    }
    double read(std::size_t i) {
        if (!during)
            return current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected
                ? first_ones[i] : now[i];
        auto& service = runtime_contexts();
        const std::string timeframe = requests[i].timeframe;
        const auto handle = service.get_or_create({i + 1, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, requests[i].ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).value;
    }
    void on_source_bar(const Bar& bar) override {
        Read chart{static_cast<int>(bar.open), static_cast<int>(bar.close), {}, bar.timestamp, last_day, days};
        for (std::size_t i = 0; i < count; ++i) chart.values.push_back(read(i));
        reads.push_back(std::move(chart));
    }
};

// A bar of the exchange, with its rows from 1 on. It shows its last row's price plus 1000. Behind the end of the
// file a day has the prices of its rows.
struct Day {
    int date, first, last;
    bool over = true;  // else the data end in it
    bool filed = true;
    double close() const { return (filed ? 1000 : 0) + last; }
};

// The number of the day, the week or the month of a date.
int period_of(const std::string& timeframe, int date) {
    return timeframe == "D" ? date : timeframe == "W" ? date / 7 : date < 5 ? 1 : 2;
}

// With lookahead a chart bar reads the period that holds its first row, up to its end or as far as the data go,
// else the last one that is over with its last row. January began before the data, and so it reads nothing.
double expected(const Request& request, const std::vector<Day>& days, int first, int last) {
    const std::string timeframe = request.timeframe;
    double shown = none;
    for (std::size_t i = 0; i < days.size();) {
        const int period = period_of(timeframe, days[i].date), begins = days[i].first;
        while (i < days.size() && period_of(timeframe, days[i].date) == period) ++i;
        const Day& end = days[i - 1];
        const bool over = end.over && (timeframe == "D" || end.date % 7 >= 4);
        if (request.ahead ? begins <= first && first <= end.last : over && end.last <= last)
            shown = timeframe == "M" && period == 1 ? none : end.close();
    }
    return shown;
}

void trade(std::vector<Bar>& rows, int day, int from, int until) {
    for (int hour = from; hour < until; ++hour) {
        const auto k = static_cast<double>(rows.size() + 1);
        rows.push_back({k, k, k, k, 1, at(day, hour)});
    }
}

// Whether the request for a day without lookahead has the chart bar `at` as its own bar of that number. The
// prices of the exchange lie `above` the rows. If it is `stamped`, its time is that of the chart bar, too.
bool has_chart_bar(const Script& script, std::size_t at, double above, bool stamped, const std::string& scene) {
    const auto& chart = script.reads[at];
    const Bar& got = chart.day;
    const double open = above + chart.first, close = above + chart.last;
    if (got.open == open && got.low == open && got.high == close && got.close == close && chart.days == at + 1
        && (!stamped || got.timestamp == chart.opens)) return true;
    std::cerr << "FAIL [" << scene << "] D, chart bar of the rows " << chart.first << " to " << chart.last
              << ": expected bar " << at + 1 << " from " << open << " to " << close << " at " << chart.opens
              << ", got bar " << chart.days << " from " << got.open << " to " << got.close << " between " << got.low
              << " and " << got.high << " at " << got.timestamp << '\n';
    return false;
}

enum Told { Nothing, AllDays, OwnHours };
constexpr const char* words[]{"", ", all trading days listed", ", hours of its own"};

// The file can have two dates more, Tuesday and Wednesday `behind` the data. They trade at its last price. And the
// exchange's `weeks` can lie beside it.
bool check(const char* hours, const std::string& name, const std::vector<Bar>& rows, const std::vector<Day>& days,
           bool midnight, Told told, const char* chart, bool behind = false, bool weeks = false) {
    std::vector<Bar> official, official_weeks;
    SessionDates listed;
    int week = -1;
    for (const Day& day : days) {
        const auto& opens = rows[static_cast<std::size_t>(day.first - 1)];
        const double open = 1000 + day.first, close = 1000 + day.last;
        if (day.filed) official.push_back({open, close, open, close, 1, midnight ? at(day.date, 0) : opens.timestamp});
        listed.emplace_back(opens.timestamp, at(day.date, 15));
        if (period_of("W", day.date) != week) official_weeks.push_back(official.back());
        else official_weeks.back().high = official_weeks.back().close = close;
        week = period_of("W", day.date);
    }
    if (behind)
        for (const int date : {8, 9}) {
            const double price = official.back().close;
            official.push_back({price, price, price, price, 1, midnight ? at(date, 0) : at(date - 1, 17)});
        }
    bool ok = true;
    for (const bool made : {false, true}) {
        Script script(made, hours);
        const auto beside = [&script](const char* timeframe, const std::vector<Bar>& bars) {
            return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
        };
        bool taken = beside("D", official) && (!weeks || beside("W", official_weeks));
        if (told == AllDays) taken = taken && script.set_symbol_calendar(listed);
        if (told == OwnHours) taken = taken && script.add_session_correction(20250201, "1700-0100,0900-1500");
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
        const std::string scene = std::string(hours) + ", " + name + words[told]
            + (weeks ? ", its weeks beside it" : "") + (midnight ? ", stamped at midnight" : ", stamped at the opening")
            + ", chart " + chart + (made ? ", made during the run" : "");
        if (!taken || !script.last_error().empty() || script.reads.empty()) {
            std::cerr << "NOT PLAYED [" << scene << "]: '" << script.last_error() << "'\n";
            ok = false;
            continue;
        }
        // A month without lookahead is asked beside its own file alone (check_files).
        for (std::size_t i = 0; i + 1 < count; ++i)
            for (const auto& bar : script.reads) {
                const double want = expected(requests[i], days, bar.first, bar.last), got = bar.values[i];
                if (got == want || (std::isnan(got) && std::isnan(want))) continue;
                ok = false;
                std::cerr << "FAIL [" << scene << "] " << requests[i].timeframe
                          << (requests[i].ahead ? " with lookahead" : "") << ", chart bar of the rows " << bar.first
                          << " to " << bar.last << ": expected " << want << ", got " << got << '\n';
                break;
            }
        if (made || chart != std::string("1D")) continue;
        // The last chart bar can end behind the data. It shows no bar of its own then.
        for (std::size_t at = 0; at < script.reads.size(); ++at) {
            const auto& bar = script.reads[at];
            if (expected(requests[plain_day], days, bar.first, bar.last) == 1000 + bar.last
                && !has_chart_bar(script, at, 1000, !midnight && told == Nothing, scene)) {
                ok = false;
                break;
            }
        }
    }
    return ok;
}

// The Sunday is date 6. The exchange has a bar for each of the other days.
bool check_sunday() {
    std::vector<Bar> rows, official;
    for (const int date : {0, 1, 2, 3, 4, 6, 7, 8, 9}) {
        const double open = 1001 + static_cast<double>(rows.size());
        trade(rows, date, date == 6 ? 10 : 9, date == 6 ? 13 : 15);
        const double close = 1000 + static_cast<double>(rows.size());
        if (date != 6) official.push_back({open, close, open, close, 1, at(date, 9)});
    }
    const std::string scene = "the file has no bar for a Sunday";
    Script script(false, "0900-1500:23456");
    const bool taken = script.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    if (!taken || !script.last_error().empty() || script.reads.size() != 9) {
        std::cerr << "NOT PLAYED [" << scene << "]: " << script.reads.size() << " chart bars of 9, '"
                  << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t at = 0; at < script.reads.size(); ++at)
        if (!has_chart_bar(script, at, at == 5 ? 0 : 1000, true, scene)) return false;
    return true;
}

// The hours of a date in which the exchange trades, up to 24 or later where they go on into the next one.
struct Part {
    int date, from, until;
};
struct Trading {
    int date;  // whose bar has these parts
    std::vector<Part> parts;
};
enum Seller { Exchange, OtherOpenings, OtherPrices };
constexpr const char* sellers[]{"", ", another seller's openings", ", another seller's openings and closes"};
enum Files { DaysAlone, MonthsAlone, AllOfThem };
constexpr const char* laid[]{"", ", its months alone beside it", ", its weeks and months beside it"};
enum Rows { OfAnHour, ReadyDays, ReadyDaysAndOneOff };
constexpr const char* sources[]{"", ", made of ready days", ", made of ready days by a run that knows a day off"};

// The exchange's days lie beside a chart of an hour, or of days that the run makes of its rows, alone or with its weeks
// and months, each bar stamped where it opens. Another seller has the same times with other prices. So a request shows
// each bar of them from its last row on, or with lookahead from its first one. On a chart of weeks, and where the
// months lie there alone, only months are asked. Each bar can be stamped at the `midnight` of its date as well, also
// where the rows are the days themselves, stamped at their openings. The day off that a run knows lies behind the data.
bool check_files(const char* hours, const std::string& name, const std::vector<Trading>& exchange, Seller seller,
                 Files given, const std::string& chart = "60", bool midnight = false, Rows source = OfAnHour) {
    struct Filed {
        int period, first, last;
        double close;
    };
    std::vector<Bar> rows, files[3];
    std::vector<Filed> filed[3];
    int night_ends = 0;
    for (const Trading& day : exchange) {
        const auto first = static_cast<int>(rows.size()) + 1;
        for (const Part& part : day.parts) trade(rows, part.date, part.from, part.until);
        const auto last = static_cast<int>(rows.size());
        // Whether a night with a bar of its own is over with its last row or with the next one, nobody has told.
        if (day.parts.size() == 1 && day.parts.front().until == 31) night_ends = last;
        const double open = first - (seller == Exchange ? 0 : 0.25), close = last + (seller == OtherPrices ? 0.25 : 0);
        const auto civil = native_calendar::native_civil_date(at(day.date, 0) / 86'400'000);
        const auto opens = midnight ? at(day.date, 0) : rows[static_cast<std::size_t>(first - 1)].timestamp;
        const int periods[]{day.date, day.date / 7, static_cast<int>(civil.year * 12 + civil.month)};
        for (std::size_t i = 0; i < 3; ++i) {
            if (filed[i].empty() || filed[i].back().period != periods[i]) {
                files[i].push_back({open, close, open, close, 1, opens});
                filed[i].push_back({periods[i], first, last, close});
            } else {
                files[i].back().high = files[i].back().close = filed[i].back().close = close;
                filed[i].back().last = last;
            }
        }
    }
    auto days = files[0];
    for (std::size_t i = 0; i < days.size(); ++i)
        days[i].timestamp = rows[static_cast<std::size_t>(filed[0][i].first - 1)].timestamp;
    const auto& read = source == OfAnHour ? rows : days;
    bool ok = true;
    for (const bool made : {false, true}) {
        Script script(made, hours);
        bool taken = source != ReadyDaysAndOneOff || script.add_session_holiday(20301225);
        for (std::size_t i = given == MonthsAlone ? 2 : 0; i < (given == DaysAlone ? 1 : 3); ++i)
            taken = taken && script.set_native_security_feed(i ? i > 1 ? "M" : "W" : "D", files[i].data(),
                                                             static_cast<int>(files[i].size()));
        if (taken) script.run(read.data(), static_cast<int>(read.size()), source == OfAnHour ? "60" : "1D", chart);
        const std::string scene = std::string(hours) + ", " + name + sellers[seller] + ", chart " + chart
            + sources[source] + laid[given] + (midnight ? ", stamped at midnight" : "")
            + (made ? ", made during the run" : "");
        // The rows end inside a week, and the chart has no bar of that one.
        const bool weekly = chart == "1W";
        const auto bars_due = weekly ? files[1].size() - 1 : chart == "60" ? rows.size() : files[0].size();
        if (!taken || !script.last_error().empty() || script.reads.size() != bars_due) {
            std::cerr << "NOT PLAYED [" << scene << "]: " << script.reads.size() << " chart bars of " << bars_due
                      << ", '" << script.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (std::size_t i = weekly || given == MonthsAlone ? count - 2 : 0; i < count; ++i) {
            const auto& bars = filed[requests[i].timeframe[0] == 'D' ? 0 : requests[i].timeframe[0] == 'W' ? 1 : 2];
            int wrong = 0;
            std::string first_one;
            for (const auto& bar : script.reads) {
                double want = none;
                for (std::size_t one = 0; one < bars.size(); ++one)
                    // Nobody knows yet whether the last week and the last month are over.
                    if (requests[i].ahead ? bars[one].first <= bar.first && bar.first <= bars[one].last
                                          : bars[one].last <= bar.last && (&bars == filed || one + 1 < bars.size()))
                        want = bars[one].close;
                const double got = bar.values[i];
                if (got == want || (std::isnan(got) && std::isnan(want))) continue;
                if (i == plain_day && bar.last == night_ends) continue;
                if (!wrong++)
                    first_one = "row " + std::to_string(bar.first) + ": expected " + std::to_string(want) + ", got "
                        + std::to_string(got);
            }
            if (!wrong) continue;
            ok = false;
            std::cerr << "FAIL [" << scene << "] " << requests[i].timeframe
                      << (requests[i].ahead ? " with lookahead" : "") << " is wrong on " << wrong << " of "
                      << script.reads.size() << " bars, first on " << first_one << '\n';
        }
    }
    return ok;
}

// One date trades out of turn, and a weekday can be off beside it. Nobody has told of either. Three months of days
// begin with a Monday, the first day of its month that trades.
bool check_weekends() {
    const struct {
        const char* name;
        int monday;
        Trading special;
        int off;
    } scenes[]{{"a month begins with a Saturday that trades", 217, {278, {{278, 9, 15}}}, 0},
               {"a month begins with a Sunday that trades", 308, {370, {{370, 9, 15}}}, 0},
               {"a Saturday trades in front of a Monday off", 217, {229, {{229, 9, 15}}}, 231},
               {"a Friday trades in its evening alone", 217, {228, {{228, 18, 20}}}, 0},
               {"a Monday trades in its evening alone", 217, {231, {{231, 18, 20}}}, 0},
               {"a month begins with a Friday that trades in its evening alone", 126, {186, {{186, 18, 20}}}, 0}};
    bool ok = true;
    for (const auto& scene : scenes) {
        std::vector<Trading> exchange;
        for (int date = scene.monday; date < scene.monday + 95; ++date)
            if (date == scene.special.date) exchange.push_back(scene.special);
            else if (date % 7 < 5 && date != scene.off) exchange.push_back({date, {{date, 9, 15}}});
        const bool opens_month = native_calendar::native_civil_date(at(scene.special.date, 0) / 86'400'000).day == 1;
        for (const char* const hours : {"0900-1500", "0900-1500:23456", "0900-1500#20270104/0900-1600",
                                        "0900-1500:3456|0900-1500:2"}) {
            for (const Files given : {DaysAlone, AllOfThem}) {
                for (const Seller seller : {Exchange, OtherOpenings, OtherPrices})
                    ok &= check_files(hours, scene.name, exchange, seller, given);
                ok &= check_files(hours, scene.name, exchange, Exchange, given, "1D");
            }
            for (const bool midnight : {false, true}) {
                if (!opens_month) continue;
                ok &= check_files(hours, scene.name, exchange, Exchange, AllOfThem, "1W", midnight);
                for (const char* const chart : {"60", "1D", "1W"})
                    ok &= check_files(hours, scene.name, exchange, Exchange, MonthsAlone, chart, midnight);
                for (const char* const chart : {"1D", "1W"})
                    for (const Rows source : {ReadyDays, ReadyDaysAndOneOff})
                        ok &= check_files(hours, scene.name, exchange, Exchange, MonthsAlone, chart, midnight, source);
            }
        }
    }
    return ok;
}

// A Monday off, of which nobody has told, stands behind a night on Friday's evening. That night opens the new week,
// whether the exchange has a bar for it alone or one for it and the Tuesday. From Tuesday on the days can trade in one
// piece, from evening to evening.
bool check_monday_off() {
    constexpr int monday = 217, off = 231;
    bool ok = true;
    for (const bool pieces : {false, true})
        for (const bool own_bar : {false, true}) {
            std::vector<Trading> exchange;
            for (int date = monday; date < monday + 24; ++date) {
                if (date % 7 > 4) continue;
                Trading day{date, {}};
                const Part night{date - 3, 17, 31};
                if (date % 7 == 0) day.parts.push_back(night);
                else day.parts.push_back({date - 1, 17, pieces ? 31 : 40});
                if (date % 7 == 0 ? date != off : pieces) day.parts.push_back({date, 9, 16});
                if (date == off + 1 && !own_bar) {
                    day.parts.insert(day.parts.begin(), exchange.back().parts.front());
                    exchange.pop_back();
                }
                exchange.push_back(day);
            }
            const std::string name = std::string("Monday is off behind Friday's night, ")
                + (own_bar ? "which has a bar of its own" : "and Tuesday's bar has it");
            for (const char* const hours : pieces
                     ? std::vector<const char*>{"1700-0700,0900-1600:23456",
                                                "1700F-0700,0900-1600:3456|1700F3-0700F2,0900-1600:2"}
                     : std::vector<const char*>{"1700-1600:3456|1700F3-0700F2,0900-1600:2"})
                for (const Files given : {DaysAlone, AllOfThem})
                    ok &= check_files(hours, name, exchange, Exchange, given);
        }
    return ok;
}
}  // namespace

int main() {
    // Five days with a night each, then the Saturday with the one on Friday's evening: the rows 71 to 84.
    std::vector<Bar> rows;
    int evening = -3;
    for (const int date : {0, 1, 2, 3, 4, 5}) {
        trade(rows, evening, 17, 25);
        trade(rows, date, 9, 15);
        evening = date;
    }
    const auto cut = rows;
    trade(rows, 7, 9, 15);  // Monday has no night: 85 to 90
    evening = 7;
    for (const int date : {8, 9, 10, 11, 14}) {
        trade(rows, evening, 17, 25);
        trade(rows, date, 9, 15);
        evening = date;
    }
    const std::vector<Day> next{{8, 91, 104}, {9, 105, 118}, {10, 119, 132}, {11, 133, 146}, {14, 147, 160}};
    std::vector<Day> with_monday{{0, 1, 14}, {1, 15, 28}, {2, 29, 42}, {3, 43, 56}, {4, 57, 70}};
    auto own = with_monday, begun = with_monday;
    with_monday.push_back({7, 71, 90});
    with_monday.insert(with_monday.end(), next.begin(), next.end());
    own.push_back({5, 71, 84});
    own.push_back({7, 85, 90});
    own.insert(own.end(), next.begin(), next.end());
    // Here Monday's bar holds the Saturday's rows alone, so far.
    begun.push_back({7, 71, 84, false});
    auto ended = begun;
    ended.back().filed = false;
    // Each date has a night of its own, Monday the one on the Saturday's evening.
    std::vector<Bar> nights;
    std::vector<Day> each;
    evening = -3;
    for (const int date : {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14}) {
        const auto before = static_cast<int>(nights.size());
        trade(nights, evening, 17, 25);
        trade(nights, date, 9, 15);
        each.push_back({date, before + 1, static_cast<int>(nights.size())});
        evening = date;
    }

    bool ok = check_sunday();
    ok &= check_weekends();
    ok &= check_monday_off();
    for (const char* const hours : texts) {
        for (const char* const chart : {"60", "1D"}) {
            const bool joins_by_weekday = hours != texts[0] && chart != std::string("60");
            for (const bool midnight : {false, true}) {
                ok &= check(hours, "the file has no bar for the Saturday", rows, with_monday, midnight, Nothing, chart);
                for (const Told told : {AllDays, OwnHours})
                    ok &= check(hours, "the file has a bar for the Saturday", rows, own, midnight, told, chart);
                if (joins_by_weekday) continue;
                ok &= check(hours, "the file has a bar for the Saturday", rows, own, midnight, Nothing, chart);
                for (const bool weeks : {false, true})
                    ok &= check(hours, "the file has a bar for the Saturday, and Monday's night is on its evening",
                                nights, each, midnight, Nothing, chart, false, weeks);
            }
            // A stamp on Friday's evening doesn't tell yet whose bar it is. One at midnight has Monday's date.
            ok &= check(hours, "the data end with the Saturday", cut, begun, true, Nothing, chart);
            // Where the file goes on, its next bar opens on Monday's evening. So the one before is Monday's.
            for (const bool midnight : {false, true})
                ok &= check(hours, "the data end with the Saturday, the file goes on", cut, begun, midnight, Nothing,
                            chart, true);
            // Where it ends with Friday's bar, it says nothing of the evening behind that. So the Saturday is Monday's.
            for (const bool midnight : {false, true})
                ok &= check(hours, "the data end with the Saturday, the file with Friday", cut, ended, midnight,
                            Nothing, chart);
        }
        // On a chart of days it is Monday's, as the chart's own bar is, which holds the Saturday. That one isn't over
        // here, so no chart bar has the Saturday's prices, and the week before shows none.
        ok &= check(hours, "the data end with the Saturday", cut, begun, false, Nothing, "1D");
    }
    return ok ? 0 : 1;
}
