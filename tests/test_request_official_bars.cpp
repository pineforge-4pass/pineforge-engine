#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Recorded on TradingView on a 60-minute chart of a US share: a day, a week and a month that a script asks for
// while it runs, as in a loop, have the close that the exchange gives them. In 6 of 9 cases no bar of the chart
// had that close. A host hands these bars in with strategy_set_native_security_feed. Then "every completed
// request.security bucket of that timeframe carries the native bar's OHLCV", and a week "with no feed of its own
// reads the daily feed's bars aggregated" (pineforge.h), whichever way the script asks, with gaps on, too, and on
// Heikin-Ashi bars. Those from before the run's first row count from the stated start on (security_range_start_ms
// there), and a week or a month that began before it is left out. Here the rows trade near 100 and the exchange's
// bars far above, so that each value tells where it is from. The dates and the prices are made up.

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr std::int64_t thursday = 84 * day;  // 26 March 1970, 00:00 UTC

// The trading days, counted from that Thursday. The market opens at 9:00 and closes at 15:00. The run's rows
// begin with day 2, a Monday, and end with day 8, a Tuesday. April begins with day 4.
constexpr std::int64_t date(int trading_day) {
    return thursday + (trading_day < 2 ? trading_day : trading_day < 7 ? trading_day + 2 : trading_day + 4) * day;
}

Bar official(double level, std::size_t number, std::int64_t opening) {
    const double price = level + 10 * static_cast<double>(number);
    return {price - 2, price + 3, price - 5, price, 1, opening};
}

// The exchange's bars of so many hours from day 0 on. A day of six hours is one bar.
std::vector<Bar> official_bars(double level, int hours, int until = 9) {
    std::vector<Bar> out;
    for (int trading_day = 0; trading_day < until; ++trading_day)
        for (int at = 9; at < 15; at += hours)
            out.push_back(official(level, out.size(), date(trading_day) + at * hour));
    return out;
}

// The bars from `first` to `last` as one.
Bar joined(const std::vector<Bar>& bars, std::size_t first, std::size_t last) {
    Bar out = bars[first];
    for (auto i = first + 1; i <= last; ++i) {
        out.high = std::max(out.high, bars[i].high);
        out.low = std::min(out.low, bars[i].low);
        out.close = bars[i].close;
        out.volume += bars[i].volume;
    }
    return out;
}

// The close is the middle of the four prices, the open the middle of the bar before.
std::vector<Bar> heikin_ashi(std::vector<Bar> bars) {
    double open = (bars.front().open + bars.front().close) / 2, close = open;
    for (Bar& bar : bars) {
        open = (open + close) / 2;
        close = (bar.open + bar.high + bar.low + bar.close) / 4;
        bar = {open, std::max({bar.high, open, close}), std::min({bar.low, open, close}), close,
               bar.volume, bar.timestamp};
    }
    return bars;
}

struct Asked {
    std::string timeframe;
    std::vector<Bar> bars;          // that the request gives, in their order
    std::function<int(int)> shows;  // which of them a chart bar shows, or -1
    bool ahead = false, gaps = false, heikinashi = false;
};

// A bar with its number in the request's own history.
std::string text(const Bar& bar, std::int64_t number) {
    std::string out;
    for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
        out += std::to_string(static_cast<int>(value)) + ' ';
    return out + "as number " + std::to_string(number);
}

struct Host final : source::PineStrategyHost {
    struct Reader {
        std::string now;
        std::vector<std::string> reads;  // by chart bar
    };
    const std::vector<Asked>& asked;
    const std::vector<Bar>& rows;
    std::vector<Reader> known, made;  // before the run, and the same requests during it
    std::vector<source::PineRuntimeSecurityCursor> cursors;
    std::uint64_t next = 0;

