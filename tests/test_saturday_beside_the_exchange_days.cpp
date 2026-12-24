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
// of the date by the list of all trading days or by hours of its own.
//
// On a chart of days a request for a day without lookahead "gives the chart's own bars" (the same page), one for
// each of them. A run that nobody told has the Saturday in Monday's bar, and the file's two bars are one there,
// from the open of the first to the close of the last. Beside hours without a night a Sunday's few rows are a
// chart bar of their own. Where the file has none for it, the request has the chart bar itself. The dates and
// the prices are made up.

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
constexpr Request requests[]{{"D", true}, {"D", false}, {"W", true}, {"W", false}, {"M", true}};
constexpr std::size_t count = std::size(requests), plain_day = 1;  // the place of "D" without lookahead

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

    explicit Script(bool made, const char* hours = "1700-0100,0900-1500:23456") : during(made) {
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

// The file can have two dates more, Tuesday and Wednesday `behind` the data. They trade at its last price.
bool check(const std::string& name, const std::vector<Bar>& rows, const std::vector<Day>& days, bool midnight,
           Told told, const char* chart, bool behind = false) {
    std::vector<Bar> official;
    SessionDates listed;
    for (const Day& day : days) {
        const auto& opens = rows[static_cast<std::size_t>(day.first - 1)];
        const double open = 1000 + day.first, close = 1000 + day.last;
        if (day.filed) official.push_back({open, close, open, close, 1, midnight ? at(day.date, 0) : opens.timestamp});
        listed.emplace_back(opens.timestamp, at(day.date, 15));
    }
    if (behind)
        for (const int date : {8, 9}) {
            const double price = official.back().close;
            official.push_back({price, price, price, price, 1, midnight ? at(date, 0) : at(date - 1, 17)});
        }
    bool ok = true;
    for (const bool made : {false, true}) {
        Script script(made);
        bool taken = script.set_native_security_feed("D", official.data(), static_cast<int>(official.size()));
        if (told == AllDays) taken = taken && script.set_symbol_calendar(listed);
        if (told == OwnHours) taken = taken && script.add_session_correction(20250201, "1700-0100,0900-1500");
        if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
        const std::string scene = name + words[told] + (midnight ? ", stamped at midnight" : ", stamped at the opening")
            + ", chart " + chart + (made ? ", made during the run" : "");
        if (!taken || !script.last_error().empty() || script.reads.empty()) {
            std::cerr << "NOT PLAYED [" << scene << "]: '" << script.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (std::size_t i = 0; i < count; ++i)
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

    bool ok = check_sunday();
    for (const char* const chart : {"60", "1D"}) {
        for (const bool midnight : {false, true}) {
            ok &= check("the file has no bar for the Saturday", rows, with_monday, midnight, Nothing, chart);
            for (const Told told : {Nothing, AllDays, OwnHours})
                ok &= check("the file has a bar for the Saturday", rows, own, midnight, told, chart);
        }
        // A stamp on Friday's evening doesn't tell yet whose bar it is. One at midnight has Monday's date.
        ok &= check("the data end with the Saturday", cut, begun, true, Nothing, chart);
        // Where the file goes on, its next bar opens on Monday's evening. So the one before is Monday's.
        for (const bool midnight : {false, true})
            ok &= check("the data end with the Saturday, the file goes on", cut, begun, midnight, Nothing, chart, true);
        // Where it ends with Friday's bar, it says nothing of the evening behind that. So the Saturday is Monday's.
        for (const bool midnight : {false, true})
            ok &= check("the data end with the Saturday, the file with Friday", cut, ended, midnight, Nothing, chart);
    }
    // On a chart of days it is Monday's, as the chart's own bar is, which holds the Saturday. That one isn't over
    // here, so no chart bar has the Saturday's prices, and the week before shows none.
    ok &= check("the data end with the Saturday", cut, begun, false, Nothing, "1D");
    return ok ? 0 : 1;
}