    Host(const std::vector<Asked>& requests, const std::vector<Bar>& input)
        : asked(requests), rows(input), known(requests.size()), made(requests.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, asked[i].gaps,
                                   asked[i].heikinashi);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        known[static_cast<std::size_t>(id)].now = text(bar, current_request_delivery(id).requested_slot);
    }
    void clear_security(int id) override { known[static_cast<std::size_t>(id)].now.clear(); }
    void on_source_bar(const Bar&) override {
        if (cursors.empty())
            for (const Asked& request : asked)
                cursors.push_back(make_runtime_security_cursor(request.timeframe, request.ahead, request.gaps,
                                                               false, request.heikinashi));
        const auto given = std::min<std::uint64_t>(runtime_security_frontier(), rows.size());
        for (std::size_t i = 0; i < asked.size(); ++i) {
            const auto take = [&](const Bar& bar, bool) { made[i].now = text(bar, cursors[i].requested_index); };
            const auto begin = [&] {
                if (asked[i].gaps) made[i].now.clear();
            };
            for (auto at = next; at < given; ++at) cursors[i].feed({rows[at], at, at + 1}, take, begin);
            known[i].reads.push_back(known[i].now);
            made[i].reads.push_back(made[i].now);
        }
        next = given;
    }
};

using Feeds = std::vector<std::pair<std::string, std::vector<Bar>>>;

// A chart of an hour or of days. Its bar n trades at 100 + n. The run gets rows of half an hour or of an hour.
// With `listed` it has the list of all trading days, too, from the first one of March on to one behind the rows.
bool check(const std::string& name, const std::string& chart, const Feeds& feeds, const std::vector<Asked>& asked,
           bool listed = false) {
    bool ok = true;
    SessionDates list;
    for (auto midnight = thursday - 24 * day; midnight < date(8) + 4 * day; midnight += day)
        if (midnight / day % 7 < 2 || midnight / day % 7 > 3)  // no Saturday and no Sunday
            list.emplace_back(midnight + 9 * hour, midnight + 15 * hour);
    for (const int width : {30, 60}) {
        std::vector<Bar> rows;
        std::size_t bars = 0;
        for (int trading_day = 2; trading_day < 9; ++trading_day)
            for (int at = 540; at < 900; at += width) {
                if (at == 540 || (chart == "60" && at % 60 == 0)) ++bars;
                const double price = 99 + static_cast<double>(bars);
                rows.push_back({price, price, price, price, width / 60.0, date(trading_day) + at * minute});
            }
        const auto scene = name + (listed ? ", all trading days listed" : "") + " on a chart of " + chart
            + ", rows of " + std::to_string(width);
        Host host(asked, rows);
        host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(thursday));
        bool taken = !listed || host.set_symbol_calendar(list);
        for (const auto& [timeframe, given] : feeds)
            taken = taken && host.set_native_security_feed(timeframe, given.data(), static_cast<int>(given.size()));
        if (taken) host.run(rows.data(), static_cast<int>(rows.size()), std::to_string(width), chart);
        if (!taken || !host.last_error().empty() || host.known.front().reads.size() != bars) {
            std::cerr << "NOT COMPARED " << scene << ": expected " << bars << " chart bars without error, got "
                      << host.known.front().reads.size() << ", error='" << host.last_error() << "'\n";
            ok = false;
            continue;
        }
        for (std::size_t i = 0; i < asked.size(); ++i) {
            const Asked& request = asked[i];
            for (const auto* reader : {&host.known[i], &host.made[i]}) {
                const bool during = reader == &host.made[i];
                for (std::size_t n = 0; n < bars; ++n) {
                    const int shown = request.shows(static_cast<int>(n));
                    const auto want = shown < 0 ? "" : text(request.bars[static_cast<std::size_t>(shown)], shown);
                    if (reader->reads[n] == want) continue;
                    std::cerr << "FAIL " << scene << ", " << request.timeframe << (request.ahead ? ", lookahead" : "")
                              << (request.gaps ? ", gaps" : "") << (request.heikinashi ? ", Heikin-Ashi" : "")
                              << (during ? ", made during the run" : "") << ", chart bar " << n << ": expected '"
                              << want << "', got '" << reader->reads[n] << "'\n";
                    ok = false;
                    break;
                }
            }
        }
    }
    return ok;
}

// The run's rows can be the requested weeks or months themselves, on a chart that it joins from them. Then nothing has
// to be put together, and the request has each row with its own prices, beside the exchange's days, too. A request that
// is written in the script always read them so, and one that is made during the run did before it took the prices of
// these days. Its bar was the first day of the week then.
bool own_rows(const std::string& timeframe) {
    const bool weeks = timeframe == "W";
    const std::string chart = weeks ? "2W" : "3M";
    const int joined_rows = weeks ? 2 : 3;
    // The days from Monday, 30 March, on which six weeks begin, or from 1 April, on which six months do.
    const std::vector<int> begins = weeks ? std::vector<int>{0, 7, 14, 21, 28, 35, 42}
                                          : std::vector<int>{0, 30, 61, 91, 122, 153, 183};
    std::vector<Bar> rows, days;
    for (std::size_t row = 0; row + 1 < begins.size(); ++row)
        for (int at = begins[row]; at < begins[row + 1]; ++at) {
            const auto opening = date(weeks ? 2 : 4) + at * day + 9 * hour;
            if (opening / day % 7 == 2 || opening / day % 7 == 3) continue;  // a Saturday or a Sunday
            days.push_back(official(1000, days.size(), opening));
            const double price = 100 + 10 * static_cast<double>(row);
            if (rows.size() == row) rows.push_back({price, price + 3, price - 3, price + 1, 5, opening});
        }
    const auto last = [=](int n) { return joined_rows * n + joined_rows - 1; };
    const std::vector<Asked> asked{
        {timeframe, rows, last},
        {timeframe, rows, last, false, true},
        {timeframe, rows, [=](int n) { return joined_rows * n; }, true},
    };
    Host host(asked, rows);
    const auto bars = rows.size() / static_cast<std::size_t>(joined_rows);
    const bool taken = host.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "1" + timeframe, chart);
    if (!taken || !host.last_error().empty() || host.known.front().reads.size() != bars) {
        std::cerr << "NOT COMPARED rows of 1" << timeframe << " on a chart of " << chart << ": expected " << bars
                  << " chart bars without error, got " << host.known.front().reads.size() << ", error='"
                  << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i)
        for (const bool during : {false, true}) {
            const auto& reads = during ? host.made[i].reads : host.known[i].reads;
            for (std::size_t n = 0; n < bars; ++n) {
                const int shown = asked[i].shows(static_cast<int>(n));
                const auto want = text(rows[static_cast<std::size_t>(shown)], shown);
                if (reads[n] == want) continue;
                std::cerr << "FAIL rows of 1" << timeframe << " on a chart of " << chart
                          << " beside the exchange's days, " << timeframe << (asked[i].ahead ? ", lookahead" : "")
                          << (asked[i].gaps ? ", gaps" : "") << (during ? ", made during the run" : "")
                          << ", chart bar " << n << ": expected '" << want << "', got '" << reads[n] << "'\n";
                ok = false;
                break;
            }
        }
    return ok;
}
}  // namespace

int main() {
    // The days 2 to 6 are the first week and 7 and 8 the second one, which isn't over. March began before the
    // stated start, and of April the data hold the days 4 to 8.
    const auto days = official_bars(1000, 6), more_days = official_bars(1000, 6, 10);
    const std::vector<Bar> weeks{joined(days, 2, 6), joined(days, 7, 8)}, months{joined(days, 4, 8)};
    // A file of dates stamps such a day at midnight. It is the same day.
    auto dates = days;
    for (Bar& bar : dates) bar.timestamp -= 9 * hour;
    bool ok = true;
    for (const int in_day : {6, 1}) {  // the chart bars of a day
        const auto its_day = [&](int n) { return 2 + n / in_day; };
        const auto ends_day = [&](int n) { return n % in_day == in_day - 1; };
        const auto last_day = [&](int n) { return its_day(n) - (ends_day(n) ? 0 : 1); };
        const auto its_week = [&](int n) { return its_day(n) < 7 ? 0 : 1; };
        const auto last_week = [&](int n) { return last_day(n) < 6 ? -1 : 0; };
        const auto its_month = [&](int n) { return its_day(n) < 4 ? -1 : 0; };
        const std::vector<Asked> asked{
            {"D", days, last_day},
            {"D", days, [&](int n) { return ends_day(n) ? last_day(n) : -1; }, false, true},
            {"D", heikin_ashi(days), last_day, false, false, true},
            {"D", days, its_day, true},
            {"D", days, [&](int n) { return n % in_day == 0 ? its_day(n) : -1; }, true, true},
            {"W", weeks, last_week},
            {"W", weeks, its_week, true},
            {"M", months, [](int) { return -1; }},
            {"M", months, its_month, true},
        };
        const std::string chart = in_day == 1 ? "1D" : "60";
        for (const bool listed : {false, true}) {
            ok &= check("the exchange's days", chart, {{"D", days}}, asked, listed);
            ok &= check("the exchange's days stamped at midnight", chart, {{"D", dates}}, asked, listed);
        }
        // These days "can also go on behind the chart's end. With lookahead on, the week and the month in which
        // the chart ends then hold those later days, too, as recorded on TradingView" (docs/pages/mtf.md).
        // expectation corrected, for a request made during the run: the days up to the chart's last bar -> those
        // later ones, too, because what TradingView shows there doesn't depend on how the script asks.
        ok &= check("the exchange's days up to day 9", chart, {{"D", more_days}}, {
            {"W", {joined(more_days, 2, 6), joined(more_days, 7, 9)}, its_week, true},
            {"M", {joined(more_days, 4, 9)}, its_month, true},
        });
        // A week of the exchange itself can have the stamp of its Monday's midnight. The one before the stated
        // start is left out.
        const std::vector<Bar> own{official(5000, 0, date(2) - 7 * day), official(5000, 1, date(2)),
                                   official(5000, 2, date(7))};
        const std::vector<Bar> two{own[1], own[2]};
        ok &= check("the exchange's weeks", chart, {{"W", own}}, {{"W", two, last_week}, {"W", two, its_week, true}});
    }

    // Two days with 3 bars of two hours and 6 hours come before the first chart bar.
    const auto pairs = official_bars(2000, 2), hours = official_bars(3000, 1);
    const auto last_pair = [](int n) { return 5 + (n + 1) / 2; };
    const auto its_hour = [](int n) { return 12 + n; };
    ok &= check("the exchange's hours", "60", {{"120", pairs}, {"60", hours}}, {
        {"120", pairs, last_pair},
        {"120", pairs, [&](int n) { return n % 2 ? last_pair(n) : -1; }, false, true},
        {"120", heikin_ashi(pairs), last_pair, false, false, true},
        {"120", pairs, [](int n) { return 6 + n / 2; }, true},
        {"60", hours, its_hour},
        {"60", hours, its_hour, true},
        {"60", heikin_ashi(hours), its_hour, false, false, true},
    });

    // Such bars "can end before the chart does. From there on the chart's own bars tell the days, weeks and
    // months, and they alone make the week and the month in which the exchange's daily bars end"
    // (docs/pages/mtf.md). Here these end with day 5, a Thursday. The chart bars 24 to 29 make day 6, those from
    // 30 on day 7 and those from 36 to 41 day 8. April begins with chart bar 12.
    auto shown = official_bars(1000, 6, 6);
    const Feeds to_thursday{{"D", shown}};
    for (const double price : {124, 130, 136}) shown.push_back({price, price + 5, price, price + 5, 6, 0});
    const std::vector<Bar> own_weeks{{100, 129, 100, 129, 30, 0}, {130, 141, 130, 141, 12, 0}};
    const auto last_day = [](int n) { return 2 + n / 6 - (n % 6 == 5 ? 0 : 1); };
    ok &= check("the exchange's days up to a Thursday", "60", to_thursday, {
        {"D", shown, last_day},
        {"D", shown, [&](int n) { return n % 6 == 5 ? last_day(n) : -1; }, false, true},
        {"D", heikin_ashi(shown), last_day, false, false, true},
        {"W", own_weeks, [&](int n) { return last_day(n) < 6 ? -1 : 0; }},
        {"W", own_weeks, [](int n) { return n < 30 ? 0 : 1; }, true},
        {"M", {{112, 141, 112, 141, 30, 0}}, [](int n) { return n < 12 ? -1 : 0; }, true},
    });
    for (const char* const timeframe : {"W", "M"}) ok = own_rows(timeframe) && ok;
    return ok ? 0 : 1;
}
